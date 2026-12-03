// Машинные проверки того, что раньше смотрели глазами вручную:
//  * ClipboardHelper::classify — что лежит в буфере (файлы / картинка / текст /
//    пусто), ужатие картинки, потолок файла, дедуп по хэшу;
//  * ChatImages::parts — правила vision-частей content (тип, data URL, число
//    картинок, бюджет байтов и токенов).
//
// Ничего не требует: ни сети, ни модели, ни экрана. QClipboard в Qt работает
// и на offscreen-платформе (данные mime живут в памяти плагина), поэтому
// буфер здесь настоящий, а не заглушка.

#include "ai/ChatImages.h"
#include "ai/FileTools.h"
#include "ai/PromptOptions.h"
#include "app/ClipboardHelper.h"

#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QMimeData>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QVariantMap>

namespace {
// Файл в каталоге теста: разбору буфера важны путь, размер и mime, а не байты.
QString writeFile(const QTemporaryDir &dir, const QString &name, const QByteArray &bytes)
{
    const QString path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return QString();
    file.write(bytes);
    file.close();
    return path;
}

// Разреженный файл нужного размера: потолок проверяется по QFileInfo::size,
// поэтому мегабайты zeros на диск писать незачем.
QString writeSparseFile(const QTemporaryDir &dir, const QString &name, qint64 bytes)
{
    const QString path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return QString();
    if (!file.resize(bytes))
        return QString();
    file.close();
    return path;
}

// QClipboard забирает QMimeData во владение — new обязателен.
void setClipboardUrls(const QStringList &paths)
{
    auto *mime = new QMimeData;
    QList<QUrl> urls;
    for (const QString &path : paths)
        urls.append(QUrl::fromLocalFile(path));
    mime->setUrls(urls);
    QGuiApplication::clipboard()->setMimeData(mime);
}

void setClipboardImage(const QImage &image)
{
    auto *mime = new QMimeData;
    mime->setImageData(QVariant::fromValue(image));
    // Браузерное «копировать картинку» кладёт рядом и текст — именно этот
    // случай ломал обычную вставку текста.
    mime->setText(QStringLiteral("подпись к картинке"));
    QGuiApplication::clipboard()->setMimeData(mime);
}

void setClipboardText(const QString &text)
{
    auto *mime = new QMimeData;
    mime->setText(text);
    QGuiApplication::clipboard()->setMimeData(mime);
}

// Кадр с редкими точками: PNG от него маленький, а размеры настоящие.
QImage testImage(int width, int height)
{
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(QColor(24, 24, 28));
    for (int y = 0; y < height; y += 16) {
        for (int x = 0; x < width; x += 16)
            image.setPixel(x, y, qRgb(200, 190, 60));
    }
    return image;
}

int pastedPngCount(const QString &path)
{
    const QDir folder(QFileInfo(path).absolutePath());
    return int(folder.entryList({QStringLiteral("paste-*.png")}, QDir::Files).size());
}
} // namespace

class TestClipboard : public QObject
{
    Q_OBJECT

private slots:
    void init();

    void emptyBuffer();
    void textBuffer();
    void fileFromBuffer();
    void missingFile();
    void oversizedFile();
    void imageIsResized();
    void imageIsDedupedByHash();
    void imageKeepsTextFlag();
    void staleSessionsArePurged();

private:
    ClipboardHelper m_helper;
};

void TestClipboard::init()
{
    QGuiApplication::clipboard()->clear();
}

void TestClipboard::emptyBuffer()
{
    const QVariantMap result = m_helper.classify();
    QCOMPARE(result.value(QStringLiteral("type")).toString(), QStringLiteral("none"));
    QVERIFY(result.value(QStringLiteral("attachments")).toList().isEmpty());
    QVERIFY(!result.value(QStringLiteral("hasText")).toBool());
    QVERIFY(result.value(QStringLiteral("error")).toString().isEmpty());
}

void TestClipboard::textBuffer()
{
    setClipboardText(QStringLiteral("просто текст"));
    const QVariantMap result = m_helper.classify();
    // Текст — не наше дело: поле вставляет его само, вложений не появляется.
    QCOMPARE(result.value(QStringLiteral("type")).toString(), QStringLiteral("text"));
    QVERIFY(result.value(QStringLiteral("hasText")).toBool());
    QVERIFY(result.value(QStringLiteral("attachments")).toList().isEmpty());
}

