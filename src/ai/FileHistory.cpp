#include "ai/FileHistory.h"

#include "app/PrivateFiles.h"
#include "project/ProjectPath.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

namespace FileHistory {
namespace {

// Потолок снимка: снимок многомегабайтной сборки — это мегабайт на диске ради
// отката одной правки. Выше — снимка нет, и об этом сказано в выводе вызова,
// а не молча.
constexpr int kSnapLimit = 4 * 1024 * 1024;

// Отпечаток ровно тех байтов, что лежат на диске. Тот же вид, что у
// FileTools::fingerprint: значение уходит в журнал чтения и в ленту шага.
QString fingerprint(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

// Ключ проекта и файла — отпечаток, а не путь: имя снимка не должно упираться
// в предел длины имени файла и не должно зависеть от кириллицы в пути.
QString projectKey(const QString &canonicalRoot)
{
    return fingerprint(canonicalRoot.toUtf8()).left(16);
}

// Каталог снимков одного файла: <история>/<ключ проекта>/<отпечаток пути>/
// Один каталог на файл — это и есть стек: правка не затирает предыдущую, а
// добавляет слой, и «шаг назад» несколько раз возможен.
QString snapDirPath(const QString &canonicalRoot, const QString &relativePath)
{
    return dirPath() + QLatin1Char('/') + projectKey(canonicalRoot) + QLatin1Char('/') +
           fingerprint(relativePath.toUtf8());
}

// Снимок по id: <каталог файла>/<id>.snap. Id — отпечаток из шестнадцатеричных
// цифр, поэтому имя файла безопасно; проверяется всё равно (см. validId).
QString snapPath(const QString &canonicalRoot, const QString &relativePath, const QString &id)
{
    return snapDirPath(canonicalRoot, relativePath) + QLatin1Char('/') + id +
           QStringLiteral(".snap");
}

// Прежний вид истории: один снимок на файл, <отпечаток пути>.snap. Файл не
// трогается — по нему откатываются разговоры, записанные до появления стека.
QString legacySnapPath(const QString &canonicalRoot, const QString &relativePath)
{
    return dirPath() + QLatin1Char('/') + projectKey(canonicalRoot) + QLatin1Char('/') +
           fingerprint(relativePath.toUtf8()) + QStringLiteral(".snap");
}

// id приходит из файла разговора, и в имя файла он попадает как есть: пускаем
// только шестнадцатеричные цифры, иначе снимок «найдётся» где-то ещё.
bool validId(const QString &id)
{
    if (id.isEmpty() || id.size() > 32)
        return false;
    for (const QChar ch : id) {
        const bool digit = ch >= QLatin1Char('0') && ch <= QLatin1Char('9');
        const bool hex = ch >= QLatin1Char('a') && ch <= QLatin1Char('f');
        if (!digit && !hex)
            return false;
    }
    return true;
}

// Снимок — одна строка шапки и байты как есть. Байты сохраняются в том виде,
// в каком лежали на диске (BOM, CRLF): откат обязан вернуть файл побайтово,
// иначе «как было» отличается от исходного файла в diff.
struct Snapshot
{
    QString path; // относительно корня проекта
    QString id;
    QString sha1; // отпечаток сохранённых байтов
    // Порядок в стеке: правки идут одна за другой, и «шаг назад» должен
    // брать именно предыдущую версию, а не любую с похожим временем.
    qint64 seq = 0;
    bool absent = false;
    // Непусто — снимок сделан перемещением: файл лежит по этому пути (от корня),
    // и откат — обратный mv, а не запись байтов на старое место.
    QString movedTo;
    QByteArray bytes;
};

QByteArray encode(const Snapshot &snapshot)
{
    const QJsonObject header{
        {QStringLiteral("v"), 1},
        {QStringLiteral("path"), snapshot.path},
        {QStringLiteral("id"), snapshot.id},
        {QStringLiteral("sha1"), snapshot.sha1},
        {QStringLiteral("absent"), snapshot.absent},
        {QStringLiteral("moveTo"), snapshot.movedTo},
        {QStringLiteral("seq"), snapshot.seq},
        {QStringLiteral("at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
    };
    const QByteArray line = QJsonDocument(header).toJson(QJsonDocument::Compact);
    QByteArray out = line;
    out.append('\n');
    out.append(snapshot.bytes);
    return out;
}

bool decode(const QByteArray &raw, Snapshot *snapshot, QString *error)
{
    const int eol = raw.indexOf('\n');
    if (eol <= 0) {
        *error = QStringLiteral("снимок испорчен: нет шапки");
        return false;
    }
    const QJsonObject header = QJsonDocument::fromJson(raw.left(eol)).object();
    if (header.isEmpty()) {
        *error = QStringLiteral("снимок испорчен: шапка не читается");
        return false;
    }
    snapshot->path = header.value(QStringLiteral("path")).toString();
    snapshot->id = header.value(QStringLiteral("id")).toString();
    snapshot->sha1 = header.value(QStringLiteral("sha1")).toString();
    snapshot->absent = header.value(QStringLiteral("absent")).toBool();
    snapshot->movedTo = header.value(QStringLiteral("moveTo")).toString();
    snapshot->seq = header.value(QStringLiteral("seq")).toInteger();
    snapshot->bytes = raw.mid(eol + 1);
    return true;
}

// Чтение файла целиком без флагов: отпечаток считается по байтам на диске.
bool readAll(const QString &path, QByteArray *bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    *bytes = file.readAll();
    return true;
}

// Что лежит в снимке — по пути файла снимка.
bool readSnapshot(const QString &path, Snapshot *snapshot, QString *error)
{
    QByteArray raw;
    if (!readAll(path, &raw)) {
        if (error)
            *error = QStringLiteral("снимок %1 не читается").arg(path);
        return false;
    }
    return decode(raw, snapshot, error);
}

// Потолок стека: двадцать версий на файл — это больше, чем «несколько шагов
// назад», и всё ещё десятки килобайт на файл. Уходят самые старые слои.
constexpr int kStackLimit = 20;

// Слои стека от старых к новым: порядок задаёт seq из шапки (время записи
// снимка), а не имя файла — id это отпечаток, по нему порядок не прочитать.
QVector<Snapshot> stack(const QString &canonicalRoot, const QString &relativePath)
{
    QVector<Snapshot> layers;
    const QDir dir(snapDirPath(canonicalRoot, relativePath));
    const QFileInfoList files = dir.entryInfoList({QStringLiteral("*.snap")}, QDir::Files);
    for (const QFileInfo &info : files) {
        Snapshot snapshot;
        QString error;
        if (!readSnapshot(info.absoluteFilePath(), &snapshot, &error))
            continue;
        if (snapshot.path.isEmpty())
            snapshot.path = relativePath;
        layers.append(snapshot);
    }
    std::sort(layers.begin(), layers.end(),
              [](const Snapshot &a, const Snapshot &b) { return a.seq < b.seq; });
    return layers;
}

// Лишние слои стираются — но только новые: прежний единственный снимок файла
// (до стека) лежит по другому пути и остаётся, пока его не израсходуют.
void prune(const QString &canonicalRoot, const QString &relativePath)
{
    const QVector<Snapshot> layers = stack(canonicalRoot, relativePath);
    for (int i = 0; i < layers.size() - kStackLimit; ++i)
        QFile::remove(snapPath(canonicalRoot, relativePath, layers.at(i).id));
}

// Снимок по id: сначала стек, потом единственный снимок файла — так история
// выглядела до стека, и старые разговоры должны откатываться по-прежнему.
// Пустой путь — снимка нет (причина в error).
QString findSnapshot(const QString &canonicalRoot, const QString &relativePath,
                     const QString &snapshotId, Snapshot *snapshot, QString *error)
{
    if (!validId(snapshotId)) {
        if (error)
            *error = QStringLiteral("id снимка не годится: %1").arg(snapshotId);
        return {};
    }
    const QStringList candidates{snapPath(canonicalRoot, relativePath, snapshotId),
                                 legacySnapPath(canonicalRoot, relativePath)};
    for (const QString &path : candidates) {
        if (!QFile::exists(path))
            continue;
        Snapshot found;
        QString why;
        if (!readSnapshot(path, &found, &why))
            continue;
        if (found.id != snapshotId)
            continue;
        if (snapshot)
            *snapshot = found;
        return path;
    }
    if (error)
        *error = QStringLiteral("снимка %1 нет: файл не правился агентом или версия старше "
                                "стека истории")
                     .arg(relativePath);
    return {};
}

// Общая часть снимка: правка (movedTo пустой) и перемещение (movedTo — новый
// путь). Разница только в шапке: откат перемещения — обратный mv, и новому
// пути надо знать, откуда возвращать файл.
QString store(const QString &root, const QString &filePath, const QByteArray &before, bool absent,
              const QString &movedTo, QString *error)
{
    const QString cleanRoot = ProjectPath::canonical(QDir(root).absolutePath());
    const QString clean = ProjectPath::canonical(filePath);
    if (!ProjectPath::insideCanonical(cleanRoot, clean)) {
        if (error)
            *error = QStringLiteral("путь вне проекта: %1").arg(filePath);
        return {};
    }
    if (before.size() > kSnapLimit) {
        if (error)
            *error = QStringLiteral("файл больше %1 КБ: снимок не делается").arg(kSnapLimit / 1024);
        return {};
    }

    Snapshot snapshot;
    snapshot.path = QDir(cleanRoot).relativeFilePath(clean);
    snapshot.sha1 = fingerprint(before);
    snapshot.absent = absent;
    // Порядок в стеке — время записи, но строго больше верхнего слоя: две
    // правки в одну миллисекунду (быстрый шаг агента) иначе поменялись бы
    // местами, и «шаг назад» пошёл бы вперёд.
    const QVector<Snapshot> below = stack(cleanRoot, snapshot.path);
    const qint64 topSeq = below.isEmpty() ? 0 : below.last().seq;
    snapshot.seq = qMax(QDateTime::currentMSecsSinceEpoch(), topSeq + 1);
    snapshot.bytes = absent ? QByteArray() : before;
    if (!movedTo.isEmpty()) {
        const QString cleanTo = ProjectPath::canonical(movedTo);
        if (!ProjectPath::insideCanonical(cleanRoot, cleanTo)) {
            if (error)
                *error = QStringLiteral("путь вне проекта: %1").arg(movedTo);
            return {};
        }
        snapshot.movedTo = QDir(cleanRoot).relativeFilePath(cleanTo);
    }
    // id уникален для каждой правки: по нему карточка вызова узнаёт, её ли
    // снимок лежит на диске. Совпадение id у двух правок одного файла и того
    // же текста — не ошибка: вернуть в обоих случаях надо одно и то же.
    snapshot.id = fingerprint(QStringLiteral("%1|%2|%3|%4|%5")
                                  .arg(snapshot.path, snapshot.sha1)
                                  .arg(QDateTime::currentMSecsSinceEpoch())
                                  .arg(int(absent))
                                  .arg(snapshot.movedTo)
                                  .toUtf8())
                      .left(16);

    const QString path = snapPath(cleanRoot, snapshot.path, snapshot.id);
    const QString snapDir = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(snapDir)) {
        if (error)
            *error = QStringLiteral("не создался каталог снимков %1").arg(snapDir);
        return {};
    }
    // В снимке лежит полный текст файла проекта (до правки): каталог и файл —
    // только владельцу. Каталог проекта уровнем выше — тоже: по его именам
    // виден список файлов проекта.
    PrivateFiles::keepOwnerOnly(snapDir, true);
    PrivateFiles::keepOwnerOnly(QFileInfo(snapDir).absolutePath(), true);
    const QByteArray raw = encode(snapshot);
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("снимок не записался: %1").arg(out.errorString());
        return {};
    }
    if (out.write(raw) != raw.size() || !out.commit()) {
        if (error)
            *error = QStringLiteral("снимок не записался: %1").arg(out.errorString());
        return {};
    }
    PrivateFiles::keepOwnerOnly(path, false);
    // Стек не растёт бесконечно: старые слои уходят, когда их больше потолка.
    prune(cleanRoot, snapshot.path);
    return snapshot.id;
}

} // namespace

QString dirPath()
{
    // CHUI_HISTORY_DIR — подмена каталога снимков для тестов и замеров,
    // как CHUI_INDEX_CACHE у индекса: ctest не должен трогать боевую историю.
    const QString override = qEnvironmentVariable("CHUI_HISTORY_DIR");
    if (!override.isEmpty())
        return override;
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
           + QStringLiteral("/history");
}

QString save(const QString &root, const QString &filePath, const QByteArray &before, bool absent,
             QString *error)
{
    return store(root, filePath, before, absent, QString(), error);
}

QString saveMove(const QString &root, const QString &fromPath, const QString &toPath,
                 const QByteArray &before, QString *error)
{
    return store(root, fromPath, before, false, toPath, error);
}

QString restore(const QString &root, const QString &relativePath, const QString &snapshotId,
                const QString &writtenSha1, QString *absolute, QString *sha1,
                QStringList *alsoChanged)
{
    const QString cleanRoot = ProjectPath::canonical(QDir(root).absolutePath());
    const QString path = ProjectPath::canonical(QDir(cleanRoot).absoluteFilePath(relativePath));
    if (!ProjectPath::insideCanonical(cleanRoot, path))
        return QStringLiteral("путь вне проекта: %1").arg(relativePath);

    // Снимок ищется по id, а не «тот, что лежит на файл»: правки одного файла
    // лежат слоями, и своя версия цела, пока до неё не дошли откатом. От
    // чужой версии её по-прежнему отличает отпечаток диска: файл, изменённый
    // после правки, не затирается.
    Snapshot snapshot;
    QString error;
    const QString snap = findSnapshot(cleanRoot, relativePath, snapshotId, &snapshot, &error);
    if (snap.isEmpty())
        return error;

    // Перемещение откатывается обратным mv: файл тот же, изменился только путь.
    // Сверка идёт по новому адресу — старого файла уже нет, и общий блок ниже
    // (где отпечаток диска сравнивается с записанным) отказал бы всегда.
    if (!snapshot.movedTo.isEmpty()) {
        const QString to =
            ProjectPath::canonical(QDir(cleanRoot).absoluteFilePath(snapshot.movedTo));
        if (!ProjectPath::insideCanonical(cleanRoot, to))
            return QStringLiteral("снимок перемещения ведёт вне проекта: %1")
                .arg(snapshot.movedTo);
        QByteArray moved;
        if (!QFile::exists(to))
            return QStringLiteral("%1 больше нет по новому пути — вернуть нечего")
                .arg(snapshot.movedTo);
        if (!readAll(to, &moved))
            return QStringLiteral("%1 не читается: откат не начат").arg(snapshot.movedTo);
        const QString onDisk = fingerprint(moved);
        if (onDisk.compare(writtenSha1, Qt::CaseInsensitive) != 0) {
            return QStringLiteral("%1 изменён после перемещения (на диске %2, после перемещения "
                                  "%3) — вернуть как было нельзя: в файле есть более новые "
                                  "правки")
                .arg(snapshot.movedTo, onDisk, writtenSha1);
        }
        // На старом месте кто-то успел создать файл: обратный mv затёр бы его.
        if (QFile::exists(path))
            return QStringLiteral("%1 уже существует — перемещение не откатить, не затерев его")
                .arg(relativePath);
        if (!QDir().mkpath(QFileInfo(path).absolutePath()))
            return QStringLiteral("не создался каталог для %1").arg(relativePath);
        if (!QFile::rename(to, path))
            return QStringLiteral("%1 не вернулся на старое место").arg(relativePath);
        if (absolute)
            *absolute = path;
        if (sha1)
            *sha1 = snapshot.sha1.isEmpty() ? fingerprint(moved) : snapshot.sha1;
        // Убранный новый путь — тоже событие для языкового сервера.
        if (alsoChanged)
            alsoChanged->append(to);
        // Слой израсходован: его текст теперь на диске (см. previous).
        QFile::remove(snap);
        return {};
    }

    // Что сейчас на диске. Отпечаток сверяется с тем, что записал вызов:
    // файл, изменённый после правки, не затирается — там может быть работа
    // человека, которой в снимке нет.
    QByteArray current;
    const bool exists = QFile::exists(path);
    if (exists && !readAll(path, &current))
        return QStringLiteral("%1 не читается: откат не начат").arg(relativePath);
    const QString disk = exists ? fingerprint(current) : QString();
    if (disk.compare(writtenSha1, Qt::CaseInsensitive) != 0) {
        return QStringLiteral("%1 изменён после правки (на диске %2, после правки %3) — "
                              "вернуть как было нельзя: в файле есть более новые правки")
            .arg(relativePath, exists ? disk : QStringLiteral("нет файла"), writtenSha1);
    }

    if (snapshot.absent) {
        // Файл был создан этой правкой — откат его убирает.
        if (exists && !QFile::remove(path))
            return QStringLiteral("%1 не удалился").arg(relativePath);
        if (absolute)
            *absolute = path;
        if (sha1)
            sha1->clear();
        QFile::remove(snap);
        return {};
    }

    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return QStringLiteral("не создался каталог для %1").arg(relativePath);
    // Тот же QSaveFile, что у правки: при сбое на диске остаётся целый файл,
    // а не половина.
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly))
        return QStringLiteral("%1 не записался: %2").arg(relativePath, out.errorString());
    if (out.write(snapshot.bytes) != snapshot.bytes.size())
        return QStringLiteral("запись %1 прервалась").arg(relativePath);
    if (!out.commit())
        return QStringLiteral("%1 не записался: %2").arg(relativePath, out.errorString());
    if (absolute)
        *absolute = path;
    if (sha1)
        *sha1 = snapshot.sha1.isEmpty() ? fingerprint(snapshot.bytes) : snapshot.sha1;
    // Слой израсходован: тот же текст уже на диске, второй раз его не вернуть
    // (а следующий шаг назад — это слой ниже, см. previous).
    QFile::remove(snap);
    return {};
}

