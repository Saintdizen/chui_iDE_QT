#include "app/ClipboardHelper.h"

#include "app/PathText.h"
#include "app/PrivateFiles.h"

#include <QBuffer>
#include <QClipboard>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QMimeData>
#include <QMimeDatabase>
#include <QStandardPaths>
#include <QUrl>
#include <QVariantMap>

#include <cerrno>

#ifdef Q_OS_UNIX
#include <csignal>
#include <unistd.h>
#endif

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
// Потолок одного вложения. Тот же предел, что у текста в контексте хода
// (kContextLimit в ChatController), только в байтах: мегабайтный PSD или
// скриншот 8K не должны попадать в запрос молча.
constexpr qsizetype kAttachmentLimit = 10 * 1024 * 1024;
// Сторона, до которой ужимаем картинку. Дальше vision-модели всё равно режут
// кадр на тайлы 512×512, а лишние пиксели — только байты base64 в запросе.
constexpr int kImageMaxSide = 1568;
// Ниже этого не ужимаем: картинка перестанет читаться, а потолок байтов
// всё равно проверяется отдельно.
constexpr int kImageMinSide = 256;
// Картинка с диска легче этого — уходит как есть, без перекодирования.
constexpr qsizetype kImageInlineLimit = 1536 * 1024;
// Изображение из буфера храним в PNG: он без потерь и не тянет за собой
// JPEG-артефакты вокруг текста в скриншоте.
constexpr auto kImageFormat = "PNG";
// Временные каталоги: <Temp>/chui_ide_clipboard/run-<pid>-<время>.
constexpr auto kBaseDirName = "chui_ide_clipboard";
constexpr auto kSessionPrefix = "run-";

// Каталог сессии нужен пост-процедуре, а qAddPostRoutine принимает функцию
// без захвата — поэтому путь лежит рядом, а не в объекте.
QString g_sessionDir;

QString humanSize(qsizetype bytes)
{
    if (bytes >= 1024 * 1024)
        return QStringLiteral("%1 МБ").arg(QString::number(double(bytes) / (1024 * 1024), 'f', 1));
    return QStringLiteral("%1 КБ").arg(qMax<qsizetype>(1, bytes / 1024));
}

QByteArray encodePng(const QImage &image)
{
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, kImageFormat))
        return QByteArray();
    return png;
}

// Ужимаем картинку до разумной стороны: 4K-скриншот — это ~8 мегапикселей,
// то есть мегабайты base64 и десятки тысяч токенов на один вопрос.
QImage fitForVision(const QImage &image)
{
    if (image.isNull())
        return image;

    QImage result = image;
    if (qMax(result.width(), result.height()) > kImageMaxSide) {
        result = result.scaled(kImageMaxSide, kImageMaxSide, Qt::KeepAspectRatio,
                               Qt::SmoothTransformation);
    }
    // Индексированные и 16-битные кадры в скриншотах не нужны: приведение
    // к 32 битам делает PNG меньше и предсказуемее.
    if (result.format() != QImage::Format_RGB32 && result.format() != QImage::Format_ARGB32) {
        result = result.convertToFormat(result.hasAlphaChannel() ? QImage::Format_ARGB32
                                                                 : QImage::Format_RGB32);
    }
    return result;
}

// Оценка стоимости картинки в токенах (правило OpenAI: тайлы 512×512 по ~170
// токенов плюс 85 базовых). Точное число знает только сервер — нам нужно
// решение «сколько картинок влезет в один ход», а не бухгалтерия.
int visionTokens(int width, int height)
{
    const int tilesX = (qMax(1, width) + 511) / 512;
    const int tilesY = (qMax(1, height) + 511) / 512;
    return 85 + 170 * tilesX * tilesY;
}

QString sha1Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

// Жив ли процесс: каталоги сессий убираем по pid из имени. Для чужой ОС
// (или если pid не читается) считаем сессию мёртвой — потеряется максимум
// временный PNG, зато каталог не будет расти годами.
bool pidAlive(qint64 pid)
{
#ifdef Q_OS_UNIX
    if (pid <= 0)
        return false;
    return ::kill(pid_t(pid), 0) == 0 || errno == EPERM;
#elif defined(Q_OS_WIN)
    if (pid <= 0)
        return false;
    HANDLE handle = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!handle)
        return false;
    DWORD code = 0;
    const bool alive = ::GetExitCodeProcess(handle, &code) && code == STILL_ACTIVE;
    ::CloseHandle(handle);
    return alive;
#else
    Q_UNUSED(pid);
    return false;
#endif
}