void TestClipboard::fileFromBuffer()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("notes.txt"), QByteArrayLiteral("hello"));
    QVERIFY(!path.isEmpty());

    setClipboardUrls({path});
    const QVariantMap result = m_helper.classify();
    QCOMPARE(result.value(QStringLiteral("type")).toString(), QStringLiteral("file"));

    const QVariantList attachments = result.value(QStringLiteral("attachments")).toList();
    QCOMPARE(int(attachments.size()), 1);
    const QVariantMap file = attachments.first().toMap();
    QCOMPARE(file.value(QStringLiteral("type")).toString(), QStringLiteral("file"));
    QCOMPARE(file.value(QStringLiteral("name")).toString(), QStringLiteral("notes.txt"));
    QCOMPARE(file.value(QStringLiteral("path")).toString(), path);
    // У текстового файла превью нет: в ленте будет имя, а не миниатюра.
    QVERIFY(file.value(QStringLiteral("previewUrl")).toString().isEmpty());
}

void TestClipboard::missingFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    setClipboardUrls({dir.filePath(QStringLiteral("nope.txt"))});

    const QVariantMap result = m_helper.classify();
    // Тип остаётся file: в буфере был url, просто файла уже нет.
    QCOMPARE(result.value(QStringLiteral("type")).toString(), QStringLiteral("file"));
    QVERIFY(result.value(QStringLiteral("attachments")).toList().isEmpty());
    QVERIFY(!result.value(QStringLiteral("error")).toString().isEmpty());
}

void TestClipboard::oversizedFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeSparseFile(dir, QStringLiteral("big.bin"), 11 * 1024 * 1024);
    QVERIFY(!path.isEmpty());

    setClipboardUrls({path});
    const QVariantMap result = m_helper.classify();
    QVERIFY(result.value(QStringLiteral("attachments")).toList().isEmpty());
    const QString error = result.value(QStringLiteral("error")).toString();
    // Причина называется по-человечески и с именем файла, а не «не подходит».
    QVERIFY(error.contains(QStringLiteral("МБ")));
    QVERIFY(error.contains(QStringLiteral("big.bin")));
}

void TestClipboard::imageIsResized()
{
    // 4K-скриншот: до ужатия это было бы 4000×3000 и мегабайты base64.
    setClipboardImage(testImage(4000, 3000));
    const QVariantMap result = m_helper.classify();
    QCOMPARE(result.value(QStringLiteral("type")).toString(), QStringLiteral("image"));

    const QVariantList attachments = result.value(QStringLiteral("attachments")).toList();
    QCOMPARE(int(attachments.size()), 1);
    const QVariantMap image = attachments.first().toMap();
    // 1568 — потолок стороны в ClipboardHelper; пропорции сохранены.
    QCOMPARE(image.value(QStringLiteral("width")).toInt(), 1568);
    QCOMPARE(image.value(QStringLiteral("height")).toInt(), 1176);
    QVERIFY(image.value(QStringLiteral("tokens")).toInt() > 0);
    QVERIFY(image.value(QStringLiteral("sizeBytes")).toDouble() <= 10.0 * 1024 * 1024);

    const QString path = image.value(QStringLiteral("path")).toString();
    QVERIFY(QFileInfo::exists(path));
    // Вложение указывает на ужатый PNG, а не на исходник в буфере.
    QVERIFY(path.endsWith(QStringLiteral(".png")));
}

void TestClipboard::imageIsDedupedByHash()
{
    const QImage image = testImage(800, 600);

    setClipboardImage(image);
    const QVariantMap first = m_helper.classify();
    const QString firstPath = first.value(QStringLiteral("attachments"))
                                  .toList()
                                  .first()
                                  .toMap()
                                  .value(QStringLiteral("path"))
                                  .toString();
    QVERIFY(!firstPath.isEmpty());
    const int before = pastedPngCount(firstPath);

    // Тот же скриншот второй раз: имя файла — префикс хэша, поэтому путь тот
    // же, а новых файлов в каталоге сессии не появляется.
    setClipboardImage(image);
    const QVariantMap second = m_helper.classify();
    const QString secondPath = second.value(QStringLiteral("attachments"))
                                   .toList()
                                   .first()
                                   .toMap()
                                   .value(QStringLiteral("path"))
                                   .toString();
    QCOMPARE(secondPath, firstPath);
    QCOMPARE(pastedPngCount(firstPath), before);
}