QString preview(const QString &root, const QString &relativePath, const QString &snapshotId,
                bool *absent, QString *error)
{
    if (absent)
        *absent = false;
    const QString cleanRoot = ProjectPath::canonical(QDir(root).absolutePath());
    const QString path = ProjectPath::canonical(QDir(cleanRoot).absoluteFilePath(relativePath));
    if (!ProjectPath::insideCanonical(cleanRoot, path)) {
        if (error)
            *error = QStringLiteral("путь вне проекта: %1").arg(relativePath);
        return {};
    }

    // Снимок — свой у каждой правки: дифф считается против того слоя, который
    // оставила именно эта карточка, а не против последнего в стеке.
    Snapshot snapshot;
    QString decodeError;
    if (findSnapshot(cleanRoot, relativePath, snapshotId, &snapshot, &decodeError).isEmpty()) {
        if (error)
            *error = decodeError;
        return {};
    }
    if (absent)
        *absent = snapshot.absent;
    if (snapshot.absent)
        return {};
    return QString::fromUtf8(snapshot.bytes);
}

QStringList snapshots(const QString &root, const QString &relativePath)
{
    const QString cleanRoot = ProjectPath::canonical(QDir(root).absolutePath());
    QStringList ids;
    // Только стек: прежний единственный снимок файла живёт отдельно и в шагах
    // назад не участвует — он не знает своей пары (своего sha1 на диске).
    const QVector<Snapshot> layers = stack(cleanRoot, relativePath);
    for (const Snapshot &layer : layers)
        ids.prepend(layer.id); // от новых к старым — как их читают в интерфейсе
    return ids;
}

QString previous(const QString &root, const QString &relativePath, const QString &snapshotId)
{
    const QString cleanRoot = ProjectPath::canonical(QDir(root).absolutePath());
    const QVector<Snapshot> layers = stack(cleanRoot, relativePath);
    for (int i = layers.size() - 1; i >= 0; --i) {
        if (layers.at(i).id != snapshotId)
            continue;
        return i > 0 ? layers.at(i - 1).id : QString();
    }
    return {};
}

} // namespace FileHistory
