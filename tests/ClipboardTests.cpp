// Буфер обмена и части картинок: что лежит в буфере (файлы / картинка /
// текст / пусто), ужатие картинки, потолок файла, дедуп по хэшу, правила
// vision-частей content.
//
// Ничего не требует: ни сети, ни модели, ни экрана. QClipboard в Qt работает
// и на offscreen-платформе (данные mime живут в памяти плагина), поэтому
// буфер здесь настоящий, а не заглушка.

#include "TestCommon.h"
#include "TestSupport.h"

using namespace test_support;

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
    void hasAttachmentFollowsClipboard();
    void imageIsPrivate();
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

// Скриншот — это содержимое экрана, а каталог сессии лежит в общем TMPDIR.
// С umask 022 файл был бы 0644, каталог — 0755: любой локальный пользователь
// читал бы вставленные картинки (а именно они уходят в модель). Права — 0600
// на файл и 0700 на каталог.
// Признак для Ctrl+V в композере — свойство с сигналом: скриншот,
// скопированный уже после открытия окна, тоже должен ловиться.
void TestClipboard::hasAttachmentFollowsClipboard()
{
    QSignalSpy changed(&m_helper, SIGNAL(clipboardChanged()));
    QVERIFY(!m_helper.hasAttachment());

    setClipboardImage(testImage(120, 90));
    QVERIFY(changed.count() >= 1);
    QVERIFY(m_helper.hasAttachment());

    setClipboardText(QStringLiteral("просто текст"));
    QVERIFY(!m_helper.hasAttachment());
}

void TestClipboard::imageIsPrivate()
{
    setClipboardImage(testImage(800, 600));
    const QVariantMap result = m_helper.classify();
    const QVariantList attachments = result.value(QStringLiteral("attachments")).toList();
    QCOMPARE(int(attachments.size()), 1);
    const QString path = attachments.first().toMap().value(QStringLiteral("path")).toString();
    QVERIFY(QFileInfo::exists(path));

    const QFileDevice::Permissions file = QFileInfo(path).permissions();
    QVERIFY(file.testFlag(QFileDevice::ReadOwner));
    QVERIFY(!file.testFlag(QFileDevice::ReadGroup));
    QVERIFY(!file.testFlag(QFileDevice::ReadOther));

    const QFileDevice::Permissions folder = QFileInfo(QFileInfo(path).absolutePath()).permissions();
    QVERIFY(folder.testFlag(QFileDevice::ExeOwner));
    QVERIFY(!folder.testFlag(QFileDevice::ExeGroup));
    QVERIFY(!folder.testFlag(QFileDevice::ExeOther));
    QVERIFY(!folder.testFlag(QFileDevice::ReadOther));
}

void TestClipboard::staleSessionsArePurged()
{
    // Каталог «упавшего» запуска: pid, которого заведомо нет.
    const QString base = QStandardPaths::writableLocation(QStandardPaths::TempLocation) +
                         QStringLiteral("/chui_ide_clipboard");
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
    {
        ClipboardHelper fresh;
    }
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
    const QJsonArray parts = ChatImages::parts({attachment(path, 5000), attachment(path, 5000)});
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
    const QStringList longOne = PromptOptions::parse(QJsonValue(QString(500, QLatin1Char('x'))));
    QCOMPARE(longOne.size(), 1);
    QCOMPARE(longOne.first().size(), PromptOptions::kMaxLength);
}

void TestPromptOptions::nonStringIsEmpty()
{
    QVERIFY(PromptOptions::parse(QJsonValue()).isEmpty());
    QVERIFY(PromptOptions::parse(QJsonValue(42)).isEmpty());
    QVERIFY(PromptOptions::parse(QJsonValue(QString())).isEmpty());
}


// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestClipboard(int argc, char **argv)
{
    TestClipboard test;
    return QTest::qExec(&test, argc, argv);
}

int runTestImageParts(int argc, char **argv)
{
    TestImageParts test;
    return QTest::qExec(&test, argc, argv);
}

int runTestPromptOptions(int argc, char **argv)
{
    TestPromptOptions test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "ClipboardTests.moc"