void TestClipboard::imageKeepsTextFlag()
{
    setClipboardImage(testImage(120, 90));
    const QVariantMap result = m_helper.classify();
    QCOMPARE(result.value(QStringLiteral("type")).toString(), QStringLiteral("image"));
    // В буфере и картинка, и текст: по этому признаку QML подсказывает
    // Ctrl+Alt+V, иначе текст было бы не вставить.
    QVERIFY(result.value(QStringLiteral("hasText")).toBool());
}

void TestClipboard::staleSessionsArePurged()
{
    // Каталог «упавшего» запуска: pid, которого заведомо нет.
    const QString base = QStandardPaths::writableLocation(QStandardPaths::TempLocation)
                         + QStringLiteral("/chui_ide_clipboard");
    const QString staleDir = base + QStringLiteral("/run-2147480000-20200101-000000");
    QVERIFY(QDir().mkpath(staleDir));
    const QString stalePng = staleDir + QStringLiteral("/paste-dead.png");
    {
        QFile file(stalePng);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("png") == 3);
    }

    // Новый объект — как новый запуск приложения: сессии мёртвых pid уходят.
    // Сессия этого процесса (m_helper) при этом должна остаться живой.
    { ClipboardHelper fresh; }
    QVERIFY(!QDir(staleDir).exists());
}

class TestImageParts : public QObject
{
    Q_OBJECT

private slots:
    void dataUrlNeedsRealFile();
    void partForSingleImage();
    void skipsNonImages();
    void capsImageCount();
    void capsTokenBudget();
    void skipsHugeFile();
    void estimateMatchesSentImages();

private:
    static QVariantMap attachment(const QString &path, int tokens = 0);
};

QVariantMap TestImageParts::attachment(const QString &path, int tokens)
{
    QVariantMap file;
    file.insert(QStringLiteral("name"), QFileInfo(path).fileName());
    file.insert(QStringLiteral("path"), path);
    file.insert(QStringLiteral("type"), QStringLiteral("image"));
    if (tokens > 0)
        file.insert(QStringLiteral("tokens"), tokens);
    return file;
}

void TestImageParts::dataUrlNeedsRealFile()
{
    QVERIFY(ChatImages::dataUrl(QStringLiteral("/nope/never.png")).isEmpty());
}

void TestImageParts::partForSingleImage()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("shot.png"));
    QVERIFY(testImage(64, 64).save(path, "PNG"));

    const QJsonArray parts = ChatImages::parts({attachment(path)});
    QCOMPARE(int(parts.size()), 1);

    const QJsonObject part = parts.first().toObject();
    QCOMPARE(part.value(QStringLiteral("type")).toString(), QStringLiteral("image_url"));
    const QString url =
        part.value(QStringLiteral("image_url")).toObject().value(QStringLiteral("url")).toString();
    QVERIFY(url.startsWith(QStringLiteral("data:image/png;base64,")));
}

void TestImageParts::skipsNonImages()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString textPath =
        writeFile(dir, QStringLiteral("notes.txt"), QByteArrayLiteral("hello"));
    QVERIFY(!textPath.isEmpty());

    QVariantMap textFile;
    textFile.insert(QStringLiteral("path"), textPath);
    textFile.insert(QStringLiteral("type"), QStringLiteral("file"));

    // Не-картинка и пропавший файл не превращаются в часть content.
    const QJsonArray parts = ChatImages::parts({textFile, attachment(QStringLiteral("/nope.png"))});
    QCOMPARE(int(parts.size()), 0);
}

void TestImageParts::capsImageCount()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(testImage(32, 32).save(dir.filePath(QStringLiteral("a.png")), "PNG"));

    QVariantList files;
    for (int i = 0; i < ChatImages::kMaxCount + 2; ++i)
        files.append(attachment(dir.filePath(QStringLiteral("a.png")), 100));

    const QJsonArray parts = ChatImages::parts(files);
    QCOMPARE(int(parts.size()), ChatImages::kMaxCount);
}