// Уборка после аварийных выходов: сессии, чей pid уже мёртв, уходят целиком.
// Плоские paste-*.png остались от версии без сессий — их тоже сносим.
void purgeStaleSessions(const QString &base)
{
    const QDir folder(base);

    const QStringList sessions =
        folder.entryList({QStringLiteral("run-*")}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &name : sessions) {
        const QString tail = name.mid(QLatin1String(kSessionPrefix).size());
        const qint64 pid = tail.section(QLatin1Char('-'), 0, 0).toLongLong();
        // Свой pid не трогаем: это либо наш же каталог (второй экземпляр
        // объекта в тестах), либо живой соседний процесс.
        if (pid <= 0 || pid == QCoreApplication::applicationPid())
            continue;
        if (pidAlive(pid))
            continue;
        QDir(folder.filePath(name)).removeRecursively();
    }

    const QStringList stale = folder.entryList({QStringLiteral("paste-*.png")}, QDir::Files);
    for (const QString &name : stale)
        QFile::remove(folder.filePath(name));
}
} // namespace

ClipboardHelper::ClipboardHelper(QObject *parent) : QObject(parent)
{
    // Буфер меняется извне (скриншот, копия файла в проводнике) — QML должен
    // узнать об этом, иначе Ctrl+V в композере судит по устаревшему признаку.
    if (QClipboard *board = QGuiApplication::clipboard()) {
        connect(board, &QClipboard::dataChanged, this, &ClipboardHelper::clipboardChanged);
    }

    // Прошлый запуск мог оставить скриншоты: чистим сессии с мёртвым pid,
    // чтобы каталог не рос от запуска к запуску.
    const QString base = baseDir();
    if (base.isEmpty())
        return;
    purgeStaleSessions(base);

    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-hhmmss"));
    m_sessionDir = QStringLiteral("%1/%2%3-%4")
                       .arg(base, QString::fromLatin1(kSessionPrefix),
                            QString::number(QCoreApplication::applicationPid()), stamp);
    g_sessionDir = m_sessionDir;

    // Нормальный выход: каталог уходит вместе с приложением. Пост-процедура
    // страхует случай, когда деструктор не позвали (окно закрыли через quit()).
    static bool registered = false;
    if (!registered) {
        registered = true;
        qAddPostRoutine([] {
            if (!g_sessionDir.isEmpty())
                QDir(g_sessionDir).removeRecursively();
        });
    }
}

ClipboardHelper::~ClipboardHelper()
{
    // Каталог сессии — наш целиком: и PNG этого запуска, и ужатые копии.
    if (!m_sessionDir.isEmpty())
        QDir(m_sessionDir).removeRecursively();
    m_tempFiles.clear();
}

QString ClipboardHelper::baseDir() const
{
    // Каталог — в TMPDIR (там же, где был): рядом с ним живёт уборка сессий,
    // и смена места сломала бы совместимость с прежними запусками. Безопасность
    // держится не на имени, а на правах и владельце: себе — 0700 на каталог и
    // 0600 на файл, а чужой каталог с тем же именем в общем /tmp не берём
    // вовсе — иначе скриншоты лежали бы в чужом дереве.
    const QString base = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    if (base.isEmpty())
        return QString();
    const QString folder = base + QLatin1Char('/') + QString::fromLatin1(kBaseDirName);
#ifdef Q_OS_UNIX
    // Каталог уже есть — проверяем, что он наш: чужой каталог с тем же именем
    // в общем /tmp сделал бы скриншоты читаемыми для его владельца, а наши
    // 0700 на него всё равно не встанут.
    const QFileInfo info(folder);
    if (info.exists() && info.ownerId() != ::geteuid())
        return QString();
#endif
    return folder;
}