void TestImageParts::capsTokenBudget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("a.png"));
    QVERIFY(testImage(32, 32).save(path, "PNG"));

    // Первая картинка едет всегда, вторая уже не влезает в бюджет хода.
    const QJsonArray parts =
        ChatImages::parts({attachment(path, 5000), attachment(path, 5000)});
    QCOMPARE(int(parts.size()), 1);
}

void TestImageParts::skipsHugeFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeSparseFile(dir, QStringLiteral("huge.png"), 11 * 1024 * 1024);
    QVERIFY(!path.isEmpty());

    // Обрезать тяжёлую картинку нельзя: битый data URL хуже, чем «не приложено».
    QVERIFY(ChatImages::dataUrl(path).isEmpty());
    QCOMPARE(int(ChatImages::parts({attachment(path)}).size()), 0);
}

// Индикатор хода показывает оценку тех же картинок, что реально уедут:
// отбор и потолки у parts() и estimateTokens() — общие, иначе «сколько стоит
// картинка» разойдётся с запросом.
void TestImageParts::estimateMatchesSentImages()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("a.png"));
    QVERIFY(testImage(32, 32).save(path, "PNG"));

    QCOMPARE(ChatImages::estimateTokens({attachment(path, 1200)}), 1200);
    // Вторая картинка не влезла в бюджет — в оценке её тоже нет.
    QCOMPARE(ChatImages::estimateTokens({attachment(path, 5000), attachment(path, 5000)}), 5000);
    // Не-картинка и пропавший файл не стоят ничего.
    QVariantMap textFile;
    textFile.insert(QStringLiteral("path"), path);
    textFile.insert(QStringLiteral("type"), QStringLiteral("file"));
    QCOMPARE(ChatImages::estimateTokens({textFile, attachment(QStringLiteral("/nope.png"))}), 0);
}

class TestPromptOptions : public QObject
{
    Q_OBJECT

private slots:
    void arrayOfStrings();
    void stringWithSeparators();
    void numberedAndBulleted();
    void capsCountAndDedupes();
    void nonStringIsEmpty();
};

void TestPromptOptions::arrayOfStrings()
{
    const QJsonArray array{QStringLiteral("да"), QStringLiteral("нет")};
    QCOMPARE(PromptOptions::parse(QJsonValue(array)),
             QStringList({QStringLiteral("да"), QStringLiteral("нет")}));
}

void TestPromptOptions::stringWithSeparators()
{
    // Модель вместо массива присылает строку: кнопки должны появиться всё равно.
    QCOMPARE(PromptOptions::parse(QJsonValue(QStringLiteral("да | нет"))),
             QStringList({QStringLiteral("да"), QStringLiteral("нет")}));
    QCOMPARE(PromptOptions::parse(QJsonValue(QStringLiteral("да/нет; позже"))),
             QStringList({QStringLiteral("да"), QStringLiteral("нет"), QStringLiteral("позже")}));
}

void TestPromptOptions::numberedAndBulleted()
{
    const QStringList expected{QStringLiteral("да"), QStringLiteral("нет")};
    QCOMPARE(PromptOptions::parse(QJsonValue(QStringLiteral("1. да\n2) нет"))), expected);
    QCOMPARE(PromptOptions::parse(QJsonValue(QStringLiteral("- да\n• нет"))), expected);
}

void TestPromptOptions::capsCountAndDedupes()
{
    QJsonArray array;
    for (int i = 0; i < PromptOptions::kMaxCount + 3; ++i)
        array.append(QStringLiteral("вар%1").arg(i));
    array.append(QStringLiteral("вар0")); // дубликат
    QCOMPARE(int(PromptOptions::parse(QJsonValue(array)).size()), PromptOptions::kMaxCount);

    // Длина варианта режется: абзац — это уже не кнопка.
    const QStringList longOne =
        PromptOptions::parse(QJsonValue(QString(500, QLatin1Char('x'))));
    QCOMPARE(longOne.size(), 1);
    QCOMPARE(longOne.first().size(), PromptOptions::kMaxLength);
}