QVariantMap ClipboardHelper::attachmentForFile(const QString &path, QString *error) const
{
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile() || !info.isReadable()) {
        if (error)
            *error = QStringLiteral("файл не читается: %1").arg(info.fileName());
        return QVariantMap();
    }

    // Тип определяем по MIME, а не по расширению: у скопированного из
    // браузера файла расширения может не быть вовсе.
    const QString mime = QMimeDatabase().mimeTypeForFile(info, QMimeDatabase::MatchContent).name();
    const bool image = mime.startsWith(QLatin1String("image/"));

    // Картинка с диска едет в запрос не байтами файла: тяжёлую ужимаем так же,
    // как скриншот из буфера, иначе она не влезет в потолок или съест токены.
    if (image) {
        const QVariantMap optimized = optimizedImageFile(info, nullptr);
        if (!optimized.isEmpty()) {
            QVariantMap result = optimized;
            // Имя — исходное: в ленте вложение должно называться так, как файл.
            result.insert(QStringLiteral("name"), info.fileName());
            return result;
        }
    }

    if (info.size() > kAttachmentLimit) {
        if (error) {
            *error = QStringLiteral("файл больше %1: %2")
                         .arg(humanSize(kAttachmentLimit), info.fileName());
        }
        return QVariantMap();
    }

    QVariantMap file;
    file.insert(QStringLiteral("name"), info.fileName());
    file.insert(QStringLiteral("path"), info.absoluteFilePath());
    file.insert(QStringLiteral("type"), image ? QStringLiteral("image") : QStringLiteral("file"));
    file.insert(QStringLiteral("sizeBytes"), double(info.size()));
    file.insert(QStringLiteral("previewUrl"),
                image ? QUrl::fromLocalFile(info.absoluteFilePath()).toString() : QString());
    if (image) {
        // Размеры без полного декодирования: по ним считается бюджет картинок
        // в ChatImages, а читать 4K ради двух чисел незачем.
        const QImageReader reader(info.absoluteFilePath());
        const QSize size = reader.size();
        if (size.isValid()) {
            file.insert(QStringLiteral("width"), size.width());
            file.insert(QStringLiteral("height"), size.height());
            file.insert(QStringLiteral("tokens"), visionTokens(size.width(), size.height()));
        }
    }
    return file;
}

QVariantMap ClipboardHelper::optimizedImageFile(const QFileInfo &info, QString *error) const
{
    QImageReader reader(info.absoluteFilePath());
    reader.setAutoTransform(true);
    if (!reader.canRead())
        return QVariantMap();

    const QSize original = reader.size();
    const bool wide =
        original.isValid() && qMax(original.width(), original.height()) > kImageMaxSide;
    // Лёгкую и неширокую картинку не перекодируем: файл на диске и так хорош.
    if (!wide && info.size() <= kImageInlineLimit)
        return QVariantMap();

    if (wide) {
        // Декодируем сразу в нужный размер: 4K PNG не обязан занимать память
        // целиком, если от него нужны 1568 пикселей.
        reader.setScaledSize(original.scaled(kImageMaxSide, kImageMaxSide, Qt::KeepAspectRatio));
    }
    const QImage image = reader.read();
    if (image.isNull())
        return QVariantMap();

    return storeImage(image, info.fileName(), error);
}

QVariantMap ClipboardHelper::saveImage(const QImage &image, QString *error) const
{
    if (image.isNull()) {
        if (error)
            *error = QStringLiteral("в буфере пустая картинка");
        return QVariantMap();
    }

    const QVariantMap attachment = storeImage(image, QString(), error);
    if (attachment.isEmpty())
        return attachment;
    // Тот же скриншот при повторном Ctrl+V берётся из кэша: имя файла —
    // префикс хэша, так что путь у одинаковых картинок один и тот же.
    if (!m_imageAttachment.isEmpty() && attachment.value(QStringLiteral("path")) ==
                                            m_imageAttachment.value(QStringLiteral("path"))) {
        return m_imageAttachment;
    }
    m_imageAttachment = attachment;
    return attachment;
}