void TestPromptOptions::nonStringIsEmpty()
{
    QVERIFY(PromptOptions::parse(QJsonValue()).isEmpty());
    QVERIFY(PromptOptions::parse(QJsonValue(42)).isEmpty());
    QVERIFY(PromptOptions::parse(QJsonValue(QString())).isEmpty());
}

// Файловые инструменты: то, что раньше проверялось только руками в чате —
// частичное чтение, однозначность find, CRLF/BOM, пакет правок и скелет.
class TestFileTools : public QObject
{
    Q_OBJECT

private slots:
    void readRefusesHugeWithoutRange();
    void readRangeIsNumberedAndClipped();
    void readOutsideProject();
    void editRejectsAmbiguousFind();
    void editKeepsCrlfAndBom();
    void editAcceptsLfFindInCrlfFile();
    void editBatchIsAtomic();
    void writeNeedsFullAccess();
    void skeletonQmlNested();
    void searchFindsLine();
    void readStampsSha1();
    void editRejectsStaleRead();
    void editAcceptsMatchingBase();
    void writeNeedsBaseForExisting();
    void writeOverwriteBypassesBase();
    void writeRejectsStaleRead();
    void writeCreatesNewWithoutBase();
    void writeKeepsCrlfOnOverwrite();
};

namespace {
QJsonObject toolArgs(const QString &path)
{
    return QJsonObject{{QStringLiteral("path"), path}};
}
} // namespace

void TestFileTools::readRefusesHugeWithoutRange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList lines;
    for (int i = 0; i < FileTools::kReadWholeFileLimit + 50; ++i)
        lines.append(QStringLiteral("line %1").arg(i));
    const QString path = writeFile(dir, QStringLiteral("big.cpp"), lines.join('\n').toUtf8());
    QVERIFY(!path.isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("read_file"),
                                                    toolArgs(QStringLiteral("big.cpp")));
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("start_line")));
}

void TestFileTools::readRangeIsNumberedAndClipped()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList lines;
    for (int i = 1; i <= FileTools::kReadRangeLimit + 100; ++i)
        lines.append(QStringLiteral("line %1").arg(i));
    QVERIFY(!writeFile(dir, QStringLiteral("big.txt"), lines.join('\n').toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("big.txt"));
    arguments.insert(QStringLiteral("start_line"), 10);
    arguments.insert(QStringLiteral("end_line"), FileTools::kReadRangeLimit + 90);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), arguments);
    QVERIFY(result.ok);
    // Нумерация абсолютная, диапазон не шире kReadRangeLimit строк.
    QVERIFY(result.output.contains(QStringLiteral("10|line 10")));
    QVERIFY(result.output.contains(QStringLiteral("%1|line %1").arg(FileTools::kReadRangeLimit + 9)));
    QVERIFY(!result.output.contains(QStringLiteral("line %1").arg(FileTools::kReadRangeLimit + 10)));
}

void TestFileTools::readOutsideProject()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(
        context, QStringLiteral("read_file"), toolArgs(QStringLiteral("../../etc/passwd")));
    QVERIFY(!result.ok);
    QVERIFY(result.output.startsWith(QStringLiteral("путь вне проекта")));
}

void TestFileTools::editRejectsAmbiguousFind()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.cpp"),
                                   QByteArrayLiteral("int x = 1;\nint y = 2;\nint x = 1;\n"));
    QVERIFY(!path.isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("int x = 1;"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int x = 3;"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);

    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("2 раз")));
    // Файл не тронут: неоднозначная правка не пишет половину.
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int x = 1;\nint y = 2;\nint x = 1;\n"));
}