QVariantMap ClipboardHelper::storeImage(const QImage &image, const QString &name,
                                        QString *error) const
{
    QImage prepared = fitForVision(image);
    QByteArray png;
    for (int attempt = 0;; ++attempt) {
        png = encodePng(prepared);
        if (png.isEmpty()) {
            if (error)
                *error = QStringLiteral("картинку не удалось закодировать");
            return QVariantMap();
        }
        if (png.size() <= kAttachmentLimit)
            break;
        // После ужатия всё ещё больше потолка — режем ещё на четверть.
        // Три шага: 1568 → 1176 → 882 → 661 пикселя.
        const int side = qMax(prepared.width(), prepared.height());
        if (attempt >= 3 || side <= kImageMinSide) {
            if (error) {
                *error = QStringLiteral("картинка больше %1 даже после ужатия — "
                                        "вложение не добавлено")
                             .arg(humanSize(kAttachmentLimit));
            }
            return QVariantMap();
        }
        prepared = prepared.scaled(QSize(prepared.width() * 3 / 4, prepared.height() * 3 / 4),
                                   Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

    const QString hash = sha1Hex(png);
    const QString dir = tempDir();
    if (dir.isEmpty()) {
        if (error)
            *error = QStringLiteral("нет временного каталога для картинки");
        return QVariantMap();
    }
    if (!QDir().mkpath(dir)) {
        if (error)
            *error = QStringLiteral("не удалось создать каталог для картинки");
        return QVariantMap();
    }
    // Скриншот — это содержимое экрана: закрываем его до записи, а не после
    // (файл, созданный с правами по umask, успели бы прочитать).
    PrivateFiles::keepOwnerOnly(QFileInfo(dir).absolutePath(), true);
    PrivateFiles::keepOwnerOnly(dir, true);

    const QString fileName = QStringLiteral("paste-%1.png").arg(hash.left(12));
    const QString path = QDir(dir).filePath(fileName);
    if (!QFile::exists(path)) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(png) != png.size()) {
            if (error)
                *error = QStringLiteral("картинку не удалось сохранить во временный файл");
            return QVariantMap();
        }
        file.close();
        PrivateFiles::keepOwnerOnly(path, false);
    }
    if (!m_tempFiles.contains(path))
        m_tempFiles.append(path);

    QVariantMap attachment;
    attachment.insert(QStringLiteral("name"), name.isEmpty() ? fileName : name);
    attachment.insert(QStringLiteral("path"), path);
    attachment.insert(QStringLiteral("type"), QStringLiteral("image"));
    attachment.insert(QStringLiteral("sizeBytes"), double(png.size()));
    attachment.insert(QStringLiteral("previewUrl"), QUrl::fromLocalFile(path).toString());
    attachment.insert(QStringLiteral("width"), prepared.width());
    attachment.insert(QStringLiteral("height"), prepared.height());
    attachment.insert(QStringLiteral("tokens"), visionTokens(prepared.width(), prepared.height()));
    return attachment;
}

QVariantList ClipboardHelper::files() const
{
    QVariantList files;

    const QClipboard *clipboard = QGuiApplication::clipboard();
    const QMimeData *mime = clipboard ? clipboard->mimeData() : nullptr;
    if (!mime || !mime->hasUrls())
        return files;

    const QList<QUrl> urls = mime->urls();
    for (const QUrl &url : urls) {
        if (!url.isLocalFile())
            continue;
        const QVariantMap file = attachmentForFile(url.toLocalFile(), nullptr);
        if (!file.isEmpty())
            files.append(file);
    }
    return files;
}

bool ClipboardHelper::hasAttachment() const
{
    const QClipboard *clipboard = QGuiApplication::clipboard();
    const QMimeData *mime = clipboard ? clipboard->mimeData() : nullptr;
    if (!mime)
        return false;
    // Порядок как в classify(): файловые url приоритетнее картинки.
    return mime->hasUrls() || mime->hasImage();
}

QVariantMap ClipboardHelper::classify() const
{
    QVariantMap result;
    result.insert(QStringLiteral("type"), QStringLiteral("none"));
    result.insert(QStringLiteral("attachments"), QVariantList());
    result.insert(QStringLiteral("hasText"), false);
    result.insert(QStringLiteral("error"), QString());

    const QClipboard *clipboard = QGuiApplication::clipboard();
    const QMimeData *mime = clipboard ? clipboard->mimeData() : nullptr;
    if (!mime)
        return result;

    const auto setType = [&result](const char *type) {
        result.insert(QStringLiteral("type"), QString::fromLatin1(type));
    };

    // Признак «в буфере есть ещё и текст»: браузерное «копировать картинку»
    // кладёт рядом text/html, и человек иногда хочет вставить именно текст —
    // для этого в поле есть Ctrl+Alt+V (см. ChatPanel).
    const bool hasText = mime->hasText() && !mime->text().trimmed().isEmpty();
    result.insert(QStringLiteral("hasText"), hasText);

    // 1. Файлы. Скопированный в файловом менеджере файл-картинка может нести
    //    и url, и image — путь точнее, поэтому он идёт первым.
    if (mime->hasUrls()) {
        QVariantList attachments;
        QString error;
        const QList<QUrl> urls = mime->urls();
        for (const QUrl &url : urls) {
            if (!url.isLocalFile())
                continue;
            const QVariantMap file = attachmentForFile(url.toLocalFile(), &error);
            if (!file.isEmpty())
                attachments.append(file);
        }
        setType("file");
        result.insert(QStringLiteral("attachments"), attachments);
        result.insert(QStringLiteral("error"), attachments.isEmpty() ? error : QString());
        return result;
    }

    // 2. Изображение без файла: скриншот, «копировать картинку» в браузере.
    if (mime->hasImage()) {
        const QImage image = qvariant_cast<QImage>(mime->imageData());
        if (!image.isNull()) {
            QString error;
            const QVariantMap attachment = saveImage(image, &error);
            if (!attachment.isEmpty()) {
                setType("image");
                result.insert(QStringLiteral("attachments"), QVariantList{attachment});
                return result;
            }
            // Картинка была, но не влезла: текст вставлять нельзя — потеряем
            // молча то, что человек копировал.
            setType("image");
            result.insert(QStringLiteral("error"), error);
            return result;
        }
    }

    // 3. Текст — не наше дело: пусть поле вставляет его само.
    if (hasText) {
        setType("text");
        return result;
    }
    return result;
}