void TestFileTools::editKeepsCrlfAndBom()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Файл в CRLF с BOM: правка одного слова не должна переписать весь файл.
    const QByteArray original = QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\ntwo\r\n");
    QVERIFY(!writeFile(dir, QStringLiteral("win.txt"), original).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("win.txt"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("one\ntwo"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("one\nthree"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(result.ok);

    QFile file(dir.filePath(QStringLiteral("win.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    QVERIFY(bytes.startsWith("\xEF\xBB\xBF"));
    QCOMPARE(bytes, QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\nthree\r\n"));
}

void TestFileTools::editAcceptsLfFindInCrlfFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("win.cpp"),
                       QByteArrayLiteral("#include <a>\r\nint main()\r\n{\r\n}\r\n"))
                 .isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("win.cpp"));
    // Модель видит \n после read_file — на диске CRLF, но find должен совпасть.
    arguments.insert(QStringLiteral("find"), QStringLiteral("int main()\n{"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int main()\n{\n    return 0;"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(result.ok);

    QFile file(dir.filePath(QStringLiteral("win.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    QVERIFY(bytes.contains("\r\n    return 0;\r\n"));
    QVERIFY(!bytes.contains("\n    return 0;\n"));
}

void TestFileTools::editBatchIsAtomic()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("alpha\nbeta\ngamma\n");
    QVERIFY(!writeFile(dir, QStringLiteral("b.txt"), original).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonArray edits;
    edits.append(QJsonObject{{QStringLiteral("find"), QStringLiteral("alpha")},
                             {QStringLiteral("replace"), QStringLiteral("ALPHA")}});
    // Вторая правка не находится — пакет не должен применить первую.
    edits.append(QJsonObject{{QStringLiteral("find"), QStringLiteral("delta")},
                             {QStringLiteral("replace"), QStringLiteral("DELTA")}});
    QJsonObject arguments = toolArgs(QStringLiteral("b.txt"));
    arguments.insert(QStringLiteral("edits"), edits);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("правка 2 из 2")));

    QFile file(dir.filePath(QStringLiteral("b.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
}

void TestFileTools::writeNeedsFullAccess()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FileTools::Context context{dir.path(), QStringLiteral("ask")};
    QJsonObject arguments = toolArgs(QStringLiteral("new.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("text"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.startsWith(QStringLiteral("запись запрещена")));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("new.txt"))));
}

void TestFileTools::skeletonQmlNested()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString qml = QStringLiteral(
        "import QtQuick\n"
        "Island {\n"
        "    property string title: \"t\"\n"
        "    ColumnLayout {\n"
        "        function helper() { return 1 }\n"
        "        Item {\n"
        "            Rectangle { }\n"
        "        }\n"
        "    }\n"
        "}\n");
    QVERIFY(!writeFile(dir, QStringLiteral("Panel.qml"), qml.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("file_skeleton"), toolArgs(QStringLiteral("Panel.qml")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("Island {")));
    QVERIFY(result.output.contains(QStringLiteral("ColumnLayout {")));
    QVERIFY(result.output.contains(QStringLiteral("property string title")));
    QVERIFY(result.output.contains(QStringLiteral("function helper()")));
}

void TestFileTools::searchFindsLine()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("src")));
    QVERIFY(!writeFile(dir, QStringLiteral("src/a.cpp"),
                       QByteArrayLiteral("void one();\nvoid target();\n"))
                 .isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("."));
    arguments.insert(QStringLiteral("query"), QStringLiteral("TARGET"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("search_text"), arguments);
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("src/a.cpp:2:")));
}

namespace {
// Отпечаток из шапки read_file: «…, sha1=<40 hex>)».
QString sha1FromOutput(const QString &output)
{
    const int at = output.indexOf(QStringLiteral("sha1="));
    if (at < 0)
        return QString();
    return output.mid(at + 5, 40);
}
} // namespace

// read_file отдаёт модели отпечаток содержимого — с ним edit_file понимает,
// что правка ложится поверх устаревшего чтения.
void TestFileTools::readStampsSha1()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    QVERIFY(result.ok);
    const QString stamp = sha1FromOutput(result.output);
    QCOMPARE(stamp.size(), 40);
    QVERIFY(stamp.toLower() == stamp);
    // Отпечаток считается по байтам на диске — тот же, что увидит edit_file.
    QCOMPARE(stamp,
             QString::fromLatin1(QCryptographicHash::hash(QByteArrayLiteral("int x = 1;\n"),
                                                          QCryptographicHash::Sha1)
                                     .toHex()));
}

void TestFileTools::editRejectsStaleRead()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    const QString stamp = sha1FromOutput(read.output);
    QVERIFY(!stamp.isEmpty());

    // Между чтением и правкой файл изменили снаружи (другое окно, git, человек).
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 2;\n")).isEmpty());

    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("int x = 1;"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int x = 3;"));
    arguments.insert(QStringLiteral("base_sha1"), stamp);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);

    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("изменился после чтения")));
    QVERIFY(result.output.contains(QStringLiteral("перечитай файл")));
    // Чужие изменения целы: устаревшая правка не пишет вовсе.
    QFile file(dir.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int x = 2;\n"));
}

void TestFileTools::editAcceptsMatchingBase()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    const QString stamp = sha1FromOutput(read.output);
    QVERIFY(!stamp.isEmpty());

    // Отпечаток совпал — правка идёт; без base_sha1 поведение прежнее.
    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("int x = 1;"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int x = 3;"));
    arguments.insert(QStringLiteral("base_sha1"), stamp);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(result.ok);

    QFile file(dir.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int x = 3;\n"));
}

// Перезапись существующего файла без отпечатка запрещена: иначе write_file
// остаётся дырой в защите, которая уже работает у edit_file.
void TestFileTools::writeNeedsBaseForExisting()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("one\n");
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), original).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("two\n"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("уже существует")));

    QFile file(dir.filePath(QStringLiteral("a.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
}

// Явный флаг «писать заново» — второй законный путь: модель может заменить
// файл целиком, но обязана сказать это, а не сделать молча.
void TestFileTools::writeOverwriteBypassesBase()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("two\n"));
    arguments.insert(QStringLiteral("overwrite"), true);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("перезапись")));

    QFile file(dir.filePath(QStringLiteral("a.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("two\n"));
}

void TestFileTools::writeRejectsStaleRead()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    const QString stamp = sha1FromOutput(read.output);
    QVERIFY(!stamp.isEmpty());

    // Файл изменили снаружи: запись поверх устаревшего чтения не проходит.
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 2;\n")).isEmpty());

    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("int x = 3;\n"));
    arguments.insert(QStringLiteral("base_sha1"), stamp);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("изменился после чтения")));

    QFile file(dir.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int x = 2;\n"));
}

// Новый файл — не конфликт: base_sha1 не нужен, отпечаток при этом не
// принимается (он относится к другому файлу).
void TestFileTools::writeCreatesNewWithoutBase()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};

    QJsonObject arguments = toolArgs(QStringLiteral("src/new.cpp"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("int main() {}\n"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("новый файл")));

    QFile file(dir.filePath(QStringLiteral("src/new.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int main() {}\n"));

    QJsonObject stale = toolArgs(QStringLiteral("other.cpp"));
    stale.insert(QStringLiteral("content"), QStringLiteral("x\n"));
    stale.insert(QStringLiteral("base_sha1"), QString(40, QLatin1Char('a')));
    const FileTools::Result rejected =
        FileTools::run(context, QStringLiteral("write_file"), stale);
    QVERIFY(!rejected.ok);
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("other.cpp"))));
}

// Перезапись поверх прочитанного сохраняет BOM и CRLF: иначе write_file
// давал бы diff на весь файл там, где edit_file уже аккуратен.
void TestFileTools::writeKeepsCrlfOnOverwrite()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("win.txt"),
                       QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\ntwo\r\n"))
                 .isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("win.txt")));
    const QString stamp = sha1FromOutput(read.output);
    QVERIFY(!stamp.isEmpty());

    QJsonObject arguments = toolArgs(QStringLiteral("win.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("one\nthree\n"));
    arguments.insert(QStringLiteral("base_sha1"), stamp);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(result.ok);

    QFile file(dir.filePath(QStringLiteral("win.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(),
             QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\nthree\r\n"));
}

int main(int argc, char **argv)
{
    // Без экрана: QClipboard на offscreen-платформе держит mime-данные в памяти.
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("chui_ide_tests"));

    int failed = 0;
    {
        TestClipboard clipboard;
        failed += QTest::qExec(&clipboard, argc, argv);
    }
    {
        TestImageParts images;
        failed += QTest::qExec(&images, argc, argv);
    }
    {
        TestPromptOptions options;
        failed += QTest::qExec(&options, argc, argv);
    }
    {
        TestFileTools tools;
        failed += QTest::qExec(&tools, argc, argv);
    }
    return failed;
}

#include "chui_tests.moc"