bool ClipboardHelper::setText(const QString &text) const
{
    // Пустой текст — это не «скопировать пустоту», а «копировать нечего»:
    // затирать прежнее содержимое буфера нечем.
    if (text.isEmpty())
        return false;
    QClipboard *clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return false;
    clipboard->setText(text);
    return true;
}

QVariantMap ClipboardHelper::copyPath(const QString &path, const QString &form,
                                      const QString &projectRoot) const
{
    const PathText::Form parsed = PathText::formFromName(form);
    const QString copied = PathText::text(path, parsed, projectRoot);

    QVariantMap result;
    result.insert(QStringLiteral("text"), copied);
    result.insert(QStringLiteral("ok"), false);
    if (copied.isEmpty()) {
        result.insert(QStringLiteral("reason"), PathText::reason(path, parsed, projectRoot));
        return result;
    }
    if (!setText(copied)) {
        result.insert(QStringLiteral("reason"),
                      QStringLiteral("Буфер обмена недоступен — скопировать не удалось"));
        return result;
    }
    result.insert(QStringLiteral("ok"), true);
    result.insert(QStringLiteral("reason"), QString());
    return result;
}

QVariantMap ClipboardHelper::copyPaths(const QStringList &paths, const QString &form,
                                       const QString &projectRoot) const
{
    const PathText::Form parsed = PathText::formFromName(form);

    QStringList lines;
    QString firstReason;
    for (const QString &path : paths) {
        const QString copied = PathText::text(path, parsed, projectRoot);
        if (copied.isEmpty()) {
            // Пропущенный путь — не повод терять остальные: строки, которые
            // скопировать можно, всё равно попадают в буфер.
            if (firstReason.isEmpty())
                firstReason = PathText::reason(path, parsed, projectRoot);
            continue;
        }
        lines.append(copied);
    }

    QVariantMap result;
    result.insert(QStringLiteral("text"), lines.join(QLatin1Char('\n')));
    result.insert(QStringLiteral("count"), int(lines.size()));
    result.insert(QStringLiteral("ok"), false);
    if (lines.isEmpty()) {
        result.insert(QStringLiteral("reason"),
                      firstReason.isEmpty() ? QStringLiteral("Копировать нечего: строки не выбраны")
                                            : firstReason);
        return result;
    }
    if (!setText(result.value(QStringLiteral("text")).toString())) {
        result.insert(QStringLiteral("reason"),
                      QStringLiteral("Буфер обмена недоступен — скопировать не удалось"));
        return result;
    }
    result.insert(QStringLiteral("ok"), true);
    result.insert(QStringLiteral("reason"), QString());
    return result;
}

QVariantMap ClipboardHelper::validateFile(const QString &path) const
{
    QString error;
    const QVariantMap file = attachmentForFile(path, &error);

    QVariantMap result;
    result.insert(QStringLiteral("ok"), !file.isEmpty());
    result.insert(QStringLiteral("error"), file.isEmpty() ? error : QString());
    if (file.isEmpty()) {
        result.insert(QStringLiteral("path"), path);
        result.insert(QStringLiteral("name"), QFileInfo(path).fileName());
        result.insert(QStringLiteral("type"), QStringLiteral("file"));
        result.insert(QStringLiteral("sizeBytes"), 0.0);
        result.insert(QStringLiteral("previewUrl"), QString());
        return result;
    }
    result.insert(QStringLiteral("path"), file.value(QStringLiteral("path")));
    result.insert(QStringLiteral("name"), file.value(QStringLiteral("name")));
    result.insert(QStringLiteral("type"), file.value(QStringLiteral("type")));
    result.insert(QStringLiteral("sizeBytes"), file.value(QStringLiteral("sizeBytes")));
    result.insert(QStringLiteral("previewUrl"), file.value(QStringLiteral("previewUrl")));
    result.insert(QStringLiteral("width"), file.value(QStringLiteral("width")));
    result.insert(QStringLiteral("height"), file.value(QStringLiteral("height")));
    result.insert(QStringLiteral("tokens"), file.value(QStringLiteral("tokens")));
    return result;
}
