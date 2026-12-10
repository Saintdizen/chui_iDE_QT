// Машинные проверки того, что раньше смотрели глазами вручную:
//  * ClipboardHelper::classify — что лежит в буфере (файлы / картинка / текст /
//    пусто), ужатие картинки, потолок файла, дедуп по хэшу;
//  * ChatImages::parts — правила vision-частей content (тип, data URL, число
//    картинок, бюджет байтов и токенов);
//  * ChatUsage — разбор usage у разных провайдеров и строка индикатора;
//  * AiBalance — остаток на счёте из /user/balance (только явные данные);
//  * ModelCaps — возможности моделей из /models (только явные).
//
// Ничего не требует: ни сети, ни модели, ни экрана. QClipboard в Qt работает
// и на offscreen-платформе (данные mime живут в памяти плагина), поэтому
// буфер здесь настоящий, а не заглушка.

#include "ai/ChatController.h"
#include "ai/AiBalance.h"
#include "ai/ChatImages.h"
#include "ai/ChatThreads.h"
#include "ai/ChatUsage.h"
#include "ai/Markdown.h"
#include "ai/ContextBudget.h"
#include "ai/FileHistory.h"
#include "ai/FileTools.h"
#include "ai/ModelCaps.h"
#include "ai/ProjectIndex.h"
#include "ai/PromptOptions.h"
#include "ai/Skeleton.h"
#include "ai/ToolSchema.h"
#include "ai/WebTools.h"
#include "app/ClipboardHelper.h"
#include "app/Notifier.h"
#include "ast/AstTokens.h"
#include "document/CodeDocument.h"
#include "editor/CodeEditorItem.h"
#include "editor/EditorSettings.h"
#include "editor/CppHighlighter.h"
#include "lsp/DiagnosticsModel.h"
#include "lsp/LspClient.h"
#include "lsp/LspManager.h"
#include "lsp/LspSettings.h"
#include "node/NodeRunner.h"
#include "project/FileTreeModel.h"
#include "project/GitStatus.h"
#include "project/ProjectPath.h"
#include "project/ProjectReplace.h"
#include "project/ProjectSearchModel.h"
#include "python/PythonRunner.h"
#include "python/PythonSettings.h"
#include "terminal/CommandLineTracker.h"
#include "terminal/TerminalHistory.h"
#include "terminal/TerminalProcess.h"
#include "terminal/TerminalSearch.h"
#include "terminal/TerminalSession.h"
#include "terminal/TerminalTabs.h"
#include "terminal/VtScreen.h"

#include <QBuffer>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTextBlock>
#include <QTextCursor>
#include <QTimer>
#include <QTextDocument>

#include <utility>
#include <QTextLayout>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUrl>
#include <QVariantMap>

#include <memory>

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

// Файловые инструменты: то, что раньше проверялось только руками в чате —
// частичное чтение, однозначность find, CRLF/BOM, пакет правок и скелет.
class TestFileTools : public QObject
{
    Q_OBJECT

private slots:
    void readRefusesHugeWithoutRange();
    void readRangeIsNumberedAndClipped();
    void readOutsideProject();
    void readOutsideViaSymlink();
    void editRejectsAmbiguousFind();
    void editKeepsCrlfAndBom();
    void editAcceptsLfFindInCrlfFile();
    void editBatchIsAtomic();
    void writeNeedsFullAccess();
    void skeletonQmlNested();
    void skeletonMultiLineSignature();
    void skeletonSkipsLambdaBody();
    void skeletonPythonDecoratorAndMultiline();
    void skeletonJsExportArrow();
    void skeletonTypescript();
    void skeletonKeepsBomOutOfSignature();
    void skeletonCtorInitListBrace();
    void skeletonQtMacrosSurvive();
    void skeletonTemplatePrefix();
    void skeletonTsAmbientModuleOnce();
    void skeletonRefusesHugeFile();
    void searchFindsLine();
    void readStampsSha1();
    void editRejectsStaleRead();
    void editAcceptsMatchingBase();
    void writeNeedsBaseForExisting();
    void writeOverwriteBypassesBase();
    void writeRejectsStaleRead();
    void writeCreatesNewWithoutBase();
    void writeKeepsCrlfOnOverwrite();
    void readBudgetCutsRangeHonestly();
    void readBudgetCountsBytes();
    void readRefusesDenseFileWithoutRange();
    void readCutsSingleHugeLine();
    void readReportsJournalStamp();
    void editWithoutBaseRejectsCommandChange();
    void editWithoutBaseAcceptsFreshRead();
    void editUpdatesJournal();
    void writeOverwriteRejectsCommandChange();
    void globFilesByMask();
    void readFilesByMask();
    void globSelectsAlphabetically();
    void readFilesRegistersStamps();
    void clipKeepsBudget();
    void readKeepsTailHintOnDeepPath();
    void detectsTestCommand();
    void referencesShowContext();
    void diagnosticsListFormat();
    void serverEditsApplyFromEnd();
    void serverEditsKeepBomAndCrlf();
    void serverEditsRejectOverlapAndOutside();
    void serverEditsClampEndOfFile();
    void serverEditsNeedFullAccess();
    void editSavesSnapshotForUndo();
    void snapshotSupersededByNextEdit();
    void snapshotRefusesChangedFile();
    void writeSnapshotDeletesCreatedFile();
    void snapshotFailureKeepsEdit();
    void deleteRefusesWithoutFullAccess();
    void deleteRefusesDirectory();
    void deleteRestoresByUndo();
    void deleteRefusesWhenSnapshotFails();
    void moveReversesByUndo();
    void moveRefusesExistingDestination();
    void moveRefusesStaleRead();
    void moveUndoRefusesEditedDestination();
    void editSymbolBodyKeepsBracesAndIndent();
    void editSymbolReplacesWholeNode();
    void editSymbolRefusesOverload();
    void editSymbolSuggestsNames();
    void editSymbolWithoutGrammarRefuses();
    void editLinesReplaceRange();
    void editLinesOutsideFileRefuses();
    void editSymbolBatchAppliesFromEnd();
    void editRefusesMixedBatch();
    void editSymbolPythonBody();
    void editSymbolQmlBody();
    void editSymbolAfterQtMacro();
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
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("big.cpp")));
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
    QVERIFY(
        result.output.contains(QStringLiteral("%1|line %1").arg(FileTools::kReadRangeLimit + 9)));
    QVERIFY(
        !result.output.contains(QStringLiteral("line %1").arg(FileTools::kReadRangeLimit + 10)));
}

// Замер по проекту: 400 строк — это 19-29 КБ, то есть в бюджет вывода 12 КБ
// влезает ≈160-250 строк. Раньше clip() резал вывод уже после шапки — модель
// видела «строки 1-400» и не знала, где остановилась. Теперь шапка правдива,
// а хвост говорит, с какой строки продолжать.
void TestFileTools::readBudgetCutsRangeHonestly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList lines;
    for (int i = 1; i <= 400; ++i)
        lines.append(QStringLiteral("%1:%2")
                         .arg(i, 4, 10, QLatin1Char('0'))
                         .arg(QString(90, QLatin1Char('x'))));
    QVERIFY(!writeFile(dir, QStringLiteral("dense.cpp"), lines.join('\n').toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("dense.cpp"));
    arguments.insert(QStringLiteral("start_line"), 1);
    arguments.insert(QStringLiteral("end_line"), 400);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), arguments);
    QVERIFY(result.ok);
    // Вывод в бюджете и не «обрезан» клипом вслепую.
    QVERIFY(result.output.size() <= FileTools::kToolClipLimit);
    QVERIFY(!result.output.contains(QStringLiteral("… ответ обрезан")));
    QVERIFY(!result.output.contains(QStringLiteral("строки 1-400")));
    QVERIFY(result.output.contains(QStringLiteral("дальше не прочитано")));
    QVERIFY(result.output.contains(QStringLiteral("продолжай с start_line=")));
}

// Бюджет вывода — в байтах UTF-8, а не в символах: кириллица занимает два
// байта на символ, и по QString::size() в те же 12 КБ влезало вдвое больше
// обещанного (24 КБ), после чего вывод молча срезал clip() — под шапкой
// «строки 1-400», из которых модель видела половину и не знала каких.
void TestFileTools::readBudgetCountsBytes()
{
    // Линейка бюджета: 500 «я» — это килобайт, а не 500 байт.
    QCOMPARE(FileTools::utf8Bytes(QString(500, QChar(0x044F))), 1000);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList lines;
    for (int i = 1; i <= 400; ++i) {
        lines.append(QStringLiteral("%1:%2")
                         .arg(i, 4, 10, QLatin1Char('0'))
                         .arg(QString(45, QChar(0x044F)))); // 45 символов = 90 байт
    }
    QVERIFY(!writeFile(dir, QStringLiteral("cyr.cpp"), lines.join('\n').toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("cyr.cpp"));
    arguments.insert(QStringLiteral("start_line"), 1);
    arguments.insert(QStringLiteral("end_line"), 400);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), arguments);
    QVERIFY(result.ok);
    // Бюджет в байтах соблюдён, и режет его счёт строк, а не clip() в конце.
    QVERIFY(FileTools::utf8Bytes(result.output) <= FileTools::kToolClipLimit);
    QVERIFY(!result.output.contains(QStringLiteral("… ответ обрезан")));
    QVERIFY(result.output.contains(QStringLiteral("дальше не прочитано")));

    // 12 КБ — это ≈120 таких строк, а не 240, как вышло бы по числу символов.
    const QString marker = QStringLiteral("(строки 1-");
    const int at = result.output.indexOf(marker);
    QVERIFY(at >= 0);
    int digitsEnd = at + marker.size();
    while (digitsEnd < result.output.size() && result.output.at(digitsEnd).isDigit())
        ++digitsEnd;
    const int shown = result.output.mid(at + marker.size(), digitsEnd - at - marker.size()).toInt();
    QVERIFY2(shown > 0 && shown < 200, qPrintable(QString::number(shown)));
}

// Число строк само по себе не защищает: 50 строк по 500 символов — это 25 КБ,
// больше всего бюджета. Без диапазона такой файл не читается, иначе модель
// получила бы обрезанный огрызок без понятной причины.
void TestFileTools::readRefusesDenseFileWithoutRange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList lines;
    for (int i = 0; i < 50; ++i)
        lines.append(QString(500, QLatin1Char('y')));
    QVERIFY(!writeFile(dir, QStringLiteral("dense.txt"), lines.join('\n').toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("dense.txt")));
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("start_line")));
    QVERIFY(result.output.contains(QStringLiteral("КБ")));
}

// Строка минифицированного файла бывает длиннее всего бюджета: режем её сами
// и помечаем, а не отдаём клипу весь вывод вместе с шапкой.
void TestFileTools::readCutsSingleHugeLine()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("min.js"), QString(20000, QLatin1Char('z')).toUtf8())
                 .isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("min.js"));
    arguments.insert(QStringLiteral("start_line"), 1);
    arguments.insert(QStringLiteral("end_line"), 1);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(result.output.size() <= FileTools::kToolClipLimit);
    QVERIFY(result.output.contains(QStringLiteral("строки 1-1")));
    QVERIFY(result.output.contains(QStringLiteral("длинные строки обрезаны")));
}

void TestFileTools::readOutsideProject()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("read_file"),
                                                    toolArgs(QStringLiteral("../../etc/passwd")));
    QVERIFY(!result.ok);
    QVERIFY(result.output.startsWith(QStringLiteral("путь вне проекта")));
}

// Ссылка внутри дерева — не часть проекта: после разворота путь оказывается
// вне корня, и читать через неё нельзя ни по имени, ни маской.
void TestFileTools::readOutsideViaSymlink()
{
    QTemporaryDir dir;
    QTemporaryDir outside;
    QVERIFY(dir.isValid() && outside.isValid());
    QVERIFY(!writeFile(outside, QStringLiteral("secret.txt"), QByteArrayLiteral("x\n")).isEmpty());
    if (!QFile::link(outside.path(), dir.path() + QStringLiteral("/link")))
        QSKIP("символические ссылки не поддерживаются");

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result direct = FileTools::run(context, QStringLiteral("read_file"),
                                                    toolArgs(QStringLiteral("link/secret.txt")));
    QVERIFY(!direct.ok);
    QVERIFY(direct.output.startsWith(QStringLiteral("путь вне проекта")));

    // read_files идёт через globFiles: пути оттуда раньше читались как есть.
    QJsonObject glob = toolArgs(QString());
    glob.insert(QStringLiteral("pattern"), QStringLiteral("link/*"));
    const FileTools::Result listed = FileTools::run(context, QStringLiteral("read_files"), glob);
    QVERIFY(!listed.output.contains(QStringLiteral("sha1=")));
    QVERIFY(listed.output.contains(QStringLiteral("путь вне проекта")));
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

// Правка тела символа: адрес — имя из file_skeleton, а не дословный find.
// Скобки, отступ и конец объявления берёт файл, поэтому модель не копирует
// старый текст и не промахивается отступом.
void TestFileTools::editSymbolBodyKeepsBracesAndIndent()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Объявление в классе и определение ниже: правится определение, то есть то,
    // у которого есть тело.
    const QByteArray original = QByteArrayLiteral("class Widget\n"
                                                  "{\n"
                                                  "public:\n"
                                                  "    void paint();\n"
                                                  "};\n"
                                                  "\n"
                                                  "void Widget::paint()\n"
                                                  "{\n"
                                                  "    old();\n"
                                                  "}\n");
    QVERIFY(!writeFile(dir, QStringLiteral("w.cpp"), original).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("w.cpp"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("paint"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("first();\nsecond();"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));

    QFile file(dir.filePath(QStringLiteral("w.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QByteArray bytes = file.readAll();
    QVERIFY(bytes.contains("    void paint();"));
    QVERIFY2(bytes.contains("{\n    first();\n    second();\n}\n"), bytes.constData());
    QVERIFY(!bytes.contains("old()"));
    file.close();

    // Тот же символ с уже отступленным телом: отступ не удваивается.
    arguments = toolArgs(QStringLiteral("w.cpp"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("Widget::paint"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("    third();\n"));
    const FileTools::Result second =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(second.ok, qPrintable(second.output));
    QVERIFY(file.open(QIODevice::ReadOnly));
    bytes = file.readAll();
    QVERIFY2(bytes.contains("{\n    third();\n}\n"), bytes.constData());
}

// Правка объявления целиком: replace вместо body. Хвост файла остаётся на месте,
// а строка с объявлением не задваивается.
void TestFileTools::editSymbolReplacesWholeNode()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("void run()\n"
                                                  "{\n"
                                                  "    a();\n"
                                                  "}\n"
                                                  "\n"
                                                  "// хвост\n");
    QVERIFY(!writeFile(dir, QStringLiteral("r.cpp"), original).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("r.cpp"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("run"));
    arguments.insert(QStringLiteral("replace"),
                     QStringLiteral("void run(int count)\n{\n    b(count);\n}"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));

    QFile file(dir.filePath(QStringLiteral("r.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("void run(int count)\n"
                                               "{\n"
                                               "    b(count);\n"
                                               "}\n"
                                               "\n"
                                               "// хвост\n"));
}

// Перегрузки: два объявления с телом и одним именем — адрес неоднозначен, и
// угадывать нечего. Отказ называет строки, а файл не меняется.
void TestFileTools::editSymbolRefusesOverload()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("void run(int a)\n"
                                                  "{\n"
                                                  "    one();\n"
                                                  "}\n"
                                                  "\n"
                                                  "void run(double b)\n"
                                                  "{\n"
                                                  "    two();\n"
                                                  "}\n");
    QVERIFY(!writeFile(dir, QStringLiteral("o.cpp"), original).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("o.cpp"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("run"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("three();"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY2(result.output.contains(QStringLiteral("есть в 2 местах")), qPrintable(result.output));
    QVERIFY(result.output.contains(QStringLiteral("строки 1-4")));
    QFile file(dir.filePath(QStringLiteral("o.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
}

// Ненайденный символ отвечает списком объявлений файла: без него модель гадает
// имя и тратит на это шаг.
void TestFileTools::editSymbolSuggestsNames()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("s.cpp"),
                       QByteArrayLiteral("class Widget\n"
                                         "{\n"
                                         "public:\n"
                                         "    void paint();\n"
                                         "};\n"))
                 .isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("s.cpp"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("repaint"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("x();"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY2(result.output.contains(QStringLiteral("не найден")), qPrintable(result.output));
    QVERIFY2(result.output.contains(QStringLiteral("Widget::paint")), qPrintable(result.output));
}

// Язык без грамматики: структурная адресация честно отказывает и называет то,
// что работает всегда, — find и номера строк.
void TestFileTools::editSymbolWithoutGrammarRefuses()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("n.txt"), QByteArrayLiteral("one\ntwo\n")).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("n.txt"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("one"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("three"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY2(result.output.contains(QStringLiteral("start_line/end_line")),
             qPrintable(result.output));
}

// Диапазон строк — третий адрес правки: номера из read_file. Строки заменяются
// целиком, и в выводе видно, что именно легло на диск.
void TestFileTools::editLinesReplaceRange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("l.txt"), QByteArrayLiteral("alpha\nbeta\ngamma\ndelta\n"))
             .isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("l.txt"));
    arguments.insert(QStringLiteral("start_line"), 2);
    arguments.insert(QStringLiteral("end_line"), 3);
    arguments.insert(QStringLiteral("replace"), QStringLiteral("BETA\nGAMMA"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));

    QFile file(dir.filePath(QStringLiteral("l.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("alpha\nBETA\nGAMMA\ndelta\n"));
    // Диф в ответе: модель видит результат, не перечитывая файл.
    QVERIFY2(result.output.contains(QStringLiteral("@@ строки 2")), qPrintable(result.output));
    QVERIFY(result.output.contains(QStringLiteral("- beta")));
    QVERIFY(result.output.contains(QStringLiteral("+ BETA")));
}

// Строка за концом файла — отказ, а не молчаливое обрезание диапазона.
void TestFileTools::editLinesOutsideFileRefuses()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("l.txt"), QByteArrayLiteral("one\n")).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("l.txt"));
    arguments.insert(QStringLiteral("start_line"), 3);
    arguments.insert(QStringLiteral("replace"), QStringLiteral("x"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY2(result.output.contains(QStringLiteral("вне файла")), qPrintable(result.output));
}

// Пакет структурных правок: границы считаются по исходному тексту и применяются
// от конца к началу, поэтому правка выше не съезжает от правки ниже.
void TestFileTools::editSymbolBatchAppliesFromEnd()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("class A\n"
                                                  "{\n"
                                                  "public:\n"
                                                  "    void one()\n"
                                                  "    {\n"
                                                  "        a();\n"
                                                  "    }\n"
                                                  "\n"
                                                  "    void two()\n"
                                                  "    {\n"
                                                  "        b();\n"
                                                  "    }\n"
                                                  "};\n");
    QVERIFY(!writeFile(dir, QStringLiteral("b.cpp"), original).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonArray edits;
    edits.append(QJsonObject{{QStringLiteral("symbol"), QStringLiteral("one")},
                             {QStringLiteral("body"), QStringLiteral("first();\nsecond();")}});
    edits.append(QJsonObject{{QStringLiteral("symbol"), QStringLiteral("two")},
                             {QStringLiteral("body"), QStringLiteral("third();")}});
    QJsonObject arguments = toolArgs(QStringLiteral("b.cpp"));
    arguments.insert(QStringLiteral("edits"), edits);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));
    QVERIFY2(result.output.contains(QStringLiteral("правок 2")), qPrintable(result.output));

    QFile file(dir.filePath(QStringLiteral("b.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    QVERIFY2(bytes.contains("{\n        first();\n        second();\n    }"), bytes.constData());
    QVERIFY2(bytes.contains("{\n        third();\n    }"), bytes.constData());
}

// Смешивать адреса в одном пакете нельзя: вторая правка считалась бы по
// координатам, съехавшим от первой.
void TestFileTools::editRefusesMixedBatch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("alpha\nbeta\n");
    QVERIFY(!writeFile(dir, QStringLiteral("m.txt"), original).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonArray edits;
    edits.append(QJsonObject{{QStringLiteral("find"), QStringLiteral("alpha")},
                             {QStringLiteral("replace"), QStringLiteral("ALPHA")}});
    edits.append(QJsonObject{{QStringLiteral("start_line"), 2},
                             {QStringLiteral("replace"), QStringLiteral("BETA")}});
    QJsonObject arguments = toolArgs(QStringLiteral("m.txt"));
    arguments.insert(QStringLiteral("edits"), edits);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY2(result.output.contains(QStringLiteral("смешаны")), qPrintable(result.output));
    QFile file(dir.filePath(QStringLiteral("m.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
}

// Python: тело — блок без скобок, отступ остаётся синтаксисом, а не украшением.
void TestFileTools::editSymbolPythonBody()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("p.py"),
                       QByteArrayLiteral("class A:\n"
                                         "    def run(self):\n"
                                         "        return 1\n"))
                 .isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("p.py"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("run"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("return 2"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));
    QFile file(dir.filePath(QStringLiteral("p.py")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("class A:\n"
                                               "    def run(self):\n"
                                               "        return 2\n"));
}

// QML: тело функции в фигурных скобках разворачивается в блок с отступом файла,
// а имя символа включает контейнеры объектов.
void TestFileTools::editSymbolQmlBody()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("Panel.qml"),
                       QByteArrayLiteral("Island {\n"
                                         "    ColumnLayout {\n"
                                         "        function helper() { return 1 }\n"
                                         "    }\n"
                                         "}\n"))
                 .isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("Panel.qml"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("Island::ColumnLayout::helper"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("return 2"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));
    QFile file(dir.filePath(QStringLiteral("Panel.qml")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    QVERIFY2(bytes.contains("        function helper() {\n"
                            "            return 2\n"
                            "        }"),
             bytes.constData());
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
    const QString qml = QStringLiteral("import QtQuick\n"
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
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("Panel.qml")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("Island {")));
    QVERIFY(result.output.contains(QStringLiteral("ColumnLayout {")));
    QVERIFY(result.output.contains(QStringLiteral("property string title")));
    QVERIFY(result.output.contains(QStringLiteral("function helper()")));
}

// AST: сигнатура, разнесённая на строки, склеивается в одну, а тело функции
// в скелет не попадает — эвристика по отступам такие строки пропускала.
void TestFileTools::skeletonMultiLineSignature()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: cpp-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString cpp = QStringLiteral("class Widget {\n"
                                       "    void target(int a,\n"
                                       "                int b) const {\n"
                                       "        secretCall(a, b);\n"
                                       "    }\n"
                                       "};\n");
    QVERIFY(!writeFile(dir, QStringLiteral("widget.h"), cpp.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("widget.h")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("class Widget {")));
    QVERIFY(result.output.contains(QStringLiteral("void target(int a, int b) const {")));
    QVERIFY(!result.output.contains(QStringLiteral("secretCall")));
}

// Инициализатор поля с лямбдой — не ложная строка: тело лямбды отрезается
// узлом, а не первым «{» в тексте.
void TestFileTools::skeletonSkipsLambdaBody()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: cpp-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString cpp = QStringLiteral("struct Holder {\n"
                                       "    std::function<void(int)> cb = [this](int v) {\n"
                                       "        counter += v;\n"
                                       "    };\n"
                                       "    int size = 0;\n"
                                       "};\n");
    QVERIFY(!writeFile(dir, QStringLiteral("holder.h"), cpp.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("holder.h")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("cb = [this](int v) {")));
    QVERIFY(!result.output.contains(QStringLiteral("counter += v")));
    QVERIFY(result.output.contains(QStringLiteral("int size = 0;")));
}

void TestFileTools::skeletonPythonDecoratorAndMultiline()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: python-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString py = QStringLiteral("class Store(Base):\n"
                                      "    def put(self, key,\n"
                                      "            value):\n"
                                      "        hidden = 1\n"
                                      "        return value\n"
                                      "\n"
                                      "@cached\n"
                                      "def helper(a):\n"
                                      "    return a\n");
    QVERIFY(!writeFile(dir, QStringLiteral("store.py"), py.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("store.py")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("class Store(Base):")));
    QVERIFY(result.output.contains(QStringLiteral("def put(self, key, value):")));
    QVERIFY(result.output.contains(QStringLiteral("@cached")));
    QVERIFY(result.output.contains(QStringLiteral("def helper(a):")));
    QVERIFY(!result.output.contains(QStringLiteral("hidden")));
}

void TestFileTools::skeletonJsExportArrow()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: js-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString js = QStringLiteral("export const sum = (a,\n"
                                      "                    b) => a + b;\n"
                                      "export function run(x) {\n"
                                      "    internal(x);\n"
                                      "}\n"
                                      "const hidden = { deep: 1 };\n");
    QVERIFY(!writeFile(dir, QStringLiteral("api.js"), js.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("api.js")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("export const sum = (a, b) => a + b;")));
    QVERIFY(result.output.contains(QStringLiteral("export function run(x) {")));
    QVERIFY(!result.output.contains(QStringLiteral("internal(x)")));
    QVERIFY(!result.output.contains(QStringLiteral("hidden")));
}

// BOM и CRLF снимаются до разбора: иначе первый узел начинается с U+FEFF
// и сигнатура первого объявления выглядит мусором.
// TypeScript — своя грамматика (не JS): интерфейсы, типы и сигнатуры без тел
// в JS-разборе были бы ошибками, и скелет свалился бы на эвристику.
void TestFileTools::skeletonTypescript()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: ts-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString ts = QStringLiteral("export interface Point {\n"
                                      "    x: number;\n"
                                      "    y: number;\n"
                                      "}\n"
                                      "type Id = string;\n"
                                      "export class Store implements Point {\n"
                                      "    x = 0;\n"
                                      "    constructor(private readonly name: string) {}\n"
                                      "    save(): void {\n"
                                      "        hidden();\n"
                                      "    }\n"
                                      "}\n");
    QVERIFY(!writeFile(dir, QStringLiteral("store.ts"), ts.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("store.ts")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("export interface Point {")));
    QVERIFY(result.output.contains(QStringLiteral("type Id = string;")));
    QVERIFY(result.output.contains(QStringLiteral("export class Store implements Point {")));
    QVERIFY(result.output.contains(QStringLiteral("save(): void {")));
    // Тело метода в скелет не попадает.
    QVERIFY(!result.output.contains(QStringLiteral("hidden")));
}

void TestFileTools::skeletonKeepsBomOutOfSignature()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: cpp-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray raw =
        QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("void first() {\r\n}\r\n");
    QVERIFY(!writeFile(dir, QStringLiteral("bom.cpp"), raw).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("bom.cpp")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("1|void first() {")));
    QVERIFY(!result.output.contains(QChar(0xFEFF)));
}

// Список инициализации конструктора: «{» в нём — инициализатор поля, а не
// тело. Срез по первому «{» отрезал у такой сигнатуры конец.
void TestFileTools::skeletonCtorInitListBrace()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: cpp-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString cpp = QStringLiteral("struct Vec {\n"
                                       "    Vec() : m_x(0), m_arr{1, 2, 3} {}\n"
                                       "    int m_x;\n"
                                       "    int m_arr[3];\n"
                                       "};\n");
    QVERIFY(!writeFile(dir, QStringLiteral("vec.cpp"), cpp.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("vec.cpp")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("Vec() : m_x(0), m_arr{1, 2, 3} {")));
    QVERIFY(result.output.contains(QStringLiteral("int m_arr[3];")));
}

// Qt-макросы пишут без точки с запятой, и разбор уезжал: класс вместе с
// Q_PROPERTY пропадал из скелета целиком. Догоняющие «;» расставляются без
// сдвига строк — по номерам из скелета потом идут read_file и edit_file.
void TestFileTools::skeletonQtMacrosSurvive()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: cpp-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString h = QStringLiteral("Q_DECLARE_METATYPE(QVector<int>)\n"
                                     "\n"
                                     "class Panel : public QObject {\n"
                                     "    Q_OBJECT\n"
                                     "    Q_PROPERTY(int count\n"
                                     "               READ count\n"
                                     "               NOTIFY countChanged)\n"
                                     "    QML_ELEMENT\n"
                                     "public:\n"
                                     "    Q_INVOKABLE void reload();\n"
                                     "};\n");
    QVERIFY(!writeFile(dir, QStringLiteral("panel.h"), h.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("panel.h")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("Q_DECLARE_METATYPE(QVector<int>)")));
    QVERIFY(result.output.contains(QStringLiteral("class Panel : public QObject {")));
    QVERIFY(result.output.contains(QStringLiteral("Q_OBJECT")));
    QVERIFY(result.output.contains(
        QStringLiteral("Q_PROPERTY(int count READ count NOTIFY countChanged)")));
    QVERIFY(result.output.contains(QStringLiteral("QML_ELEMENT")));
    QVERIFY(result.output.contains(QStringLiteral("Q_INVOKABLE void reload();")));
}

// Параметры шаблона — часть сигнатуры: без префикса шаблонный класс не
// отличить от обычного, а requires-условие терялось вовсе.
void TestFileTools::skeletonTemplatePrefix()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: cpp-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString cpp = QStringLiteral("template <typename T>\n"
                                       "struct Outer {\n"
                                       "    template <typename U>\n"
                                       "    void put(U value);\n"
                                       "};\n"
                                       "\n"
                                       "template <typename T>\n"
                                       "requires std::integral<T>\n"
                                       "T clamp(T v) { return v; }\n");
    QVERIFY(!writeFile(dir, QStringLiteral("outer.h"), cpp.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("outer.h")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("template <typename T> struct Outer {")));
    QVERIFY(result.output.contains(QStringLiteral("template <typename U> void put(U value);")));
    QVERIFY(result.output.contains(
        QStringLiteral("template <typename T> requires std::integral<T> T clamp(T v) {")));
}

// «module» — имя и у declare-объявления, и ключевого слова внутри него: пока
// безымянные токены не отсеивались, строка выводилась дважды.
void TestFileTools::skeletonTsAmbientModuleOnce()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: ts-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString ts = QStringLiteral("declare module \"ext\" {\n"
                                      "    export function f(a: string): number;\n"
                                      "}\n");
    QVERIFY(!writeFile(dir, QStringLiteral("ext.d.ts"), ts.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("ext.d.ts")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("module \"ext\" {")));
    QCOMPARE(int(result.output.count(QStringLiteral("module"))), 1);
}

// Скелет читает файл целиком — и потолок у него тот же, что у обзора по маске
// (kGlobHashLimit): минифицированная сборка в 40 МБ иначе тянулась бы в память
// ради 150 сигнатур. Выше потолка — честный отказ с советом читать диапазоном:
// скелет по первым килобайтам выглядел бы полной картой файла.
void TestFileTools::skeletonRefusesHugeFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeSparseFile(dir, QStringLiteral("huge.cpp"), FileTools::kGlobHashLimit + 1024);
    QVERIFY(!path.isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("huge.cpp")));
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("read_file")));
    QVERIFY(result.output.contains(QStringLiteral("КБ")));
}

// Ремонт макросов (Q_OBJECT без «;») сдвигает разбор: границы символа обязаны
// вернуться к исходному тексту, иначе правка попадёт в соседнюю строку.
void TestFileTools::editSymbolAfterQtMacro()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("class A : public QObject\n"
                                                  "{\n"
                                                  "    Q_OBJECT\n"
                                                  "public:\n"
                                                  "    void run();\n"
                                                  "};\n"
                                                  "\n"
                                                  "void A::run()\n"
                                                  "{\n"
                                                  "    x();\n"
                                                  "}\n");
    QVERIFY(!writeFile(dir, QStringLiteral("m.cpp"), original).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("m.cpp"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("A::run"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("y();"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));
    QFile file(dir.filePath(QStringLiteral("m.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("class A : public QObject\n"
                                               "{\n"
                                               "    Q_OBJECT\n"
                                               "public:\n"
                                               "    void run();\n"
                                               "};\n"
                                               "\n"
                                               "void A::run()\n"
                                               "{\n"
                                               "    y();\n"
                                               "}\n"));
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
    QCOMPARE(stamp, QString::fromLatin1(QCryptographicHash::hash(QByteArrayLiteral("int x = 1;\n"),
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
    const FileTools::Result rejected = FileTools::run(context, QStringLiteral("write_file"), stale);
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
    QCOMPARE(file.readAll(), QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\nthree\r\n"));
}

// ── Журнал чтения: run_command в обход base_sha1 ─────────────────────────────
// read_file отдаёт не только отпечаток в шапке, но и запись для журнала
// контроллера: ключ — путь от корня, отпечаток — то, что модель видела.
void TestFileTools::readReportsJournalStamp()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString absolute =
        writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n"));
    QVERIFY(!absolute.isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    // Ключ журнала не зависит от того, как модель назвала путь: абсолютный
    // и относительный дают одну запись.
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(absolute));
    QVERIFY(result.ok);
    QCOMPARE(result.stampPath, QStringLiteral("a.cpp"));
    QCOMPARE(result.stamp, sha1FromOutput(result.output));
}

// Команда (git checkout, скрипт) меняет файл в обход отпечатка модели: раньше
// это ловилось только при переданном base_sha1, а правка без него затирала
// чужое содержимое. Теперь сверяется журнал последнего чтения.
void TestFileTools::editWithoutBaseRejectsCommandChange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    QVERIFY(!read.stamp.isEmpty());
    // Контроллер запомнил чтение — именно это делает startFileTool.
    context.readStamps.insert(read.stampPath, read.stamp);

    // Между чтением и правкой отработала run_command.
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 2;\n")).isEmpty());

    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("int x = 1;"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int x = 3;"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);

    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("изменился после чтения")));
    QVERIFY(result.output.contains(QStringLiteral("run_command")));
    QFile file(dir.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int x = 2;\n"));
}

// Журнал не мешает законной правке: файл после чтения не менялся, base_sha1
// можно не передавать — поведение прежнее.
void TestFileTools::editWithoutBaseAcceptsFreshRead()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    context.readStamps.insert(read.stampPath, read.stamp);

    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("int x = 1;"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int x = 3;"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(result.ok);

    QFile file(dir.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int x = 3;\n"));
}

// Своя правка обновляет журнал: серия правок без base_sha1 не упирается в
// отпечаток, снятый до первой из них.
void TestFileTools::editUpdatesJournal()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    context.readStamps.insert(read.stampPath, read.stamp);

    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("int x = 1;"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int x = 3;"));
    const FileTools::Result first = FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(first.ok);
    QCOMPARE(first.stampPath, QStringLiteral("a.cpp"));
    // Отпечаток — уже записанного файла, а не прочитанного раньше.
    QCOMPARE(first.stamp,
             QString::fromLatin1(QCryptographicHash::hash(QByteArrayLiteral("int x = 3;\n"),
                                                          QCryptographicHash::Sha1)
                                     .toHex()));
    context.readStamps.insert(first.stampPath, first.stamp);

    QJsonObject second = toolArgs(QStringLiteral("a.cpp"));
    second.insert(QStringLiteral("find"), QStringLiteral("int x = 3;"));
    second.insert(QStringLiteral("replace"), QStringLiteral("int x = 4;"));
    QVERIFY(FileTools::run(context, QStringLiteral("edit_file"), second).ok);
}

// overwrite=true освобождает от base_sha1, но не от журнала: файл, изменённый
// командой после чтения, всё равно требует перечитать.
void TestFileTools::writeOverwriteRejectsCommandChange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.txt")));
    context.readStamps.insert(read.stampPath, read.stamp);

    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("two\n")).isEmpty());

    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("three\n"));
    arguments.insert(QStringLiteral("overwrite"), true);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("изменился после чтения")));

    QFile file(dir.filePath(QStringLiteral("a.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("two\n"));
}

namespace {
// Файл по вложенному пути: каталоги создаются сами (writeFile пишет только
// в корень временного каталога).
bool putFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    return file.write(bytes) == bytes.size();
}
} // namespace

// Маска файлов: «**/» — на любую глубину, без неё — только свой каталог.
// Каталоги сборки и зависимостей пропускаются, за корень инструмент не выходит.
void TestFileTools::globFilesByMask()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString src = dir.path() + QStringLiteral("/src");
    const QString deep = src + QStringLiteral("/deep");
    QVERIFY(putFile(src + QStringLiteral("/a.h"), QByteArrayLiteral("// a")));
    QVERIFY(putFile(deep + QStringLiteral("/b.h"), QByteArrayLiteral("// b")));
    QVERIFY(putFile(dir.path() + QStringLiteral("/build/gen.h"), QByteArrayLiteral("// gen")));
    QVERIFY(putFile(dir.path() + QStringLiteral("/root.qml"), QByteArrayLiteral("Item {}")));

    QCOMPARE(FileTools::globFiles(dir.path(), QStringLiteral("**/*.h"), 50),
             (QStringList{src + QStringLiteral("/a.h"), deep + QStringLiteral("/b.h")}));
    QCOMPARE(FileTools::globFiles(dir.path(), QStringLiteral("src/*.h"), 50),
             QStringList{src + QStringLiteral("/a.h")});
    QCOMPARE(FileTools::globFiles(dir.path(), QStringLiteral("*.qml"), 50),
             QStringList{dir.path() + QStringLiteral("/root.qml")});
    // Потолок: маска на весь проект не должна тянуть всё в один ответ.
    QCOMPARE(FileTools::globFiles(dir.path(), QStringLiteral("**/*.h"), 1).size(), 1);
    // Абсолютный путь и «..» — пусто: инструмент работает только в проекте.
    QVERIFY(FileTools::globFiles(dir.path(), QStringLiteral("/etc/*.conf"), 10).isEmpty());
    QVERIFY(FileTools::globFiles(dir.path(), QStringLiteral("../*.h"), 10).isEmpty());
}

// read_files: обзор нескольких файлов одним вызовом, номера строк как у
// read_file, и честное напоминание, что для правки нужно точное чтение.
void TestFileTools::readFilesByMask()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(putFile(dir.path() + QStringLiteral("/src/one.cpp"),
                    QByteArrayLiteral("int one() {}\nint two() {}\n")));
    QVERIFY(putFile(dir.path() + QStringLiteral("/src/deep/two.cpp"),
                    QByteArrayLiteral("// второй\n")));

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const QJsonObject arguments{{QStringLiteral("pattern"), QStringLiteral("src/*.cpp")}};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_files"), arguments);
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("one.cpp")));
    QVERIFY(result.output.contains(QStringLiteral("int one() {}")));
    QVERIFY(result.output.contains(QStringLiteral("(2 строк")));
    QVERIFY(result.output.contains(QStringLiteral("1|int one")));
    // Обзор не заменяет точное чтение — об этом сказано прямо.
    QVERIFY(result.output.contains(QStringLiteral("read_file")));

    // Но sha1 в шапке настоящий: он совпадает с отпечатком read_file и годится
    // для edit_file.base_sha1 — иначе найденное обзором пришлось бы перечитывать
    // только ради отпечатка.
    const FileTools::Result full =
        FileTools::run(context, QStringLiteral("read_file"),
                       QJsonObject{{QStringLiteral("path"), QStringLiteral("src/one.cpp")}});
    QVERIFY(full.ok);
    QVERIFY(!full.stamp.isEmpty());
    QVERIFY(result.output.contains(QStringLiteral("sha1=") + full.stamp));
    const QJsonObject edit{{QStringLiteral("path"), QStringLiteral("src/one.cpp")},
                           {QStringLiteral("find"), QStringLiteral("int one() {}")},
                           {QStringLiteral("replace"), QStringLiteral("int one(int x) {}")},
                           {QStringLiteral("base_sha1"), full.stamp}};
    QVERIFY(FileTools::run(context, QStringLiteral("edit_file"), edit).ok);

    // Длинный файл обрезается по lines с подсказкой, с какой строки продолжать.
    QStringList many;
    for (int i = 0; i < 60; ++i)
        many.append(QStringLiteral("line %1").arg(i));
    QVERIFY(putFile(dir.path() + QStringLiteral("/src/long.cpp"),
                    many.join(QLatin1Char('\n')).toUtf8()));
    const QJsonObject cut{{QStringLiteral("pattern"), QStringLiteral("src/long.cpp")},
                          {QStringLiteral("lines"), 10}};
    const FileTools::Result short_ = FileTools::run(context, QStringLiteral("read_files"), cut);
    QVERIFY(short_.ok);
    QVERIFY(short_.output.contains(QStringLiteral("start_line=11")));

    // Ничего не нашлось — ошибка с маской, а не пустой ответ.
    const QJsonObject empty{{QStringLiteral("pattern"), QStringLiteral("src/*.h")}};
    QVERIFY(!FileTools::run(context, QStringLiteral("read_files"), empty).ok);
}

// Отбор по маске детерминирован: при потолке в ответ идут первые по алфавиту,
// а не те, что QDirIterator выдал первыми. Прежний срез по limit до sort()
// зависел от порядка обхода каталогов — на одном и том же дереве обзор
// показывал разные файлы.
void TestFileTools::globSelectsAlphabetically()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Каталог «zebra» создан первым: обход до него и доходит первым.
    QVERIFY(putFile(dir.path() + QStringLiteral("/zebra/x.cpp"), QByteArrayLiteral("// z")));
    QVERIFY(putFile(dir.path() + QStringLiteral("/aaa/y.cpp"), QByteArrayLiteral("// a")));

    QCOMPARE(FileTools::globFiles(dir.path(), QStringLiteral("**/*.cpp"), 1),
             QStringList{dir.path() + QStringLiteral("/aaa/y.cpp")});
}

// Обзор по маске — тоже чтение: отпечатки его файлов идут в журнал, и правка
// без base_sha1 после обзора сверяется с ними. Заодно потолок говорит, что
// файлов больше, а не молчит: раньше «12 файлов» и «12 из 300» для модели
// выглядели одинаково.
void TestFileTools::readFilesRegistersStamps()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(putFile(dir.path() + QStringLiteral("/src/a.cpp"), QByteArrayLiteral("int a() {}\n")));
    QVERIFY(putFile(dir.path() + QStringLiteral("/src/b.cpp"), QByteArrayLiteral("int b() {}\n")));

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const QJsonObject mask{{QStringLiteral("pattern"), QStringLiteral("src/*.cpp")},
                           {QStringLiteral("limit"), 1}};
    const FileTools::Result review = FileTools::run(context, QStringLiteral("read_files"), mask);
    QVERIFY(review.ok);
    QVERIFY(review.output.contains(QStringLiteral("файлов по маске больше 1")));

    // Отпечаток в журнале — тот же, что в шапке read_file этого файла.
    const FileTools::Result full =
        FileTools::run(context, QStringLiteral("read_file"),
                       QJsonObject{{QStringLiteral("path"), QStringLiteral("src/a.cpp")}});
    QVERIFY(!full.stamp.isEmpty());
    QCOMPARE(review.stamps.value(QStringLiteral("src/a.cpp")), full.stamp);

    // Файл изменён в обход инструментов после обзора: правка без base_sha1
    // упирается в журнал…
    QVERIFY(putFile(dir.path() + QStringLiteral("/src/a.cpp"),
                    QByteArrayLiteral("int a() { return 1; }\n")));
    const QJsonObject edit{{QStringLiteral("path"), QStringLiteral("src/a.cpp")},
                           {QStringLiteral("find"), QStringLiteral("return 1")},
                           {QStringLiteral("replace"), QStringLiteral("return 2")}};
    FileTools::Context reviewed = context;
    reviewed.readStamps = review.stamps;
    const FileTools::Result refused = FileTools::run(reviewed, QStringLiteral("edit_file"), edit);
    QVERIFY(!refused.ok);
    QVERIFY(refused.output.contains(QStringLiteral("изменился после чтения")));
    // …а с пустым журналом (до этой правки) та же правка проходила бы молча.
    QVERIFY(FileTools::run(context, QStringLiteral("edit_file"), edit).ok);
}

// Пометка об обрезке — часть бюджета: раньше она добавлялась поверх лимита,
// и обещанные килобайты вывода превращались в килобайты плюс пометку.
void TestFileTools::clipKeepsBudget()
{
    constexpr int limit = 200;
    const QString clipped = FileTools::clipToBytes(QString(1000, QChar(0x044F)), limit);
    QVERIFY(clipped.endsWith(QStringLiteral("… ответ обрезан")));
    QVERIFY2(FileTools::utf8Bytes(clipped) <= limit,
             qPrintable(QStringLiteral("%1 байт при бюджете %2")
                            .arg(FileTools::utf8Bytes(clipped))
                            .arg(limit)));
    // Текст, который влезает, не трогаем и пометкой не пугаем.
    const QString fits = QStringLiteral("короткий ответ");
    QCOMPARE(FileTools::clipToBytes(fits, limit), fits);
}

// Подсказка «продолжай с start_line» не вытесняется длинной шапкой: путь в
// глубоком дереве сам стоит сотни байт, и фиксированный резерв в 200 байт
// уступал ему место в бюджете — модель получала меньше строк, чем обещано,
// и не знала, откуда продолжать.
void TestFileTools::readKeepsTailHintOnDeepPath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QString deep = dir.path();
    for (int i = 0; i < 14; ++i)
        deep += QStringLiteral("/каталог-с-длинным-именем-%1").arg(i);
    QStringList lines;
    for (int i = 1; i <= 400; ++i)
        lines.append(QStringLiteral("%1:%2")
                         .arg(i, 4, 10, QLatin1Char('0'))
                         .arg(QString(90, QLatin1Char('x'))));
    const QString name = deep + QStringLiteral("/dense.cpp");
    QVERIFY(putFile(name, lines.join('\n').toUtf8()));

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const QJsonObject arguments{{QStringLiteral("path"), QDir(dir.path()).relativeFilePath(name)},
                                {QStringLiteral("start_line"), 1},
                                {QStringLiteral("end_line"), 400}};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(FileTools::utf8Bytes(result.output) <= FileTools::kToolClipLimit);
    QVERIFY(result.output.contains(QStringLiteral("продолжай с start_line=")));
}

// find_references: «путь:строка: строка-контекст», путь от корня проекта,
// повторы на одной строке схлопнуты, лишние места — честной подписью.
namespace {
// Правка в форме LSP: строки и колонки с нуля, character — в единицах UTF-16.
QVariantMap serverEdit(int line, int character, int endLine, int endCharacter,
                       const QString &newText)
{
    return QVariantMap{{QStringLiteral("line"), line},
                       {QStringLiteral("character"), character},
                       {QStringLiteral("endLine"), endLine},
                       {QStringLiteral("endCharacter"), endCharacter},
                       {QStringLiteral("newText"), newText}};
}

QString readFileText(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromUtf8(file.readAll());
}
} // namespace

// Правки сервера приходят без гарантии порядка и с координатами до правки:
// применяем от конца к началу, иначе вторая замена съехала бы на длину первой.
void TestFileTools::serverEditsApplyFromEnd()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int foo = 1;\nfoo++;\n"));
    QVERIFY(!path.isEmpty());

    // Нарочно в обратном порядке: файл должен получить обе замены.
    const QVariantList files{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("a.cpp")},
        {QStringLiteral("edits"), QVariantList{serverEdit(1, 0, 1, 3, QStringLiteral("bar")),
                                               serverEdit(0, 4, 0, 7, QStringLiteral("bar"))}}}};

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::applyServerEdits(context, files);
    QVERIFY2(result.ok, qPrintable(result.output));
    QCOMPARE(readFileText(path), QStringLiteral("int bar = 1;\nbar++;\n"));
    // Запись есть — отпечаток в журнал: следующая правка без base_sha1 не
    // должна упираться в устаревший sha1.
    QVERIFY(result.stamps.contains(QStringLiteral("a.cpp")));
    QVERIFY(result.output.contains(QStringLiteral("a.cpp")));
}

// BOM и CRLF — свойство файла, а не правки: сервер про них не знает и
// присылает чистый текст, а файл после переименования должен остаться прежним.
void TestFileTools::serverEditsKeepBomAndCrlf()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original(QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("int foo = 1;\r\n"));
    const QString path = writeFile(dir, QStringLiteral("crlf.cpp"), original);
    QVERIFY(!path.isEmpty());

    // Вся первая строка («int foo = 1;» — 12 символов) на новую.
    const QVariantList files{
        QVariantMap{{QStringLiteral("path"), QStringLiteral("crlf.cpp")},
                    {QStringLiteral("edits"),
                     QVariantList{serverEdit(0, 0, 0, 12, QStringLiteral("int baz = 1;"))}}}};
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::applyServerEdits(context, files);
    QVERIFY2(result.ok, qPrintable(result.output));

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    file.close();
    QVERIFY(bytes.startsWith("\xEF\xBB\xBF"));
    QVERIFY(bytes.contains("\r\n"));
    QVERIFY(bytes.contains("int baz = 1;"));
}

// Перекрытие и строка за концом файла — отказ целиком: половина правки хуже,
// чем никакой, а текст на диске мог разойтись с тем, что знает сервер.
void TestFileTools::serverEditsRejectOverlapAndOutside()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int foo = 1;\n"));
    QVERIFY(!path.isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};

    const QVariantList overlapped{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("b.cpp")},
        {QStringLiteral("edits"), QVariantList{serverEdit(0, 4, 0, 7, QStringLiteral("bar")),
                                               serverEdit(0, 6, 0, 9, QStringLiteral("baz"))}}}};
    const FileTools::Result first = FileTools::applyServerEdits(context, overlapped);
    QVERIFY(!first.ok);
    QVERIFY(first.output.contains(QStringLiteral("перекрываются")));
    QCOMPARE(readFileText(path), QStringLiteral("int foo = 1;\n"));

    const QVariantList outside{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("b.cpp")},
        {QStringLiteral("edits"), QVariantList{serverEdit(40, 0, 40, 1, QStringLiteral("x"))}}}};
    const FileTools::Result second = FileTools::applyServerEdits(context, outside);
    QVERIFY(!second.ok);
    QVERIFY(second.output.contains(QStringLiteral("вне файла")));
    QCOMPARE(readFileText(path), QStringLiteral("int foo = 1;\n"));
}

// Конец файла «строкой за последней» — законная позиция для серверов (так
// делает qmlls в textDocument/formatting), а вот любая строка дальше — по-прежнему
// ошибка: текст на диске мог разойтись с тем, что знает сервер.
void TestFileTools::serverEditsClampEndOfFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("d.qml"), QByteArrayLiteral("Item {}\n"));
    QVERIFY(!path.isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};

    // В файле одна строка с переводом строки: строки с номером 1 уже нет, а
    // «строка 2» — та самая позиция сразу за последней.
    const QVariantList whole{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("d.qml")},
        {QStringLiteral("edits"),
         QVariantList{serverEdit(0, 0, 2, 0, QStringLiteral("Item {\n    width: 1\n}\n"))}}}};
    const FileTools::Result result = FileTools::applyServerEdits(context, whole);
    QVERIFY2(result.ok, qPrintable(result.output));
    QCOMPARE(readFileText(path), QStringLiteral("Item {\n    width: 1\n}\n"));

    // А это уже не «следующая за последней», а выдуманная строка — отказ.
    const QVariantList outside{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("d.qml")},
        {QStringLiteral("edits"), QVariantList{serverEdit(0, 0, 5, 0, QStringLiteral("x"))}}}};
    const FileTools::Result second = FileTools::applyServerEdits(context, outside);
    QVERIFY(!second.ok);
    QVERIFY(second.output.contains(QStringLiteral("вне файла")));
    QCOMPARE(readFileText(path), QStringLiteral("Item {\n    width: 1\n}\n"));
}

// В режиме «Спрашивать» агент не пишет ничего — те же правила, что у
// edit_file/write_file: к серверу можно обратиться и там, но запись запрещена.
void TestFileTools::serverEditsNeedFullAccess()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("c.cpp"), QByteArrayLiteral("int foo = 1;\n"));
    QVERIFY(!path.isEmpty());

    const QVariantList files{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("c.cpp")},
        {QStringLiteral("edits"), QVariantList{serverEdit(0, 4, 0, 7, QStringLiteral("bar"))}}}};
    const FileTools::Context context{dir.path(), QStringLiteral("ask")};
    const FileTools::Result result = FileTools::applyServerEdits(context, files);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("запрещена")));
    QCOMPARE(readFileText(path), QStringLiteral("int foo = 1;\n"));
}

// Снимок прежнего текста: правка оставляет в истории байты «как было», и откат
// возвращает их побайтово — BOM и CRLF тоже, иначе diff врал бы на весь файл.
void TestFileTools::editSavesSnapshotForUndo()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\ntwo\r\n");
    QVERIFY(!writeFile(dir, QStringLiteral("win.txt"), original).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("win.txt"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("two"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("three"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(!result.snapshotId.isEmpty());
    // Снимок не утаил причину: правка могла пройти, а откат — не состояться.
    QVERIFY(!result.output.contains(QStringLiteral("снимок прежней версии не сделан")));

    QString absolute;
    QString sha1;
    const QString error = FileHistory::restore(dir.path(), QStringLiteral("win.txt"),
                                               result.snapshotId, result.stamp, &absolute, &sha1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(QFileInfo(absolute).canonicalFilePath(), dir.filePath(QStringLiteral("win.txt")));
    QFile file(absolute);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
    // Отпечаток восстановленного файла — тот же, что был до правки: по нему
    // журнал чтения узнаёт этот текст.
    QCOMPARE(sha1.size(), 40);
}

// Хранится одна версия на файл: вторая правка перезаписывает снимок, и старая
// карточка не возвращает чужую версию — она честно говорит «устарел».
void TestFileTools::snapshotSupersededByNextEdit()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("one"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("two"));
    const FileTools::Result first = FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(first.ok);

    arguments.insert(QStringLiteral("find"), QStringLiteral("two"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("three"));
    const FileTools::Result second =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(second.ok);
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("three\n"));

    // Старый снимок израсходован второй правкой.
    const QString stale =
        FileHistory::restore(dir.path(), QStringLiteral("a.txt"), first.snapshotId, first.stamp);
    QVERIFY(stale.contains(QStringLiteral("устарел")));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("three\n"));

    // Свежий возвращает состояние до второй правки, а не пустоту.
    QVERIFY(
        FileHistory::restore(dir.path(), QStringLiteral("a.txt"), second.snapshotId, second.stamp)
            .isEmpty());
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("two\n"));
}

// Файл, изменённый после правки агента, откатом не затирается: в нём может быть
// работа человека, которой в снимке нет.
void TestFileTools::snapshotRefusesChangedFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("one"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("two"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(result.ok);

    // Пользователь дописал своё — откат обязан отказать, а не стереть.
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("two\nmine\n")).isEmpty());
    const QString error =
        FileHistory::restore(dir.path(), QStringLiteral("a.txt"), result.snapshotId, result.stamp);
    QVERIFY(error.contains(QStringLiteral("изменён после правки")));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("two\nmine\n"));
}

// write_file нового файла: откат — это удаление созданного, а не возврат
// пустого файла (до правки его не было).
void TestFileTools::writeSnapshotDeletesCreatedFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("new.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("hello\n"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(!result.snapshotId.isEmpty());
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("new.txt"))));

    QVERIFY(
        FileHistory::restore(dir.path(), QStringLiteral("new.txt"), result.snapshotId, result.stamp)
            .isEmpty());
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("new.txt"))));
}

// Снимок — страховка, а не условие записи: каталог истории недоступен — правка
// всё равно ложится на диск, а в выводе сказано, что откатывать будет нечем.
void TestFileTools::snapshotFailureKeepsEdit()
{
    QTemporaryDir dir;
    QTemporaryDir broken;
    QVERIFY(dir.isValid());
    QVERIFY(broken.isValid());
    // Под CHUI_HISTORY_DIR — обычный файл: каталог снимков на его месте не создать.
    const QString blocker = broken.filePath(QStringLiteral("blocker"));
    QVERIFY(!writeFile(broken, QStringLiteral("blocker"), QByteArrayLiteral("x")).isEmpty());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(blocker));

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("hello\n"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);

    QVERIFY(result.ok);
    QVERIFY(result.snapshotId.isEmpty());
    QVERIFY(result.output.contains(QStringLiteral("снимок прежней версии не сделан")));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("hello\n"));
}

// Удаление и перемещение — только при полном доступе: в режиме «Спрашивать»
// их и в схеме нет, а вызов не должен проходить в обход схемы.
void TestFileTools::deleteRefusesWithoutFullAccess()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("ask")};
    const FileTools::Result removed =
        FileTools::run(context, QStringLiteral("delete_file"), toolArgs(QStringLiteral("a.txt")));
    QVERIFY(!removed.ok);
    QVERIFY(removed.output.contains(QStringLiteral("запрещено")));

    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("destination"), QStringLiteral("b.txt"));
    const FileTools::Result moved = FileTools::run(context, QStringLiteral("move_file"), arguments);
    QVERIFY(!moved.ok);

    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("a.txt"))));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("b.txt"))));
}

// Каталог — не файл: delete_file его не трогает и говорит причину, а не молчит.
void TestFileTools::deleteRefusesDirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("sub")));
    QVERIFY(!writeFile(dir, QStringLiteral("sub/a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("delete_file"), toolArgs(QStringLiteral("sub")));
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("каталог")));
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("sub/a.txt"))));
}

// Удалённый агент файл возвращается откатом побайтово — и BOM, и CRLF:
// у удаления нет другой страховки, кроме снимка.
void TestFileTools::deleteRestoresByUndo()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\ntwo\r\n");
    QVERIFY(!writeFile(dir, QStringLiteral("win.txt"), original).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("delete_file"), toolArgs(QStringLiteral("win.txt")));
    QVERIFY2(result.ok, qPrintable(result.output));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("win.txt"))));
    QVERIFY(!result.snapshotId.isEmpty());
    // Файла нет — состояние диска после вызова именно пустой отпечаток.
    QVERIFY(result.stamp.isEmpty());

    QString absolute;
    QString sha1;
    const QString error = FileHistory::restore(dir.path(), QStringLiteral("win.txt"),
                                               result.snapshotId, result.stamp, &absolute, &sha1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QFile file(dir.filePath(QStringLiteral("win.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
    QCOMPARE(sha1.size(), 40);
}

// Снимок у удаления — условие, а не страховка: без него байты негде взять, и
// удаление отменяется (правка в такой же ситуации проходит — там текст ещё на диске).
void TestFileTools::deleteRefusesWhenSnapshotFails()
{
    QTemporaryDir dir;
    QTemporaryDir broken;
    QVERIFY(dir.isValid());
    QVERIFY(broken.isValid());
    const QString blocker = broken.filePath(QStringLiteral("blocker"));
    QVERIFY(!writeFile(broken, QStringLiteral("blocker"), QByteArrayLiteral("x")).isEmpty());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(blocker));

    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("delete_file"), toolArgs(QStringLiteral("a.txt")));

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);

    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("снимок")));
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("a.txt"))));
}

// Откат перемещения — обратный mv, а не копия: файл возвращается на старое
// место и исчезает с нового.
void TestFileTools::moveReversesByUndo()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\ntwo\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("destination"), QStringLiteral("sub/b.txt"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("move_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));
    QVERIFY(!result.snapshotId.isEmpty());
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("a.txt"))));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("sub/b.txt"))), QStringLiteral("one\ntwo\n"));

    QString absolute;
    QString sha1;
    QStringList alsoChanged;
    const QString error =
        FileHistory::restore(dir.path(), QStringLiteral("a.txt"), result.snapshotId, result.stamp,
                             &absolute, &sha1, &alsoChanged);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("one\ntwo\n"));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("sub/b.txt"))));
    // Новый путь — тоже событие для сервера: файла там больше нет.
    QCOMPARE(alsoChanged.size(), 1);
    QCOMPARE(QFileInfo(alsoChanged.first()).canonicalFilePath(),
             QFileInfo(dir.filePath(QStringLiteral("sub/b.txt"))).canonicalFilePath());

    // Откатывать больше нечего: снимок израсходован (файл вернулся на место).
    const QString again =
        FileHistory::restore(dir.path(), QStringLiteral("a.txt"), result.snapshotId, result.stamp);
    QVERIFY(!again.isEmpty());
}

// Перемещение с заменой не делается: у снимка один файл, и чужой файл по
// новому пути не должен исчезнуть молча.
void TestFileTools::moveRefusesExistingDestination()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("b.txt"), QByteArrayLiteral("two\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("destination"), QStringLiteral("b.txt"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("move_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("уже существует")));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("one\n"));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("b.txt"))), QStringLiteral("two\n"));
}

// Файл, изменённый после чтения, не перемещается: журнал чтения тот же, что
// у правки, а модель видит не то, что лежит на диске.
void TestFileTools::moveRefusesStaleRead()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.txt")));
    QVERIFY(read.ok && !read.stamp.isEmpty());
    context.readStamps.insert(read.stampPath, read.stamp);

    // Команда в обход инструментов поменяла файл — журнал чтения устарел.
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\nmine\n")).isEmpty());
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("destination"), QStringLiteral("b.txt"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("move_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("изменился после чтения")));
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("a.txt"))));
}

// Откат перемещения не затирает работу, сделанную после агента: файл по
// новому пути изменили — значит, обратный mv вернул бы не то, что переносили.
void TestFileTools::moveUndoRefusesEditedDestination()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("destination"), QStringLiteral("b.txt"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("move_file"), arguments);
    QVERIFY(result.ok);

    QVERIFY(!writeFile(dir, QStringLiteral("b.txt"), QByteArrayLiteral("one\nmine\n")).isEmpty());
    const QString error =
        FileHistory::restore(dir.path(), QStringLiteral("a.txt"), result.snapshotId, result.stamp);
    QVERIFY(error.contains(QStringLiteral("изменён после перемещения")));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("a.txt"))));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("b.txt"))), QStringLiteral("one\nmine\n"));
}

void TestFileTools::referencesShowContext()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.cpp"),
                                   QByteArrayLiteral("int foo = 1;\nint bar = foo;\n"));
    QVERIFY(!path.isEmpty());

    QVariantList locations{
        QVariantMap{{QStringLiteral("path"), path},
                    {QStringLiteral("line"), 1},
                    {QStringLiteral("character"), 10}},
        // Второе упоминание на той же строке: вторая такая же строка контекста
        // модели ничего не добавляет.
        QVariantMap{{QStringLiteral("path"), path},
                    {QStringLiteral("line"), 1},
                    {QStringLiteral("character"), 0}},
        QVariantMap{{QStringLiteral("path"), path},
                    {QStringLiteral("line"), 0},
                    {QStringLiteral("character"), 4}},
    };
    const QStringList out = FileTools::formatReferences(dir.path(), locations).split('\n');
    QCOMPARE(out.size(), 2);
    // Путь — от корня и с номером строки с 1 (как у read_file), а не с нуля.
    QCOMPARE(out.at(0), QStringLiteral("a.cpp:2: int bar = foo;"));
    QCOMPARE(out.at(1), QStringLiteral("a.cpp:1: int foo = 1;"));

    // Пустой ответ сервера — текст, а не пустая карточка: иначе модель решит,
    // что вывод потерялся.
    QVERIFY(FileTools::formatReferences(dir.path(), {}).contains(QStringLiteral("ссылок нет")));

    // Больше мест, чем kReferenceLimit: обрезка с честным числом остатка.
    QStringList content;
    for (int i = 0; i < FileTools::kReferenceLimit + 5; ++i)
        content.append(QStringLiteral("line %1;").arg(i + 1));
    const QString manyPath =
        writeFile(dir, QStringLiteral("many.cpp"), content.join('\n').toUtf8());
    QVERIFY(!manyPath.isEmpty());
    QVariantList many;
    for (int i = 0; i < content.size(); ++i) {
        many.append(QVariantMap{{QStringLiteral("path"), manyPath},
                                {QStringLiteral("line"), i},
                                {QStringLiteral("character"), 0}});
    }
    const QStringList clipped = FileTools::formatReferences(dir.path(), many).split('\n');
    QCOMPARE(clipped.size(), FileTools::kReferenceLimit + 1);
    QCOMPARE(clipped.at(0), QStringLiteral("many.cpp:1: line 1;"));
    QVERIFY(clipped.last().contains(QStringLiteral("ещё 5 мест")));
}

// diagnostics: шапка со счётом, ошибки раньше предупреждений, путь от корня,
// отбор по файлу, пустой ответ — «проблем нет», а не пустая карточка.
void TestFileTools::diagnosticsListFormat()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString a = dir.filePath(QStringLiteral("a.cpp"));
    const QString b = dir.filePath(QStringLiteral("b.cpp"));

    auto item = [](const QString &path, int line, int severity, const QString &message) {
        return QVariantMap{{QStringLiteral("path"), path},
                           {QStringLiteral("file"), QFileInfo(path).fileName()},
                           {QStringLiteral("line"), line},
                           {QStringLiteral("severity"), severity},
                           {QStringLiteral("message"), message},
                           {QStringLiteral("source"), QStringLiteral("stub")}};
    };
    const QVariantList items{
        item(b, 4, 2, QStringLiteral("не используется")),
        item(a, 1, 1, QStringLiteral("нет такой функции\nвторая строка")),
    };

    const QStringList out = FileTools::formatDiagnostics(dir.path(), QString(), items).split('\n');
    QCOMPARE(out.size(), 3);
    QCOMPARE(out.at(0), QStringLiteral("ошибок 1, предупреждений 1"));
    // Ошибка раньше предупреждения, несмотря на порядок прихода; путь — от
    // корня, номера строк — с 1, сообщение — одной строкой и с источником.
    QCOMPARE(out.at(1), QStringLiteral("a.cpp:2: ошибка: нет такой функции вторая строка (stub)"));
    QCOMPARE(out.at(2), QStringLiteral("b.cpp:5: предупреждение: не используется (stub)"));

    // Отбор по файлу и пустой ответ: пусто — значит «проверяли и чисто».
    QCOMPARE(FileTools::formatDiagnostics(dir.path(), a, items).split('\n').size(), 2);
    QVERIFY(FileTools::formatDiagnostics(dir.path(), b, {})
                .contains(QStringLiteral("b.cpp: проблем нет")));
    QVERIFY(FileTools::formatDiagnostics(dir.path(), QString(), {})
                .contains(QStringLiteral("проблем нет")));

    // Потолок: лишние строки не уходят, а в шапке честное «показаны первые».
    QVariantList many;
    for (int i = 0; i < FileTools::kDiagnosticLimit + 3; ++i)
        many.append(item(a, i, 1, QStringLiteral("ошибка %1").arg(i)));
    const QStringList clipped =
        FileTools::formatDiagnostics(dir.path(), QString(), many).split('\n');
    QCOMPARE(clipped.size(), FileTools::kDiagnosticLimit + 1);
    QVERIFY(clipped.at(0).contains(QStringLiteral("показаны первые %1 из %2")
                                       .arg(FileTools::kDiagnosticLimit)
                                       .arg(many.size())));
}

// test_command: способ запуска тестов по маркерам в проекте. Не опознан —
// пустая строка (и ошибка инструмента), а не догадка: пусть модель спросит.
void TestFileTools::detectsTestCommand()
{
    QTemporaryDir empty;
    QVERIFY(empty.isValid());
    QVERIFY(FileTools::testCommand(empty.path()).isEmpty());
    const FileTools::Context context{empty.path(), QStringLiteral("full")};
    QVERIFY(!FileTools::run(context, QStringLiteral("test_command"), QJsonObject()).ok);

    // CMake/CTest: каталог сборки с CTestTestfile.cmake.
    QTemporaryDir cmake;
    QVERIFY(putFile(cmake.path() + QStringLiteral("/build/CTestTestfile.cmake"),
                    QByteArrayLiteral("# testfile")));
    QCOMPARE(FileTools::testCommand(cmake.path()),
             QStringLiteral("ctest --test-dir build --output-on-failure"));
    const FileTools::Context cmakeContext{cmake.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(cmakeContext, QStringLiteral("test_command"), QJsonObject());
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("ctest --test-dir build")));

    // Python: каталог tests/ — повод звать pytest.
    QTemporaryDir python;
    QVERIFY(QDir().mkpath(python.path() + QStringLiteral("/tests")));
    QCOMPARE(FileTools::testCommand(python.path()), QStringLiteral("python3 -m pytest -q"));

    // npm: только если в package.json есть скрипт test.
    QTemporaryDir node;
    QVERIFY(putFile(node.path() + QStringLiteral("/package.json"),
                    QByteArrayLiteral("{\"scripts\":{\"test\":\"jest\"}}")));
    QCOMPARE(FileTools::testCommand(node.path()), QStringLiteral("npm test --silent"));
    QTemporaryDir nodeNoScript;
    QVERIFY(putFile(nodeNoScript.path() + QStringLiteral("/package.json"),
                    QByteArrayLiteral("{\"scripts\":{\"build\":\"tsc\"}}")));
    QVERIFY(FileTools::testCommand(nodeNoScript.path()).isEmpty());

    // Rust и Go опознаются по манифесту.
    QTemporaryDir cargo;
    QVERIFY(putFile(cargo.path() + QStringLiteral("/Cargo.toml"), QByteArrayLiteral("[package]")));
    QCOMPARE(FileTools::testCommand(cargo.path()), QStringLiteral("cargo test --quiet"));
    QTemporaryDir go;
    QVERIFY(putFile(go.path() + QStringLiteral("/go.mod"), QByteArrayLiteral("module m")));
    QCOMPARE(FileTools::testCommand(go.path()), QStringLiteral("go test ./..."));

    // Фильтр по имени входит в саму строку, а не заводит второй запуск:
    // синтаксис у каждого запускающего свой, поэтому проверяется каждая ветка.
    // ctest: -R — регулярное выражение, «.*» кроет и «Класс::функция» (Qt Test),
    // и «Класс.функция» (gtest) без догадки о разделителе.
    QCOMPARE(FileTools::testCommand(cmake.path(), QStringLiteral("TestFileTools"),
                                    QStringLiteral("detectsTestCommand")),
             QStringLiteral("ctest --test-dir build --output-on-failure "
                            "-R 'TestFileTools.*detectsTestCommand'"));
    QCOMPARE(FileTools::testCommand(cmake.path(), QString(), QStringLiteral("detectsTestCommand")),
             QStringLiteral("ctest --test-dir build --output-on-failure -R detectsTestCommand"));
    // pytest: файл — node id (точнее -k), имя — -k, оба — выражение «и то, и то».
    QCOMPARE(FileTools::testCommand(python.path(), QStringLiteral("tests/test_math.py"),
                                    QStringLiteral("test_add")),
             QStringLiteral("python3 -m pytest -q tests/test_math.py::test_add"));
    QCOMPARE(FileTools::testCommand(python.path(), QStringLiteral("test_math"),
                                    QStringLiteral("test_add")),
             QStringLiteral("python3 -m pytest -q -k 'test_math and test_add'"));
    // npm: файл — позиционный аргумент после «--», имя — -t (jest и vitest).
    QCOMPARE(FileTools::testCommand(node.path(), QStringLiteral("math"), QStringLiteral("adds")),
             QStringLiteral("npm test --silent -- math -t adds"));
    QCOMPARE(FileTools::testCommand(cargo.path(), QStringLiteral("Suite"), QStringLiteral("adds")),
             QStringLiteral("cargo test --quiet Suite::adds"));
    QCOMPARE(FileTools::testCommand(go.path(), QStringLiteral("TestSuite"), QStringLiteral("Adds")),
             QStringLiteral("go test ./... -run 'TestSuite.*Adds'"));
    // Имя из модели может быть чем угодно, а строка уходит в run_command: перевод
    // строки — разделитель команд наравне с `;`, поэтому такое имя целиком
    // в кавычках, а не второй командой в той же строке.
    QCOMPARE(
        FileTools::testCommand(cmake.path(), QStringLiteral("Suite\nrm -rf /tmp/x"), QString()),
        QStringLiteral("ctest --test-dir build --output-on-failure "
                       "-R 'Suite\nrm -rf /tmp/x'"));
    QCOMPARE(FileTools::testCommand(cargo.path(), QStringLiteral("a;b"), QString()),
             QStringLiteral("cargo test --quiet 'a;b'"));

    // Промах фильтра — предупреждение в выводе, а не отказ: строка та же, что
    // без фильтра, и модель должна узнать, как читать «ничего не запускалось».
    const FileTools::Result filtered =
        FileTools::run(cmakeContext, QStringLiteral("test_command"),
                       QJsonObject{{QStringLiteral("suite"), QStringLiteral("TestFileTools")}});
    QVERIFY(filtered.ok);
    QVERIFY(filtered.output.contains(QStringLiteral("-R TestFileTools")));
    QVERIFY(filtered.output.contains(QStringLiteral("No tests were found")));
    QVERIFY(!filtered.output.contains(QStringLiteral("не принимает")));

    // make test фильтра не принимает: команда не изменилась, и об этом сказано.
    QTemporaryDir make;
    QVERIFY(
        putFile(make.path() + QStringLiteral("/Makefile"), QByteArrayLiteral("test:\n\tctest\n")));
    QCOMPARE(FileTools::testCommand(make.path(), QStringLiteral("Suite"), QString()),
             QStringLiteral("make test"));
    const FileTools::Context makeContext{make.path(), QStringLiteral("full")};
    const FileTools::Result ignored =
        FileTools::run(makeContext, QStringLiteral("test_command"),
                       QJsonObject{{QStringLiteral("function"), QStringLiteral("adds")}});
    QVERIFY(ignored.ok);
    QVERIFY(ignored.output.contains(QStringLiteral("make test")));
    QVERIFY(ignored.output.contains(QStringLiteral("не принимает")));
}

// usage в ответах разных серверов: OpenAI и DeepSeek, прокси с input_tokens,
// Ollama со счётчиками в корне. Разбор должен быть терпимым, а «нет данных»
// оставаться «нет данных», а не нулём стоимости.
class TestUsage : public QObject
{
    Q_OBJECT

private slots:
    void openAiUsage();
    void deepSeekCache();
    void liveDeepSeekShape();
    void detailsFromOpenAi();
    void alternativeNames();
    void totalOnly();
    void emptyStaysEmpty();
    void turnAddsUpBySteps();
    void estimateRoughly();
    void turnFormat();
    void stepFormat();
};

void TestUsage::openAiUsage()
{
    const QJsonObject usage = QJsonDocument::fromJson(R"({
        "prompt_tokens": 1200, "completion_tokens": 300, "total_tokens": 1500
    })")
                                  .object();
    const ChatUsage::Usage parsed = ChatUsage::parse(usage);
    QCOMPARE(parsed.prompt, 1200);
    QCOMPARE(parsed.completion, 300);
    QCOMPARE(parsed.cached, 0);
    QCOMPARE(parsed.reasoning, 0);
    QCOMPARE(parsed.total(), 1500);
}

// DeepSeek кладёт кэш промпта плоскими счётчиками, а не внутри details.
void TestUsage::deepSeekCache()
{
    const QJsonObject usage = QJsonDocument::fromJson(R"({
        "prompt_tokens": 4000,
        "prompt_cache_hit_tokens": 3500,
        "prompt_cache_miss_tokens": 500,
        "completion_tokens": 210
    })")
                                  .object();
    const ChatUsage::Usage parsed = ChatUsage::parse(usage);
    QCOMPARE(parsed.cached, 3500);
    // Кэш — часть prompt, а не добавка к нему: в сумму хода он не идёт.
    QCOMPARE(parsed.total(), 4210);
}

// Точная форма usage с живого ответа DeepSeek (снято с deepseek-flash):
// кэш приходит дважды — вложенно и плоским счётчиком, размышления — в
// details, рядом лежит prompt_cache_miss_tokens. Одно и то же число в двух
// местах не должно складываться, а total() обязан совпасть с total_tokens
// сервера — иначе индикатор хода разъедется с его счётом.
void TestUsage::liveDeepSeekShape()
{
    const QJsonObject usage = QJsonDocument::fromJson(R"({
        "prompt_tokens": 1171, "completion_tokens": 107, "total_tokens": 1278,
        "prompt_tokens_details": { "cached_tokens": 1152 },
        "completion_tokens_details": { "reasoning_tokens": 105 },
        "prompt_cache_hit_tokens": 1152, "prompt_cache_miss_tokens": 19
    })")
                                  .object();
    const ChatUsage::Usage parsed = ChatUsage::parse(usage);
    QCOMPARE(parsed.prompt, 1171);
    QCOMPARE(parsed.completion, 107);
    QCOMPARE(parsed.cached, 1152);
    QCOMPARE(parsed.reasoning, 105);
    QCOMPARE(parsed.reported, 1278);
    QCOMPARE(parsed.total(), 1278);
    // miss сервер присылает отдельно, но он выводится: prompt − кэш.
    QCOMPARE(parsed.prompt - parsed.cached, 19);

    // Промах по кэшу: cached_tokens 0 в details, плоские счётчики тоже нули —
    // ноль остаётся нулём, а не «нет данных».
    const QJsonObject miss = QJsonDocument::fromJson(R"({
        "prompt_tokens": 1118, "completion_tokens": 41, "total_tokens": 1159,
        "prompt_tokens_details": { "cached_tokens": 0 },
        "completion_tokens_details": { "reasoning_tokens": 39 },
        "prompt_cache_hit_tokens": 0, "prompt_cache_miss_tokens": 1118
    })")
                                 .object();
    const ChatUsage::Usage first = ChatUsage::parse(miss);
    QCOMPARE(first.cached, 0);
    QCOMPARE(first.reasoning, 39);
    QCOMPARE(first.total(), 1159);
}

void TestUsage::detailsFromOpenAi()
{
    const QJsonObject usage = QJsonDocument::fromJson(R"({
        "prompt_tokens": 900,
        "completion_tokens": 512,
        "prompt_tokens_details": { "cached_tokens": 640 },
        "completion_tokens_details": { "reasoning_tokens": 384 }
    })")
                                  .object();
    const ChatUsage::Usage parsed = ChatUsage::parse(usage);
    QCOMPARE(parsed.cached, 640);
    QCOMPARE(parsed.reasoning, 384);
    QCOMPARE(parsed.total(), 1412);
}

// Прокси Anthropic-стиля и локальные серверы называют те же числа иначе.
void TestUsage::alternativeNames()
{
    const QJsonObject proxy = QJsonDocument::fromJson(R"({
        "input_tokens": 700, "output_tokens": 50, "cache_read_input_tokens": 300
    })")
                                  .object();
    const ChatUsage::Usage parsed = ChatUsage::parse(proxy);
    QCOMPARE(parsed.prompt, 700);
    QCOMPARE(parsed.completion, 50);
    QCOMPARE(parsed.cached, 300);

    // Ollama/старый llama.cpp: счётчики в корне ответа, а не в usage.
    const QJsonObject ollama = QJsonDocument::fromJson(R"({
        "prompt_eval_count": 812, "eval_count": 64
    })")
                                   .object();
    const ChatUsage::Usage fromRoot = ChatUsage::fromReply(ollama);
    QCOMPARE(fromRoot.prompt, 812);
    QCOMPARE(fromRoot.completion, 64);
    QCOMPARE(fromRoot.total(), 876);
}

// Сервер, приславший только total_tokens, не должен обнулять индикатор.
void TestUsage::totalOnly()
{
    const QJsonObject usage = QJsonDocument::fromJson(R"({ "total_tokens": 777 })").object();
    const ChatUsage::Usage parsed = ChatUsage::parse(usage);
    QVERIFY(!parsed.isEmpty());
    QCOMPARE(parsed.total(), 777);
}

void TestUsage::emptyStaysEmpty()
{
    QVERIFY(ChatUsage::parse(QJsonObject()).isEmpty());
    QVERIFY(ChatUsage::fromReply(QJsonObject()).isEmpty());
    // Ошибка сети: usage нет — индикатор не рисует нули.
    QVERIFY(ChatUsage::formatTurn(ChatUsage::Usage(), 0).isEmpty());
    QVERIFY(ChatUsage::formatStep(1, ChatUsage::Usage()).isEmpty());
    // Кэш не может быть больше prompt: сервер, присылающий его сверх, не
    // раздувает стоимость хода.
    const ChatUsage::Usage clamped = ChatUsage::parse(
        QJsonDocument::fromJson(R"({ "prompt_tokens": 100, "prompt_cache_hit_tokens": 400 })")
            .object());
    QCOMPARE(clamped.cached, 100);
    QCOMPARE(clamped.total(), 100);
}

// Ход — сумма шагов: каждый шаг приезжает отдельным ответом.
// ── Остаток на счёте провайдера (/user/balance) ──────────────────────────────
// Цену за миллион токенов сами не считаем: провайдер знает остаток точнее.
// Ответ DeepSeek — единственный источник цифры; молчание сервера остаётся
// молчанием, а не «0.00».
class TestAiBalance : public QObject
{
    Q_OBJECT

private slots:
    void liveDeepSeekShape();
    void emptyStaysEmpty();
    void numbersAndFlatShape();
    void zeroAvailableFlag();
};

// Живая форма ответа: суммы строками, валюта отдельным полем.
void TestAiBalance::liveDeepSeekShape()
{
    const AiBalance::Info info = AiBalance::parse(QJsonDocument::fromJson(R"({
        "is_available": true,
        "balance_infos": [
            { "currency": "CNY", "total_balance": "110.00",
              "granted_balance": "10.00", "topped_up_balance": "100.00" }
        ]
    })")
                                                      .object());
    QVERIFY(!info.isEmpty());
    QVERIFY(info.available);
    QCOMPARE(info.currency, QStringLiteral("CNY"));
    QCOMPARE(info.total, QStringLiteral("110.00"));
    QCOMPARE(info.granted, QStringLiteral("10.00"));
    QCOMPARE(info.toppedUp, QStringLiteral("100.00"));
    QCOMPARE(AiBalance::format(info),
             QStringLiteral("остаток: 110.00 CNY (пополнено 100.00 · грант 10.00)"));
}

// Сервер не знает такого запроса (Ollama/llama.cpp/OpenAI) или суммы
// не прислал — это «неизвестно», а не ноль денег.
void TestAiBalance::emptyStaysEmpty()
{
    QVERIFY(AiBalance::parse(QJsonObject()).isEmpty());
    QVERIFY(AiBalance::format(AiBalance::Info()).isEmpty());

    const AiBalance::Info empty = AiBalance::parse(
        QJsonDocument::fromJson(
            R"({ "is_available": true, "balance_infos": [ { "currency": "USD" } ] })")
            .object());
    QVERIFY(empty.isEmpty());
    QVERIFY(AiBalance::format(empty).isEmpty());
}

// Часть прокси отдаёт суммы числами и без массива — читаем оба вида. Две
// валюты одного счёта не складываются: берётся первая с суммой.
void TestAiBalance::numbersAndFlatShape()
{
    const AiBalance::Info flat =
        AiBalance::parse(QJsonDocument::fromJson(
                             R"({ "is_available": true, "currency": "USD", "total_balance": 4.5,
             "topped_up_balance": 5 })")
                             .object());
    QCOMPARE(flat.total, QStringLiteral("4.50"));
    QCOMPARE(flat.toppedUp, QStringLiteral("5.00"));
    QCOMPARE(AiBalance::format(flat), QStringLiteral("остаток: 4.50 USD (пополнено 5.00)"));

    const AiBalance::Info both = AiBalance::parse(QJsonDocument::fromJson(R"({
        "is_available": true,
        "balance_infos": [
            { "currency": "USD", "total_balance": "1.00" },
            { "currency": "CNY", "total_balance": "7.00" }
        ]
    })")
                                                      .object());
    QCOMPARE(both.total, QStringLiteral("1.00"));
    QCOMPARE(both.currency, QStringLiteral("USD"));
}

// is_available = false: ключ живой, а платить нечем — сумма остаётся, но
// оговорка в строке обязательна.
void TestAiBalance::zeroAvailableFlag()
{
    const AiBalance::Info info = AiBalance::parse(QJsonDocument::fromJson(R"({
        "is_available": false,
        "balance_infos": [ { "currency": "CNY", "total_balance": "0.00" } ]
    })")
                                                      .object());
    QCOMPARE(info.total, QStringLiteral("0.00"));
    QCOMPARE(AiBalance::format(info),
             QStringLiteral("остаток: 0.00 CNY · сервер считает, что платить нечем"));
}

// ── Индекс файлов проекта (search_text) ─────────────────────────────────────
class TestProjectIndex : public QObject
{
    Q_OBJECT

private slots:
    void indexesTextFilesOnly();
    void reusesSnapshotUntilInvalidated();
    void searchSeesNewFileAfterInvalidate();
    void searchNarrowsBySubdirectory();
    void searchUsesContentIndex();
    void searchIgnoresStaleText();
    void searchFindsShortQuery();
    void searchFindsNewFileFromWatcher();
    void searchSeesInPlaceEditFromWatcher();
    void searchDoesNotTrustUnappliedWatches();
    void watcherCapsAreVisible();
    void segmentCoversFilesOutsideBudget();
    void segmentSurvivesIndexReset();
    void regexSearchUsesIndexToo();
    void regexPrefilterKeepsMatches();
    void regexPrefilterUsesSegment();
    void bigTreeMeasurements();
};

namespace {
// Совпадения одного поиска: пути в том порядке, в каком их отдал индекс.
QStringList hitFiles(const ProjectIndex::Search &found)
{
    QStringList files;
    for (const ProjectIndex::Match &match : found.matches)
        files.append(match.file);
    return files;
}
} // namespace

// Индекс — кэш путей, а не содержимого: бинарники, незнакомые расширения и
// шумные каталоги в него не попадают, иначе поиск читал бы мегабайты данных.
void TestProjectIndex::indexesTextFilesOnly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int a;\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("README"), QByteArrayLiteral("text\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("data.bin"), QByteArray(16, '\0')).isEmpty());
    QVERIFY(
        !writeFile(dir, QStringLiteral("notes.unknownext"), QByteArrayLiteral("x\n")).isEmpty());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("build")));
    QVERIFY(
        !writeFile(dir, QStringLiteral("build/gen.cpp"), QByteArrayLiteral("int b;\n")).isEmpty());

    ProjectIndex::invalidate();
    bool truncated = true;
    const QStringList files = ProjectIndex::files(dir.path(), &truncated);
    QVERIFY(!truncated);
    QVERIFY(files.contains(QStringLiteral("a.cpp")));
    QVERIFY(files.contains(QStringLiteral("README")));
    QVERIFY(!files.contains(QStringLiteral("data.bin")));
    QVERIFY(!files.contains(QStringLiteral("notes.unknownext")));
    QVERIFY(!files.contains(QStringLiteral("build/gen.cpp")));
}

// Повторный вызов берёт готовый список, invalidate — обходит дерево заново:
// иначе search_text не увидел бы файл, созданный командой или другим окном.
void TestProjectIndex::reusesSnapshotUntilInvalidated()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int a;\n")).isEmpty());

    ProjectIndex::invalidate(dir.path());
    const int before = ProjectIndex::scanCount();
    ProjectIndex::files(dir.path());
    ProjectIndex::files(dir.path());
    QCOMPARE(ProjectIndex::scanCount(), before + 1);

    QVERIFY(!writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int b;\n")).isEmpty());
    QVERIFY(!ProjectIndex::files(dir.path()).contains(QStringLiteral("b.cpp")));
    ProjectIndex::invalidate(dir.path());
    QVERIFY(ProjectIndex::files(dir.path()).contains(QStringLiteral("b.cpp")));
    QCOMPARE(ProjectIndex::scanCount(), before + 2);
}

// search_text идёт по индексу: без сброса новый файл не нашёлся бы.
void TestProjectIndex::searchSeesNewFileAfterInvalidate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int needle = 1;\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const QJsonObject arguments{{QStringLiteral("query"), QStringLiteral("needle")}};
    const FileTools::Result first =
        FileTools::run(context, QStringLiteral("search_text"), arguments);
    QVERIFY(first.ok);
    QVERIFY(first.output.contains(QStringLiteral("a.cpp:1:")));

    QVERIFY(
        !writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int needle = 2;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());
    const FileTools::Result second =
        FileTools::run(context, QStringLiteral("search_text"), arguments);
    QVERIFY(second.ok);
    QVERIFY(second.output.contains(QStringLiteral("b.cpp:1:")));
}

// Регулярка: целиком шаблон триграммами не отбирается, поэтому проверяются все
// файлы списка — но текст берётся из индекса, а не с диска, пока он свежий.
void TestProjectIndex::regexSearchUsesIndexToo()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"),
                       QByteArrayLiteral("int value42 = 1;\n// nothing\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("b.h"), QByteArrayLiteral("#pragma once\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());

    const QRegularExpression pattern(QStringLiteral("value\\d+"),
                                     QRegularExpression::CaseInsensitiveOption);
    const ProjectIndex::Search found = ProjectIndex::searchRegex(dir.path(), pattern);
    QCOMPARE(found.matches.size(), 1);
    QCOMPARE(found.matches.first().file, QStringLiteral("a.cpp"));
    QCOMPARE(found.matches.first().line, 1);
    QVERIFY(found.matches.first().text.contains(QStringLiteral("value42")));
    // Проверено по индексу, а не чтением с диска: индекс здесь уже собран.
    QVERIFY(found.indexed > 0);
    QCOMPARE(found.fromDisk, 0);

    // Шаблон, которого нет ни в одном файле, — пустой результат, а не всё подряд.
    QVERIFY(ProjectIndex::searchRegex(dir.path(), QRegularExpression(QStringLiteral("zzz\\d{3}")))
                .matches.isEmpty());
    // Битый шаблон — тоже пусто: панель скажет причину сама.
    QVERIFY(
        ProjectIndex::searchRegex(dir.path(), QRegularExpression("(unclosed")).matches.isEmpty());
}

// Обязательные литералы шаблона — только фильтр: файл без них не читается и не
// скармливается движку, но ни одно совпадение из-за них пропасть не может.
// Проверка идёт по шаблонам, где обязательность куска как раз под вопросом:
// альтернация, `?`/`*`/`{0,3}`, негативный lookaround, инлайн-флаги.
void TestProjectIndex::regexPrefilterKeepsMatches()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("literal.cpp"), QByteArrayLiteral("int findNeedle(1);\n"))
             .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("plain.cpp"), QByteArrayLiteral("nothing here\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("bar.cpp"), QByteArrayLiteral("here bar\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("y.cpp"), QByteArrayLiteral("yz\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("away.cpp"), QByteArrayLiteral("away\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("beta.cpp"), QByteArrayLiteral("beta\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("quant.cpp"),
                       QByteArrayLiteral("int buffer_400_0_7 = 921;\n"))
                 .isEmpty());
    ProjectIndex::invalidate(dir.path());

    // Литералы шаблона отсеивают посторонние файлы: по ним регулярка не
    // запускалась, а совпадение все равно нашлось.
    ProjectIndex::Search found = ProjectIndex::searchRegex(
        dir.path(), QRegularExpression(QStringLiteral("find\\s*Needle\\(")));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("literal.cpp")});
    QVERIFY(found.filtered > 0);

    // Регистр: шаблон ищет в другом регистре — фильтр обязан это учитывать.
    found = ProjectIndex::searchRegex(
        dir.path(), QRegularExpression(QStringLiteral("FINDNEEDLE"),
                                       QRegularExpression::CaseInsensitiveOption));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("literal.cpp")});

    // `?`, `*`, `{0,3}`: кусок перед квантором не обязателен — файл без него
    // обязан найтись.
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(dir.path(),
                                                QRegularExpression(QStringLiteral("(foo)?bar")))),
             QStringList{QStringLiteral("bar.cpp")});
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(dir.path(),
                                                QRegularExpression(QStringLiteral("(foo)*bar")))),
             QStringList{QStringLiteral("bar.cpp")});
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(dir.path(),
                                                QRegularExpression(QStringLiteral("x{0,3}yz")))),
             QStringList{QStringLiteral("y.cpp")});
    // `+` — квантор, а не символ шаблона: иначе в обязательные куски попало бы
    // «+_7» и файл с совпадением был бы отсеян ещё до регулярки.
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(
                 dir.path(), QRegularExpression(QStringLiteral("int\\sbuffer_4\\d\\d_\\d+_7")))),
             QStringList{QStringLiteral("quant.cpp")});
    // Негативный lookaround: то, что в нём, встречаться как раз НЕ должно.
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(
                 dir.path(), QRegularExpression(QStringLiteral("(?!skip)away")))),
             QStringList{QStringLiteral("away.cpp")});
    // Верхняя альтернация и инлайн-флаги: обязательного куска нет вовсе.
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(dir.path(),
                                                QRegularExpression(QStringLiteral("alpha|beta")))),
             QStringList{QStringLiteral("beta.cpp")});
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(dir.path(),
                                                QRegularExpression(QStringLiteral("(?i)BETA")))),
             QStringList{QStringLiteral("beta.cpp")});

    ProjectIndex::invalidate();
}

// Файлы вне бюджета текста отбираются по сегменту постингов и по литералам
// шаблона: без обязательного куска файл не читается с диска вовсе.
void TestProjectIndex::regexPrefilterUsesSegment()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    qputenv("CHUI_INDEX_CACHE", QFile::encodeName(cache.path()));
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int alpha = 1;\n")).isEmpty());
    QVERIFY(
        !writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int beta = 2;\n")).isEmpty());

    // Бюджет меньше любого файла: оба живут постингами на диске.
    ProjectIndex::setTextBudget(1);
    ProjectIndex::invalidate(dir.path());

    // Литерала «zzz» нет ни в одном файле сегмента — читать нечего.
    const ProjectIndex::Search empty =
        ProjectIndex::searchRegex(dir.path(), QRegularExpression(QStringLiteral("zzz\\d+")));
    QVERIFY(empty.matches.isEmpty());
    QCOMPARE(empty.fromDisk, 0);
    QCOMPARE(empty.filtered, 2);
    QVERIFY(ProjectIndex::stats(dir.path()).segment);

    // А литерал «alp» есть только в одном — второй файл не читается.
    const ProjectIndex::Search found =
        ProjectIndex::searchRegex(dir.path(), QRegularExpression(QStringLiteral("alp(ha)\\b")));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("a.cpp")});
    QCOMPARE(found.fromDisk, 1);

    ProjectIndex::setTextBudget(0);
    ProjectIndex::invalidate();
    qunsetenv("CHUI_INDEX_CACHE");
}

// path у search_text — не второй обход, а фильтр по префиксу индекса.
void TestProjectIndex::searchNarrowsBySubdirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("src")));
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("tests")));
    QVERIFY(
        !writeFile(dir, QStringLiteral("src/a.cpp"), QByteArrayLiteral("int needle;\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("tests/b.cpp"), QByteArrayLiteral("int needle;\n"))
                 .isEmpty());
    ProjectIndex::invalidate(dir.path());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("src"));
    arguments.insert(QStringLiteral("query"), QStringLiteral("needle"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("search_text"), arguments);
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("src/a.cpp:1:")));
    QVERIFY(!result.output.contains(QStringLiteral("tests/b.cpp")));
}

// Полнотекстовый индекс: текст файлов лежит в памяти вместе с триграммами,
// поэтому второй поиск не читает диск, а файлы без нужных триграмм даже не
// проверяются.
void TestProjectIndex::searchUsesContentIndex()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"),
                       QByteArrayLiteral("int needle = 1;\nint other = 2;\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int haystack = 3;\n"))
                 .isEmpty());
    ProjectIndex::invalidate(dir.path());

    const ProjectIndex::Search first = ProjectIndex::search(dir.path(), QStringLiteral("needle"));
    QCOMPARE(hitFiles(first), QStringList{QStringLiteral("a.cpp")});
    QCOMPARE(first.matches.at(0).line, 1);
    QVERIFY(first.matches.at(0).text.contains(QStringLiteral("int needle = 1;")));
    QCOMPARE(first.fromDisk, 0);

    // Первый поиск собрал индекс содержимого: оба файла в бюджете.
    const ProjectIndex::Stats stats = ProjectIndex::stats(dir.path());
    QCOMPARE(stats.files, 2);
    QCOMPARE(stats.indexed, 2);
    QVERIFY(stats.covered);
    QVERIFY(stats.postings > 0);

    const ProjectIndex::Search second =
        ProjectIndex::search(dir.path(), QStringLiteral("haystack"));
    QCOMPARE(hitFiles(second), QStringList{QStringLiteral("b.cpp")});
    QCOMPARE(second.fromDisk, 0);
    QCOMPARE(second.indexed, 1); // a.cpp отсеян триграммами, а не чтением с диска
}

// Файл, изменённый в обход инструментов, не должен давать совпадений в старом
// тексте: индекс сверяет текст с диском по mtime/size и просит пересборку.
void TestProjectIndex::searchIgnoresStaleText()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int needle = 1;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());
    QCOMPARE(ProjectIndex::search(dir.path(), QStringLiteral("needle")).matches.size(), 1);

    // Размер другой: сверка не должна зависеть от разрешения mtime.
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int haystack = 12345;\n"))
                 .isEmpty());
    QCOMPARE(ProjectIndex::search(dir.path(), QStringLiteral("needle")).matches.size(), 0);
    const ProjectIndex::Search fresh = ProjectIndex::search(dir.path(), QStringLiteral("haystack"));
    QCOMPARE(hitFiles(fresh), QStringList{QStringLiteral("a.cpp")});
}

// Запрос короче трёх символов триграммами не отбирается — он проверяется по
// всему тексту из памяти, а не с диска.
void TestProjectIndex::searchFindsShortQuery()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int ab = 1;\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int cd = 2;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());

    const ProjectIndex::Search found = ProjectIndex::search(dir.path(), QStringLiteral("ab"));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("a.cpp")});
    QCOMPARE(found.fromDisk, 0);
    QCOMPARE(found.indexed, 2);
}

// Наблюдение за деревом вместо TTL: новый файл виден без invalidate — событие
// файловой системы помечает индекс, а поиск сам пересобирает список путей.
void TestProjectIndex::searchFindsNewFileFromWatcher()
{
    QVERIFY(ProjectIndex::attachWatcher());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int needle = 1;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());
    QCOMPARE(hitFiles(ProjectIndex::search(dir.path(), QStringLiteral("needle"))),
             QStringList{QStringLiteral("a.cpp")});

    QVERIFY(
        !writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int needle = 2;\n")).isEmpty());
    ProjectIndex::Search found;
    for (int i = 0; i < 100 && found.matches.size() < 2; ++i) {
        QTest::qWait(20);
        found = ProjectIndex::search(dir.path(), QStringLiteral("needle"));
    }
    QCOMPARE(found.matches.size(), 2);
    QVERIFY(hitFiles(found).contains(QStringLiteral("a.cpp")));
    QVERIFY(hitFiles(found).contains(QStringLiteral("b.cpp")));

    ProjectIndex::detachWatcher();
    ProjectIndex::invalidate();
    QVERIFY(!ProjectIndex::watching());
}

// Правка на месте: событие файла (а не каталога) тоже помечает индекс, поэтому
// новое слово в изменённом файле находится без invalidate. Без события старые
// триграммы просто не пустили бы файл в кандидаты.
void TestProjectIndex::searchSeesInPlaceEditFromWatcher()
{
    QVERIFY(ProjectIndex::attachWatcher());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int needle = 1;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());
    QCOMPARE(hitFiles(ProjectIndex::search(dir.path(), QStringLiteral("needle"))),
             QStringList{QStringLiteral("a.cpp")});

    // Синтетический стенд: слово, которого в старом тексте нет ни в одной
    // триграмме — только пересборка индекса позволит его найти.
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int foxbat = 7;\n")).isEmpty());
    ProjectIndex::Search found;
    for (int i = 0; i < 100 && found.matches.isEmpty(); ++i) {
        QTest::qWait(20);
        found = ProjectIndex::search(dir.path(), QStringLiteral("foxbat"));
    }
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("a.cpp")});

    ProjectIndex::detachWatcher();
    ProjectIndex::invalidate();
}

// Фоновый путь (search_text в пуле потоков) ставит наблюдения отложенно:
// между обходом дерева и addPaths есть окно, в котором правка не даёт события.
// Пока пакет не применён, индекс не имеет права считать себя свежим из-за
// наблюдения — работает только запасной TTL. Иначе событие в этом окне терялось
// бы молча: триграммы старого текста не пустили бы файл в кандидаты, и с диска
// он бы уже не читался.
void TestProjectIndex::searchDoesNotTrustUnappliedWatches()
{
    QVERIFY(ProjectIndex::attachWatcher());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int needle = 1;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());
    // Короткий TTL: три секунды в тесте ждать незачем, но все ветки та же.
    ProjectIndex::setTtlMs(50);

    // Обход из чужого потока: addPaths уходит в очередь UI-потока, а он занят
    // ожиданием — события дерева ещё не работают.
    QThread *worker =
        QThread::create([&dir] { ProjectIndex::search(dir.path(), QStringLiteral("needle")); });
    worker->start();
    QVERIFY(worker->wait(10000));
    delete worker;

    // TTL уже истёк, но очередь событий не разбираем: обновление наблюдений
    // должно остаться невидимым для индекса (msleep, а не qWait).
    QThread::msleep(80);
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int foxbat = 7;\n")).isEmpty());
    // Наблюдение пока не покрывает дерево — поиск обязан перечитать список.
    QCOMPARE(hitFiles(ProjectIndex::search(dir.path(), QStringLiteral("foxbat"))),
             QStringList{QStringLiteral("a.cpp")});

    ProjectIndex::setTtlMs(0);
    ProjectIndex::detachWatcher();
    ProjectIndex::invalidate();
}

// Потолки inotify: когда файлов в индексе больше, чем можно наблюдать, индекс
// говорит watchCapped, и за такой корень отвечает ещё и TTL — иначе правка
// в непокрытой части дерева давала бы устаревшие совпадения.
void TestProjectIndex::watcherCapsAreVisible()
{
    QVERIFY(ProjectIndex::attachWatcher());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const int count = ProjectIndex::kMaxWatchedFiles + 1;
    for (int i = 0; i < count; ++i) {
        const QString name = QStringLiteral("f%1.cpp").arg(i, 5, 10, QLatin1Char('0'));
        QVERIFY(!writeFile(dir, name, QByteArrayLiteral("int marker;\n")).isEmpty());
    }
    ProjectIndex::invalidate(dir.path());
    QVERIFY(!ProjectIndex::search(dir.path(), QStringLiteral("marker")).matches.isEmpty());

    const ProjectIndex::Stats stats = ProjectIndex::stats(dir.path());
    QVERIFY(stats.watching);
    QVERIFY(stats.watchCapped);

    ProjectIndex::detachWatcher();
    ProjectIndex::invalidate();
}

// Бюджет текста не покрыл список — файлы уходят в сегмент постингов на диске,
// и запрос, которого в них нет, не читает их вовсе. Раньше каждый поиск читал
// с диска всё, что не влезло в память.
void TestProjectIndex::segmentCoversFilesOutsideBudget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    qputenv("CHUI_INDEX_CACHE", QFile::encodeName(cache.path()));
    QVERIFY(!writeFile(dir, QStringLiteral("a_memory.cpp"), QByteArrayLiteral("int alpha = 1;\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("b_disk.cpp"), QByteArrayLiteral("int beta = 2;\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("c_disk.cpp"), QByteArrayLiteral("int gamma = 3;\n"))
                 .isEmpty());

    // Бюджет меньше любого файла: ни один не попадает в память, все три живут
    // постингами на диске — так тест не зависит от порядка обхода дерева.
    ProjectIndex::setTextBudget(1);
    ProjectIndex::invalidate(dir.path());
    const int builds = ProjectIndex::segmentBuildCount();
    ProjectIndex::Search found = ProjectIndex::search(dir.path(), QStringLiteral("alpha"));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("a_memory.cpp")});
    QCOMPARE(found.fromDisk, 1); // текст прочитан по постингам, а не перебором
    const ProjectIndex::Stats stats = ProjectIndex::stats(dir.path());
    QVERIFY(!stats.covered);
    QCOMPARE(stats.indexed, 0);
    QVERIFY(stats.segment);
    QCOMPARE(stats.segmentFiles, 3);
    QCOMPARE(ProjectIndex::segmentBuildCount(), builds + 1);

    // Совпадение в любом файле списка находится.
    found = ProjectIndex::search(dir.path(), QStringLiteral("gamma"));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("c_disk.cpp")});
    QCOMPARE(found.fromDisk, 1);

    // А запрос, которого нет ни в одном файле сегмента, не читает с диска
    // ничего: постинги говорят, что триграммы нет.
    found = ProjectIndex::search(dir.path(), QStringLiteral("zzzqqq"));
    QVERIFY(found.matches.isEmpty());
    QCOMPARE(found.fromDisk, 0);

    ProjectIndex::setTextBudget(0);
    ProjectIndex::invalidate();
    qunsetenv("CHUI_INDEX_CACHE");
}

// Сегмент переживает сброс индекса и перезапуск: подпись списка файлов (путь,
// размер, mtime) та же — постинги с диска годятся, файлы повторно не читаются.
void TestProjectIndex::segmentSurvivesIndexReset()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    qputenv("CHUI_INDEX_CACHE", QFile::encodeName(cache.path()));
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int alpha = 1;\n")).isEmpty());
    QVERIFY(
        !writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int beta = 2;\n")).isEmpty());
    QVERIFY(
        !writeFile(dir, QStringLiteral("c.cpp"), QByteArrayLiteral("int gamma = 3;\n")).isEmpty());

    ProjectIndex::setTextBudget(1);
    ProjectIndex::invalidate(dir.path());
    const int builds = ProjectIndex::segmentBuildCount();
    QCOMPARE(hitFiles(ProjectIndex::search(dir.path(), QStringLiteral("alpha"))),
             QStringList{QStringLiteral("a.cpp")});
    QCOMPARE(ProjectIndex::segmentBuildCount(), builds + 1);

    // Сброс кэша — как новый запуск: сегмент поднимается с диска, а не
    // пересобирается чтением всех файлов.
    ProjectIndex::invalidate(dir.path());
    QCOMPARE(hitFiles(ProjectIndex::search(dir.path(), QStringLiteral("gamma"))),
             QStringList{QStringLiteral("c.cpp")});
    QCOMPARE(ProjectIndex::segmentBuildCount(), builds + 1);

    // Файл изменился — подпись списка другая, старый сегмент не годится.
    QVERIFY(
        !writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int beta = 22;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());
    QCOMPARE(hitFiles(ProjectIndex::search(dir.path(), QStringLiteral("gamma"))),
             QStringList{QStringLiteral("c.cpp")});
    QCOMPARE(ProjectIndex::segmentBuildCount(), builds + 2);

    ProjectIndex::setTextBudget(0);
    ProjectIndex::invalidate();
    qunsetenv("CHUI_INDEX_CACHE");
}

// Замер на большом дереве — то, что P4 в TASKS.md ждёт от настоящего
// репозитория: корня в 100 тыс. файлов в системе нет (крупнейшее —
// /usr/include на 8,3 тыс. по `find -type f`), поэтому дерево готовит
// tests/tools/make-big-tree.py, а путь приходит в CHUI_INDEX_BIG. Без
// переменной проверок нет: обычному прогону сто тысяч файлов не нужны.
//
//   python3 tests/tools/make-big-tree.py /tmp/chui-big-tree
//   CHUI_INDEX_BIG=/tmp/chui-big-tree ./build/tests/chui_tests bigTreeMeasurements
//
// (аргумент — имя слота без класса: main зовёт qExec на каждый класс, и
// «класс::слот» остальные классы сочли бы несуществующей функцией).
//
// Здесь три вопроса P4 и меряются: во что упирается сегмент постингов,
// сколько каталогов отваливается от потолка наблюдений (и что тогда стоит
// TTL 3 с) и что делает фильтр по литералам на дереве, где один файл больше
// потолка индексации. Цифры печатаются, а проверки держат только то, что не
// зависит от скорости диска: найденное находится, сегмент собирается один раз.
void TestProjectIndex::bigTreeMeasurements()
{
    const QString root = qEnvironmentVariable("CHUI_INDEX_BIG");
    if (root.isEmpty())
        QSKIP("замер на большом дереве выключен: нужен CHUI_INDEX_BIG=<корень>");
    QVERIFY2(QFileInfo(root).isDir(), qPrintable(root));

    // Кэш сегмента — свой: мерить надо этот корень, а не чужой файл с диска.
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    qputenv("CHUI_INDEX_CACHE", QFile::encodeName(cache.path()));
    QVERIFY(ProjectIndex::attachWatcher());

    // ── холодный обход: список путей, подпись (stat на каждый файл), память,
    //    сегмент постингов — всё это один scanLocked ──
    QElapsedTimer clock;
    clock.start();
    ProjectIndex::invalidate(root);
    bool truncated = true;
    const QStringList files = ProjectIndex::files(root, &truncated);
    const qint64 coldMs = clock.elapsed();
    QVERIFY(!truncated);
    QVERIFY(files.size() >= 100000);

    const ProjectIndex::Stats stats = ProjectIndex::stats(root);
    qint64 segmentBytes = 0;
    for (QDirIterator walk(cache.path(), QDir::Files, QDirIterator::Subdirectories);
         walk.hasNext();) {
        walk.next();
        segmentBytes += walk.fileInfo().size();
    }
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] список: файлов %1, холодный обход %2 мс")
                             .arg(files.size())
                             .arg(coldMs);
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] память: индексировано %1, текст %2 КБ, "
                                        "триграмм %3, покрыт целиком %4")
                             .arg(stats.indexed)
                             .arg(stats.bytes / 1024)
                             .arg(stats.postings)
                             .arg(stats.covered);
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] сегмент: есть %1, файлов в нём %2 из %3, "
                                        "на диске %4 КБ")
                             .arg(stats.segment)
                             .arg(stats.segmentFiles)
                             .arg(files.size())
                             .arg(segmentBytes / 1024);
    QVERIFY(stats.segment);

    // Сегмент покрыл не весь список — значит упёрлись в потолок пар
    // (kMaxSegmentPairs), и файлы за покрытием читаются с диска на каждом
    // поиске. На однородном дереве потолок не достигается, на дереве с
    // разными словами в файлах — достигается, и проверки ниже это учитывают.
    const bool segmentCapped = stats.segmentFiles < files.size();
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] потолок пар достигнут: %1")
                             .arg(segmentCapped ? QStringLiteral("да") : QStringLiteral("нет"));

    // ── наблюдение: сколько каталогов попало под потолки ──
    int dirs = 0;
    for (QDirIterator walk(root, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
         walk.hasNext();) {
        walk.next();
        ++dirs;
    }
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] наблюдение: каталогов в дереве %1 (потолок "
                                        "%2), файлов в памяти %3 (потолок %4), "
                                        "watchCapped %5, каталогов отвалилось %6")
                             .arg(dirs)
                             .arg(ProjectIndex::kMaxWatchedDirs)
                             .arg(stats.indexed)
                             .arg(ProjectIndex::kMaxWatchedFiles)
                             .arg(stats.watchCapped)
                             .arg(qMax(0, dirs - ProjectIndex::kMaxWatchedDirs));
    QVERIFY(stats.watching);

    // ── подстрочный поиск: в пределах TTL снимок свежий, файлы не читаются ──
    clock.restart();
    const ProjectIndex::Search warm =
        ProjectIndex::search(root, QStringLiteral("marker17"), QString(), 1);
    const qint64 warmMs = clock.elapsed();
    QVERIFY(!warm.matches.isEmpty());

    // Крупный файл на мегабайт: в память он не попадает никогда (потолок
    // индексации 512 КБ), живёт только постингами сегмента. Покрыт список
    // целиком — он отбирается постингами и читается один раз; за потолком пар
    // его читают вместе со всем остатком списка (это и видно по счётчику).
    clock.restart();
    const ProjectIndex::Search far =
        ProjectIndex::search(root, QStringLiteral("только_в_конце_большого"), QString(), 1);
    const qint64 farMs = clock.elapsed();
    QVERIFY(!far.matches.isEmpty());
    QCOMPARE(far.indexed, 0);
    if (!segmentCapped)
        QCOMPARE(far.fromDisk, 1);
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] поиск: в памяти %1 мс (из индекса %2, с диска "
                                        "%3), крупный файл (только сегмент) %4 мс (из индекса "
                                        "%5, с диска %6)")
                             .arg(warmMs)
                             .arg(warm.indexed)
                             .arg(warm.fromDisk)
                             .arg(farMs)
                             .arg(far.indexed)
                             .arg(far.fromDisk);

    // ── TTL вместо событий: снимок не покрыт целиком, поэтому через 3 с
    //    первый же поиск обходит дерево заново ──
    QTest::qWait(ProjectIndex::ttlMs() + 100);
    clock.restart();
    const ProjectIndex::Search afterTtl =
        ProjectIndex::search(root, QStringLiteral("marker17"), QString(), 1);
    const qint64 rescanMs = clock.elapsed();
    QVERIFY(!afterTtl.matches.isEmpty());
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] после TTL %1 мс: пересборка %2 мс (снимок "
                                        "считался устаревшим, события дерево не покрыли)")
                             .arg(ProjectIndex::ttlMs())
                             .arg(rescanMs);

    // ── правка и пересборка: как после git checkout — подпись списка другая,
    //    старый сегмент не годится и собирается заново ──
    QFile edited(QDir(root).absoluteFilePath(QStringLiteral("m00/pkg0000/unit000001.cpp")));
    QVERIFY(edited.open(QIODevice::Append));
    QVERIFY(edited.write("int правка_после_checkout = 1;\n") > 0);
    edited.close();
    const int buildsBefore = ProjectIndex::segmentBuildCount();
    ProjectIndex::invalidate(root);
    clock.restart();
    const ProjectIndex::Search rebuilt =
        ProjectIndex::search(root, QStringLiteral("правка_после_checkout"), QString(), 1);
    const qint64 rebuildMs = clock.elapsed();
    QVERIFY(!rebuilt.matches.isEmpty());
    QCOMPARE(ProjectIndex::segmentBuildCount(), buildsBefore + 1);
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] пересборка после правки: %1 мс (сегмент "
                                        "собран заново: подпись списка изменилась)")
                             .arg(rebuildMs);

    // ── регулярка: с обязательным литералом и без ──
    clock.restart();
    const ProjectIndex::Search withLiteral = ProjectIndex::searchRegex(
        root, QRegularExpression(QStringLiteral("marker(\\d+)\\s*=\\s*17")), QString(), 1);
    const qint64 literalMs = clock.elapsed();
    QVERIFY(!withLiteral.matches.isEmpty());

    // Шаблон без единого литерала: фильтру зацепиться не за что, и с диска
    // читается всё, что не влезло в память.
    clock.restart();
    const ProjectIndex::Search bare = ProjectIndex::searchRegex(
        root, QRegularExpression(QStringLiteral("\\d{2}\\s*=\\s*\\d{2};")), QString(), 1);
    const qint64 bareMs = clock.elapsed();
    QVERIFY(!bare.matches.isEmpty());

    // Крупный файл: он больше потолка индексации (512 КБ), но меньше потолка
    // сегмента — значит отбирается постингами, а читается один раз (мегабайт,
    // и только потом регулярка по нему).
    clock.restart();
    const ProjectIndex::Search bigFile = ProjectIndex::searchRegex(
        root, QRegularExpression(QStringLiteral("big_line_\\d+\\s*=\\s*\\d+;")), QString(), 1);
    const qint64 bigMs = clock.elapsed();
    QVERIFY(!bigFile.matches.isEmpty());
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] регулярка: с литералом %1 мс (фильтр отсёк "
                                        "%2, с диска %3), без литерала %4 мс (отсёк %5, "
                                        "с диска %6), крупный файл по литералу %7 мс (с "
                                        "диска %8)")
                             .arg(literalMs)
                             .arg(withLiteral.filtered)
                             .arg(withLiteral.fromDisk)
                             .arg(bareMs)
                             .arg(bare.filtered)
                             .arg(bare.fromDisk)
                             .arg(bigMs)
                             .arg(bigFile.fromDisk);

    ProjectIndex::detachWatcher();
    ProjectIndex::invalidate();
    qunsetenv("CHUI_INDEX_CACHE");
}

// Оценка токенов — без токенизатора, но по его арифметике: считается по
// сериям символов, веса откалиброваны по cl100k_base и o200k_base на текстах
// проекта (как — в ChatUsage.cpp). Здесь живые замеры этих токенизаторов:
// если правка эвристики уведёт её от них, тест это покажет.
void TestUsage::estimateRoughly()
{
    QCOMPARE(ChatUsage::estimateTokens(QString()), 0);
    QCOMPARE(ChatUsage::estimateTokens(QStringLiteral("abcd")), 1);
    QCOMPARE(ChatUsage::estimateTokens(QStringLiteral("абвг")), 2);

    // Строка кода: cl100k и o200k дают одинаковые 15 токенов.
    QCOMPARE(ChatUsage::estimateTokens(QStringLiteral("if (a && b) { x[i] = 42; } ")), 13);
    // Смесь кода и русского комментария: 38 токенов у cl100k, 31 у o200k —
    // разброс между токенизаторами сам по себе ±15% (кириллица у них разной
    // длины), поэтому здесь проверяется порядок, а не точность до токена.
    const QString mixed = QStringLiteral("// Пересобрать дерево подсветки от правки, а не с нуля\n"
                                         "void Ast::Tokens::rebuild(const Edit &edit);\n");
    const int mixedTokens = ChatUsage::estimateTokens(mixed);
    QVERIFY2(mixedTokens >= 28 && mixedTokens <= 36, qPrintable(QString::number(mixedTokens)));

    // Серия из одного и того же символа — не слово, а данные (padding,
    // разделитель, хвост base64): токен покрывает 8 символов латиницы, 3 цифры,
    // 1 кириллицы, до 64 — пунктуации. Живой замер DeepSeek: 4000 'x' — 501,
    // 4000 'я' — 3996, 1000 '7' — 334, 1000 '=' — 17. Слово-линейка давала
    // 591, 1229, 153 и 52: первое и четвёртое завышали (на файле из повторов
    // сжатие срабатывало раньше срока), а кириллица с цифрами занижали втрое —
    // вот это была сторона, на которой сервер отвечает 400.
    const int ascii = ChatUsage::estimateTokens(QString(4000, QLatin1Char('x')));
    QVERIFY2(ascii >= 495 && ascii <= 525, qPrintable(QString::number(ascii)));
    const int cyrillic = ChatUsage::estimateTokens(QString(4000, QChar(0x044F)));
    QVERIFY2(cyrillic >= 3950 && cyrillic <= 4150, qPrintable(QString::number(cyrillic)));
    QVERIFY(cyrillic > ascii);
    const int digits = ChatUsage::estimateTokens(QString(1000, QLatin1Char('7')));
    QVERIFY2(digits >= 320 && digits <= 350, qPrintable(QString::number(digits)));
    const int dashes = ChatUsage::estimateTokens(QString(1000, QLatin1Char('=')));
    QVERIFY2(dashes >= 14 && dashes <= 20, qPrintable(QString::number(dashes)));

    // Короткая серия — это `aa`, `--` и `####`: она считается как слово, иначе
    // четыре одинаковых символа стоили бы ноль токенов.
    QCOMPARE(ChatUsage::estimateTokens(QString(4, QLatin1Char('a'))), 1);
    QCOMPARE(ChatUsage::estimateTokens(QString(8, QLatin1Char('#'))), 1);
}

void TestUsage::turnAddsUpBySteps()
{
    ChatUsage::Usage turn;
    turn += ChatUsage::parse(
        QJsonDocument::fromJson(R"({ "prompt_tokens": 1000, "completion_tokens": 200 })").object());
    turn += ChatUsage::parse(QJsonDocument::fromJson(
                                 R"({ "prompt_tokens": 1300, "completion_tokens": 90,
             "prompt_cache_hit_tokens": 1000 })")
                                 .object());
    QCOMPARE(turn.total(), 2590);
    QCOMPARE(turn.cached, 1000);
}

void TestUsage::turnFormat()
{
    ChatUsage::Usage turn;
    turn.prompt = 4200;
    turn.completion = 380;
    turn.cached = 3600;
    QCOMPARE(ChatUsage::formatTurn(turn, 0),
             QStringLiteral("ход: 4580 ток. (4200 → 380 · из кэша 3600)"));
    // Оценка вложений не суммируется с usage: серверный prompt её уже включает.
    QCOMPARE(ChatUsage::formatTurn(turn, 170),
             QStringLiteral("ход: 4580 ток. (4200 → 380 · из кэша 3600) · вложения ≈ 170"));
    QCOMPARE(ChatUsage::formatTurn(ChatUsage::Usage(), 170), QStringLiteral("вложения ≈ 170 ток."));
    // Размышления — часть completion, показываем отдельно, в сумму не добавляем.
    ChatUsage::Usage reasoning;
    reasoning.prompt = 100;
    reasoning.completion = 500;
    reasoning.reasoning = 400;
    QCOMPARE(ChatUsage::formatTurn(reasoning, 0),
             QStringLiteral("ход: 600 ток. (100 → 500 · размышления 400)"));
}

void TestUsage::stepFormat()
{
    ChatUsage::Usage step;
    step.prompt = 1200;
    step.completion = 300;
    QCOMPARE(ChatUsage::formatStep(2, step), QStringLiteral("шаг 2 · 1500 ток. (1200 → 300)"));
    step = ChatUsage::Usage();
    step.prompt = 812;
    step.completion = 64;
    QCOMPARE(ChatUsage::formatStep(7, step), QStringLiteral("шаг 7 · 876 ток. (812 → 64)"));
}

// Возможности моделей из /models: только явные сообщения сервера, без
// догадок по имени — молчание остаётся молчанием, флаг vision ручной.
class TestModelCaps : public QObject
{
    Q_OBJECT

private slots:
    void silenceGivesNothing();
    void openRouterModalities();
    void llamaCppCapabilities();
    void textOnlyIsExplicit();
    void ollamaThinkingCapability();
    void thinkingFlagAndSilence();
    void deepseekEffortAndWindow();
    void settingsFileIsPrivate();
};

void TestModelCaps::silenceGivesNothing()
{
    // DeepSeek и Ollama отдают только id: угадать по имени нельзя.
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "object": "list",
        "data": [ { "id": "deepseek-flash", "object": "model" },
                  { "id": "deepseek-v4-pro", "object": "model" } ]
    })")
                                  .object();
    QVERIFY(ModelCaps::visionModels(reply).isEmpty());
}

void TestModelCaps::openRouterModalities()
{
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "data": [
            { "id": "openai/gpt-4o",
              "architecture": { "input_modalities": ["text", "image"] } },
            { "id": "openai/gpt-3.5-turbo",
              "architecture": { "input_modalities": ["text"] } }
        ]
    })")
                                  .object();
    const QHash<QString, bool> caps = ModelCaps::visionModels(reply);
    QCOMPARE(caps.value(QStringLiteral("openai/gpt-4o")), true);
    QCOMPARE(caps.value(QStringLiteral("openai/gpt-3.5-turbo")), false);
}

void TestModelCaps::llamaCppCapabilities()
{
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "data": [ { "id": "llava:13b", "capabilities": ["completion", "vision"] } ]
    })")
                                  .object();
    QCOMPARE(ModelCaps::visionModels(reply).value(QStringLiteral("llava:13b")), true);
}

// Явное «только текст» — тоже знание: не путать с молчанием.
void TestModelCaps::textOnlyIsExplicit()
{
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "data": [ { "id": "qwen2.5-coder", "capabilities": ["completion"] },
                  { "id": "mystery" } ]
    })")
                                  .object();
    const QHash<QString, bool> caps = ModelCaps::visionModels(reply);
    QVERIFY(caps.contains(QStringLiteral("qwen2.5-coder")));
    QCOMPARE(caps.value(QStringLiteral("qwen2.5-coder")), false);
    QVERIFY(!caps.contains(QStringLiteral("mystery")));
}

// Признак «думает» из ответа сервера: у Ollama думающая модель зовётся как
// угодно (qwen3:8b без «reason» в имени), а «…-pro» у чужого провайдера —
// обычная модель. Перечисление возможностей — это ответ, и «нет» в нём тоже.
void TestModelCaps::ollamaThinkingCapability()
{
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "data": [
            { "id": "qwen3:8b", "capabilities": ["completion", "tools", "thinking"] },
            { "id": "llama3:8b", "capabilities": ["completion", "tools"] },
            { "id": "vendor-x-pro", "supported_parameters": ["tools", "max_tokens"] }
        ]
    })")
                                  .object();
    const QHash<QString, bool> caps = ModelCaps::thinkingModels(reply);
    QCOMPARE(caps.value(QStringLiteral("qwen3:8b")), true);
    QCOMPARE(caps.value(QStringLiteral("llama3:8b")), false);
    // OpenRouter отвечает про размышления тем же списком параметров.
    QCOMPARE(caps.value(QStringLiteral("vendor-x-pro")), false);

    // Ответ сервера главнее имени в обе стороны: qwen3:8b думает без «reason»,
    // а vendor-x-pro по имени сошёл бы за думающую.
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("qwen3:8b"), caps));
    QVERIFY(!AiSettings::isReasoningModel(QStringLiteral("vendor-x-pro"), caps));
    // Про эту модель сервер молчал — решает имя (запасной путь).
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("deepseek-v4-pro"), caps));
    QVERIFY(!AiSettings::supportsReasoning({QStringLiteral("vendor-x-pro")}, caps));
    QVERIFY(AiSettings::supportsReasoning(
        {QStringLiteral("vendor-x-pro"), QStringLiteral("qwen3:8b")}, caps));
}

// Флаг вместо перечисления тоже ответ, а пустой ответ — молчание: тогда
// работает имя (иначе пилюля гасла бы у DeepSeek, который отдаёт одни id).
void TestModelCaps::thinkingFlagAndSilence()
{
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "data": [
            { "id": "local-thinker", "thinking": true },
            { "id": "plain-llm", "thinking": false },
            { "id": "qwen3:32b", "reasoning": { "effort": ["low", "high"] } },
            { "id": "deepseek-v4-pro" }
        ]
    })")
                                  .object();
    const QHash<QString, bool> caps = ModelCaps::thinkingModels(reply);
    QCOMPARE(caps.value(QStringLiteral("local-thinker")), true);
    QCOMPARE(caps.value(QStringLiteral("plain-llm")), false);
    QCOMPARE(caps.value(QStringLiteral("qwen3:32b")), true);
    QVERIFY(!caps.contains(QStringLiteral("deepseek-v4-pro")));
}

// Живой ответ api.deepseek.com (2026-12-08, сокращённый до полей, которые мы
// читаем): у моделей нет ни capabilities, ни thinking — только id, name, окно,
// модальности и объявленные уровни глубины (effort). Без разбора effort признак
// «думает» уходил в запасной путь по имени, где deepseek-flash — «быстрая»,
// и уровень в композере гас в «Авто», хотя reasoning_content приходил.
void TestModelCaps::deepseekEffortAndWindow()
{
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "object": "list",
        "data": [
            { "id": "deepseek-flash", "object": "model",
              "name": "DeepSeek-V4.1-Flash",
              "context_window": 1048576, "max_output_tokens": 393216,
              "input_modalities": ["text", "image"],
              "effort": { "supported_levels": ["low", "high", "max"],
                          "default_level": "high" } },
            { "id": "deepseek-v4-pro", "object": "model",
              "context_window": 1048576, "input_modalities": ["text"],
              "effort": { "supported_levels": ["low", "high", "max"] } },
            { "id": "mystery" }
        ]
    })")
                                  .object();

    // Уровни глубины — ответ про размышления, и он главнее имени.
    const QHash<QString, bool> caps = ModelCaps::thinkingModels(reply);
    QCOMPARE(caps.value(QStringLiteral("deepseek-flash")), true);
    QCOMPARE(caps.value(QStringLiteral("deepseek-v4-pro")), true);
    QVERIFY(!caps.contains(QStringLiteral("mystery")));
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("deepseek-flash"), caps));

    // Сами уровни — чтобы выбрать ближайший к нашему low/medium/high.
    const QHash<QString, QStringList> levels = ModelCaps::effortLevels(reply);
    QCOMPARE(levels.value(QStringLiteral("deepseek-flash")),
             (QStringList{QStringLiteral("low"), QStringLiteral("high"), QStringLiteral("max")}));
    QVERIFY(!levels.contains(QStringLiteral("mystery")));

    // Окно: в таблице ContextBudget для deepseek стоит 128000 — сервер знает лучше.
    const QHash<QString, int> windows = ModelCaps::contextWindows(reply);
    QCOMPARE(windows.value(QStringLiteral("deepseek-flash")), 1048576);
    QCOMPARE(windows.value(QStringLiteral("deepseek-v4-pro")), 1048576);
    QVERIFY(!windows.contains(QStringLiteral("mystery")));
    QCOMPARE(ContextBudget::windowForModel(QStringLiteral("deepseek-flash")), 128000);

    // Модальности из того же ответа: flash понимает картинки, pro — только текст.
    const QHash<QString, bool> vision = ModelCaps::visionModels(reply);
    QCOMPARE(vision.value(QStringLiteral("deepseek-flash")), true);
    QCOMPARE(vision.value(QStringLiteral("deepseek-v4-pro")), false);
}

// В ai.ini лежит ключ API, а QSettings пишет файл по umask. Права — только
// владельцу, и файл уже существует к моменту записи: окна, в котором ключ
// лежит 0644, нет вовсе.
void TestModelCaps::settingsFileIsPrivate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("ai.ini"));
    qputenv("CHUI_AI_INI", path.toUtf8());

    AiSettings settings = AiSettings::fromEnvironment();
    settings.apiKey = QStringLiteral("sk-test");
    settings.save();
    qunsetenv("CHUI_AI_INI");

    QVERIFY(QFile::exists(path));
    const QFileDevice::Permissions perms = QFileInfo(path).permissions();
    QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
    QVERIFY(perms.testFlag(QFileDevice::WriteOwner));
    QVERIFY(!perms.testFlag(QFileDevice::ReadGroup));
    QVERIFY(!perms.testFlag(QFileDevice::ReadOther));
    // Ключ действительно записан: проверка выше — про права, а не про пустой файл.
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QVERIFY(file.readAll().contains("sk-test"));
}

// ── Git-статус рабочего дерева ───────────────────────────────────────────────
// Разбор `git status --porcelain=v1 -z` — чистая функция, поэтому проверяется
// без репозитория: пути в -z не экранируются, у переименования СЛЕДУЮЩАЯ
// запись — старый путь (фантом в дереве недопустим), а у каталогов статуса
// нет вовсе — пометку «внутри есть изменения» дорисовываем сами.
namespace {

bool runGit(const QString &dir, const QStringList &arguments)
{
    QProcess git;
    git.setWorkingDirectory(dir);
    git.start(QStringLiteral("git"), arguments);
    if (!git.waitForStarted(1000) || !git.waitForFinished(15000))
        return false;
    return git.exitStatus() == QProcess::NormalExit && git.exitCode() == 0;
}

} // namespace

// Палитра файлов (Ctrl+P и подсказка «@» в чате): список берётся у индекса
// проекта — один обход на проект, а не обход дерева на каждое нажатие.
class TestFileTree : public QObject
{
    Q_OBJECT

private slots:
    void listFilesFromIndex();
};

void TestFileTree::listFilesFromIndex()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/editor")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("qml")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("build/CMakeFiles")));
    const auto write = [](const QString &path, const QByteArray &bytes) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly))
            return false;
        file.write(bytes);
        return true;
    };
    QVERIFY(write(root + QStringLiteral("/src/editor/CodeEditorItem.cpp"), "// код\n"));
    QVERIFY(write(root + QStringLiteral("/src/main.cpp"), "int main() {}\n"));
    // Двоичный или не текстовый по расширению файл: индексу он не нужен,
    // а палитре — нужен (человек вправе его открыть).
    QVERIFY(write(root + QStringLiteral("/qml/icon.svg"), "<svg/>\n"));
    QVERIFY(write(root + QStringLiteral("/build/CMakeFiles/generated.cpp"), "int x;\n"));

    FileTreeModel model;
    model.setRootPath(root);

    // Потолок списка соблюдается.
    QCOMPARE(model.listFiles(QString(), 2).size(), 2);

    // Подстрока без учёта регистра: «editoritem» находит CodeEditorItem.cpp.
    const QVariantList rows = model.listFiles(QStringLiteral("editoritem"), 10);
    QCOMPARE(rows.size(), 1);
    const QVariantMap row = rows.value(0).toMap();
    QCOMPARE(row.value(QStringLiteral("relPath")).toString(),
             QStringLiteral("src/editor/CodeEditorItem.cpp"));
    QCOMPARE(row.value(QStringLiteral("name")).toString(), QStringLiteral("CodeEditorItem.cpp"));
    QCOMPARE(row.value(QStringLiteral("dir")).toString(), QStringLiteral("src/editor"));
    QCOMPARE(row.value(QStringLiteral("path")).toString(),
             root + QStringLiteral("/src/editor/CodeEditorItem.cpp"));

    // build/ в палитру не попадает, а .svg — попадает: индекс хранит только
    // текст, список для палитры снимается тем же обходом без отбора.
    QStringList relPaths;
    const QVariantList all = model.listFiles(QString(), 100);
    for (const QVariant &value : all)
        relPaths.append(value.toMap().value(QStringLiteral("relPath")).toString());
    QVERIFY(relPaths.contains(QStringLiteral("qml/icon.svg")));
    QVERIFY(!relPaths.contains(QStringLiteral("build/CMakeFiles/generated.cpp")));
}

class TestGitStatus : public QObject
{
    Q_OBJECT

private slots:
    void porcelainParse();
    void summaryText();
    void liveRepository();
    void treeModelShowsStatus();
    void gitDirAndWorktree();
    void watcherNoticesGitCommands();
    void treeModelSeesExternalGit();
};

void TestGitStatus::porcelainParse()
{
    const QByteArray porcelain = QByteArrayLiteral(" M src/a.cpp\0"
                                                   "?? new.txt\0"
                                                   "R  src/new_name.cpp\0src/old_name.cpp\0"
                                                   "A  staged.h\0"
                                                   "UU src/conflict.cpp\0"
                                                   "D  gone.txt\0"
                                                   " M src/deep/nested/c.cpp\0");
    const QHash<QString, QString> statuses = GitStatus::parse(porcelain, QStringLiteral("/proj/"));

    QCOMPARE(statuses.value(QStringLiteral("/proj/src/a.cpp")), QStringLiteral("M"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/new.txt")), QStringLiteral("?"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/src/new_name.cpp")), QStringLiteral("R"));
    // Старый путь переименования — не файл: разбери его как запись, в дереве
    // появилась бы строка-фантом.
    QVERIFY(!statuses.contains(QStringLiteral("/proj/src/old_name.cpp")));
    QCOMPARE(statuses.value(QStringLiteral("/proj/staged.h")), QStringLiteral("A"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/src/conflict.cpp")), QStringLiteral("U"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/gone.txt")), QStringLiteral("D"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/src/deep/nested/c.cpp")), QStringLiteral("M"));

    // Каталоги: svёрнутое дерево иначе ничего бы не показало.
    QCOMPARE(statuses.value(QStringLiteral("/proj/src")), QStringLiteral("*"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/src/deep")), QStringLiteral("*"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/src/deep/nested")), QStringLiteral("*"));
    QVERIFY(!statuses.contains(QStringLiteral("/proj")));
    QCOMPARE(statuses.size(), 10);

    // Пустой вывод — « не репозиторий»/«чисто»: подсвечивать нечего.
    QVERIFY(GitStatus::parse(QByteArray(), QStringLiteral("/proj")).isEmpty());
}

void TestGitStatus::summaryText()
{
    const QHash<QString, QString> statuses = GitStatus::parse(
        QByteArrayLiteral(" M a.cpp\0 M b.cpp\0?? c.txt\0D  d.h\0"), QStringLiteral("/p"));
    QCOMPARE(GitStatus::summary(statuses),
             QStringLiteral("изменено 2 · удалено 1 · не отслеживается 1"));
    // Каталоги в счёт не идут: они лишь повторяют изменения своих файлов.
    QVERIFY(GitStatus::summary(
                GitStatus::parse(QByteArrayLiteral(" M src/a.cpp\0"), QStringLiteral("/p")))
                .contains(QStringLiteral("изменено 1")));
    QVERIFY(GitStatus::summary({}).isEmpty());
}

// Живой репозиторий во временном каталоге: проверяется сам вызов git и
// превращение относительных путей в абсолютные (делегат сверяет их с деревом).
void TestGitStatus::liveRepository()
{
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        QSKIP("git не установлен");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(runGit(dir.path(), {QStringLiteral("init"), QStringLiteral("-q")}));
    // Чистый репозиторий: git молчит — и дерево ничего не подсвечивает.
    QVERIFY(GitStatus::read(dir.path()).isEmpty());

    const QString tracked = dir.path() + QStringLiteral("/tracked.txt");
    {
        QFile file(tracked);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("one\n");
    }
    QVERIFY(runGit(dir.path(), {QStringLiteral("add"), QStringLiteral("tracked.txt")}));
    QVERIFY(runGit(dir.path(),
                   {QStringLiteral("-c"), QStringLiteral("user.email=t@t"), QStringLiteral("-c"),
                    QStringLiteral("user.name=t"), QStringLiteral("commit"), QStringLiteral("-qm"),
                    QStringLiteral("init")}));
    QVERIFY(GitStatus::read(dir.path()).isEmpty());

    {
        QFile file(tracked);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("two\n");
    }
    QFile untracked(dir.path() + QStringLiteral("/new.txt"));
    QVERIFY(untracked.open(QIODevice::WriteOnly));
    untracked.close();

    const QHash<QString, QString> statuses = GitStatus::read(dir.path());
    QCOMPARE(statuses.value(tracked), QStringLiteral("M"));
    QCOMPARE(statuses.value(dir.path() + QStringLiteral("/new.txt")), QStringLiteral("?"));
    QVERIFY(GitStatus::summary(statuses).contains(QStringLiteral("изменено 1")));
}

// Проводник: ответ git приходит из рабочего потока, а строка дерева берёт
// статус через rowInfo — значит счётчик обновлений обязан вырасти.
void TestGitStatus::treeModelShowsStatus()
{
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        QSKIP("git не установлен");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(runGit(dir.path(), {QStringLiteral("init"), QStringLiteral("-q")}));
    const QString fresh = dir.path() + QStringLiteral("/fresh.txt");
    {
        QFile file(fresh);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
    }

    FileTreeModel model;
    model.setRootPath(dir.path());
    model.refreshGitStatus();
    QTRY_VERIFY_WITH_TIMEOUT(
        model.rowInfoByPath(fresh).value(QStringLiteral("gitStatus")).toString() ==
            QLatin1String("?"),
        15000);
    // Сам корень в дереве не рисуется (это rootIndex), поэтому его git не
    // помечает: у строки-корня пометки нет, пометки — у файлов и папок внутри.
    QCOMPARE(model.rowInfoByPath(dir.path()).value(QStringLiteral("gitStatus")).toString(),
             QString());
    QVERIFY(model.gitSummary().contains(QStringLiteral("не отслеживается")));
    QVERIFY(model.gitRevision() > 0);

    // Делегат дерева берёт строку РОЛЯМИ модели, а не через TreeView.index(row):
    // индекс вида в момент перестройки дерева (layoutChanged от QFileSystemModel)
    // указывал не на ту строку, и проводник показывал чужой каталог.
    const QList<QByteArray> roles = model.roleNames().values();
    QVERIFY(roles.contains(QByteArrayLiteral("gitStatus")));
    QVERIFY(roles.contains(QByteArrayLiteral("isDir")));
    QVERIFY(roles.contains(QByteArrayLiteral("sizeText")));

    QTRY_VERIFY_WITH_TIMEOUT(model.indexForPath(fresh).isValid(), 15000);
    const QModelIndex freshRow = model.indexForPath(fresh);
    QCOMPARE(model.data(freshRow, FileTreeModel::GitStatusRole).toString(), QStringLiteral("?"));
    QCOMPARE(model.data(freshRow, FileTreeModel::IsDirRole).toBool(), false);
    QVERIFY(!model.data(freshRow, FileTreeModel::SizeTextRole).toString().isEmpty());
}

// `.git` бывает и файлом (worktree, подмодуль), а его отсутствие — это не
// «наблюдать не за чем»: за корнем всё равно надо смотреть, иначе `git init`
// в открытой папке останется незамеченным.
void TestGitStatus::gitDirAndWorktree()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(GitStatus::gitDir(dir.path()).isEmpty());

    const QString worktree = dir.path() + QStringLiteral("/wt");
    QVERIFY(QDir().mkpath(worktree));
    const QString dotGitPath = worktree + QStringLiteral("/.git");

    // Абсолютный gitdir: так его пишет `git worktree add` для внешнего пути.
    {
        QFile dotGit(dotGitPath);
        QVERIFY(dotGit.open(QIODevice::WriteOnly));
        dotGit.write("gitdir: " + (dir.path() + QStringLiteral("/main/.git")).toUtf8() + "\n");
    }
    QCOMPARE(GitStatus::gitDir(worktree),
             QDir::cleanPath(dir.path() + QStringLiteral("/main/.git")));

    // Относительный — путь считается от корня проекта, а не от cwd.
    {
        QFile dotGit(dotGitPath);
        QVERIFY(dotGit.open(QIODevice::WriteOnly | QIODevice::Truncate));
        dotGit.write("gitdir: ../main/.git\n");
    }
    QCOMPARE(GitStatus::gitDir(worktree),
             QDir::cleanPath(worktree + QStringLiteral("/../main/.git")));

    // Мусор в файле — не репозиторий: любой .git подряд брать нельзя.
    {
        QFile dotGit(dotGitPath);
        QVERIFY(dotGit.open(QIODevice::WriteOnly | QIODevice::Truncate));
        dotGit.write("nonsense\n");
    }
    QVERIFY(GitStatus::gitDir(worktree).isEmpty());
}

// Внешние команды git не проходят через модель: `git add` переписывает индекс,
// коммит — ссылку ветки. Наблюдение за .git обязано это заметить, иначе
// проводник показывал бы состояние на момент открытия проекта.
void TestGitStatus::watcherNoticesGitCommands()
{
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        QSKIP("git не установлен");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(runGit(dir.path(), {QStringLiteral("init"), QStringLiteral("-q")}));
    const QString git = dir.path() + QStringLiteral("/.git");

    GitStatus::Watcher watcher;
    // Хвостовой слэш нормализуется: иначе сравнение путей в модели расходится.
    watcher.setRoot(dir.path() + QLatin1Char('/'));
    QCOMPARE(watcher.root(), QDir::cleanPath(dir.path()));
    QVERIFY(watcher.watchedPaths().contains(git));
    QVERIFY(watcher.watchedPaths().contains(git + QStringLiteral("/HEAD")));

    const QString tracked = dir.path() + QStringLiteral("/tracked.txt");
    {
        QFile file(tracked);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("one\n");
    }

    // Событие о правке, сделанной ДО подписки, ждать нечего: spy создаётся
    // сразу после setRoot и до команд — а они идут после.
    QSignalSpy changed(&watcher, &GitStatus::Watcher::changed);
    QVERIFY(runGit(dir.path(), {QStringLiteral("add"), QStringLiteral("tracked.txt")}));
    QTRY_VERIFY_WITH_TIMEOUT(changed.count() > 0, 15000);

    // git переписывает индекс переименованием (tmp + rename), а наблюдение за
    // переименованным файлом QFileSystemWatcher снимает: если его не
    // переустановить, вторая команда пройдёт мимо.
    const int afterAdd = changed.count();
    QVERIFY(runGit(dir.path(),
                   {QStringLiteral("-c"), QStringLiteral("user.email=t@t"), QStringLiteral("-c"),
                    QStringLiteral("user.name=t"), QStringLiteral("commit"), QStringLiteral("-qm"),
                    QStringLiteral("init")}));
    QTRY_VERIFY_WITH_TIMEOUT(changed.count() > afterAdd, 15000);

    // Репозиторий, созданный в уже открытой папке: пока его не было, следили
    // за корнем — и появление .git тоже обязано дойти до вызывающего.
    QTemporaryDir plain;
    QVERIFY(plain.isValid());
    GitStatus::Watcher late;
    late.setRoot(plain.path());
    QCOMPARE(late.watchedPaths(), QStringList{QDir::cleanPath(plain.path())});
    QSignalSpy lateSpy(&late, &GitStatus::Watcher::changed);
    QVERIFY(runGit(plain.path(), {QStringLiteral("init"), QStringLiteral("-q")}));
    QTRY_VERIFY_WITH_TIMEOUT(lateSpy.count() > 0, 15000);
}

// Связка целиком: `git add` из терминала меняет строку под фильтром без
// единого действия в дереве.
void TestGitStatus::treeModelSeesExternalGit()
{
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        QSKIP("git не установлен");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(runGit(dir.path(), {QStringLiteral("init"), QStringLiteral("-q")}));

    FileTreeModel model;
    model.setRootPath(dir.path());
    QTRY_VERIFY_WITH_TIMEOUT(model.gitRevision() > 0, 15000);
    QVERIFY(model.gitSummary().isEmpty()); // репозиторий пуст — подсвечивать нечего

    const QString staged = dir.path() + QStringLiteral("/staged.txt");
    {
        QFile file(staged);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
    }
    QVERIFY(runGit(dir.path(), {QStringLiteral("add"), QStringLiteral("staged.txt")}));
    QTRY_VERIFY_WITH_TIMEOUT(model.gitSummary().contains(QStringLiteral("новых 1")), 15000);
}

// ── Замена по файлам проекта ─────────────────────────────────────────────────
// Самое опасное место панели поиска: массовая правка файлов. Проверяется во
// временном каталоге — кодировки (BOM, CRLF, чужой charset), «целое слово»
// с кириллицей, защита несохранённых правок и то, что между показом плана и
// записью файл мог измениться.
class TestProjectReplace : public QObject
{
    Q_OBJECT

private slots:
    void caseAndWholeWord();
    void planCountsAndPreview();
    void applyKeepsEncoding();
    void planSkipsUnsafeFiles();
    void planCanonicalPaths();
    void applyNoticesChangedFile();
    void undoRefusesLaterChanges();
    void regexWithCaptures();
};

namespace {

QString writeFileText(const QString &dir, const QString &name, const QByteArray &bytes)
{
    const QString path = dir + QLatin1Char('/') + name;
    QFile file(path);
    if (file.open(QIODevice::WriteOnly))
        file.write(bytes);
    return path;
}

} // namespace

void TestProjectReplace::caseAndWholeWord()
{
    ProjectReplace::Options plain;
    QCOMPARE(
        ProjectReplace::countMatches(QStringLiteral("Foo foo FOO"), QStringLiteral("foo"), plain),
        3);
    // Кириллица сравнивается средствами QString: в байтах регистр не смешать.
    QCOMPARE(ProjectReplace::countMatches(QStringLiteral("Найти найти НАЙТИ"),
                                          QStringLiteral("найти"), plain),
             3);

    ProjectReplace::Options strict;
    strict.caseSensitive = true;
    QCOMPARE(
        ProjectReplace::countMatches(QStringLiteral("Foo foo FOO"), QStringLiteral("foo"), strict),
        1);

    // Целое слово: внутри concat и рядом с подчёркиванием — не совпадение.
    ProjectReplace::Options word;
    word.wholeWord = true;
    QCOMPARE(ProjectReplace::countMatches(QStringLiteral("cat concat cat_x (cat)"),
                                          QStringLiteral("cat"), word),
             2);
    QCOMPARE(ProjectReplace::countMatches(QStringLiteral("кот котик (кот)"), QStringLiteral("кот"),
                                          word),
             2);
}

// Регулярка: needle — шаблон, а в replacement работают захваты. Литерал с
// обратным слэшем по-прежнему никак не толкуется — это отдельный режим.
void TestProjectReplace::regexWithCaptures()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFileText(dir.path(), QStringLiteral("calls.txt"),
                      QByteArrayLiteral("log(one, 1)\nsave(two, 2)\nlog(three, 3)\n"));

    ProjectReplace::Options options;
    options.regex = true;
    QCOMPARE(ProjectReplace::countMatches(QStringLiteral("log(one, 1) log(three, 3)"),
                                          QStringLiteral("log\\((\\w+), (\\d)\\)"), options),
             2);

    const ProjectReplace::Plan plan =
        ProjectReplace::plan(dir.path(), {path}, QStringLiteral("log\\((\\w+), (\\d)\\)"),
                             QStringLiteral("write(\\2, \\1)"), options);
    QCOMPARE(plan.files.size(), 1);
    QCOMPARE(plan.total, 2);
    QCOMPARE(plan.files.first().before, QStringLiteral("log(one, 1)"));
    QCOMPARE(plan.files.first().after, QStringLiteral("write(1, one)"));

    const ProjectReplace::Report report = ProjectReplace::apply(plan);
    QCOMPARE(report.files, 1);
    QCOMPARE(report.replaced, 2);
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()),
             QStringLiteral("write(1, one)\nsave(two, 2)\nwrite(3, three)\n"));

    // «Целое слово» у регулярки — те же границы: \blog() совпадает, xlog — нет.
    ProjectReplace::Options word;
    word.regex = true;
    word.wholeWord = true;
    QCOMPARE(
        ProjectReplace::countMatches(QStringLiteral("log xlog log2"), QStringLiteral("log"), word),
        1);
    // Битый шаблон — ни одного совпадения, а не ошибка на весь проект.
    QCOMPARE(
        ProjectReplace::countMatches(QStringLiteral("log(1)"), QStringLiteral("log("), options), 0);
}

void TestProjectReplace::planCountsAndPreview()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = writeFileText(dir.path(), QStringLiteral("a.txt"),
                                        QByteArrayLiteral("one two\nthree two\n"));
    const QString second =
        writeFileText(dir.path(), QStringLiteral("b.txt"), QByteArrayLiteral("two\n"));

    ProjectReplace::Options options;
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        dir.path(), {first, second}, QStringLiteral("two"), QStringLiteral("2"), options);

    QCOMPARE(plan.files.size(), 2);
    QCOMPARE(plan.total, 3);
    // Путь от корня — так файл показывает панель; путь абсолютный — для записи.
    QCOMPARE(plan.files.at(0).file, QStringLiteral("a.txt"));
    QCOMPARE(plan.files.at(0).path, first);
    QCOMPARE(plan.files.at(0).count, 2);
    QCOMPARE(plan.files.at(0).line, 1);
    QCOMPARE(plan.files.at(0).before, QStringLiteral("one two"));
    QCOMPARE(plan.files.at(0).after, QStringLiteral("one 2"));
    QCOMPARE(plan.files.at(1).line, 1);

    // Один и тот же путь дважды (разные строки результата) — один файл плана.
    const ProjectReplace::Plan once = ProjectReplace::plan(
        dir.path(), {first, first}, QStringLiteral("two"), QStringLiteral("2"), options);
    QCOMPARE(once.files.size(), 1);
}

void TestProjectReplace::applyKeepsEncoding()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // BOM и CRLF — часть файла: после замены они обязаны остаться на месте.
    const QString path = writeFileText(dir.path(), QStringLiteral("crlf.txt"),
                                       QByteArray("\xEF\xBB\xBF"
                                                  "line one\r\nline two\r\n"));

    ProjectReplace::Options options;
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        dir.path(), {path}, QStringLiteral("two"), QStringLiteral("2"), options);
    QCOMPARE(plan.total, 1);

    const ProjectReplace::Report report = ProjectReplace::apply(plan);
    QCOMPARE(report.files, 1);
    QCOMPARE(report.replaced, 1);
    QCOMPARE(report.written, QStringList{path});
    QVERIFY(report.failed.isEmpty());

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray saved = file.readAll();
    QVERIFY(saved.startsWith(QByteArray("\xEF\xBB\xBF")));
    QCOMPARE(saved, QByteArray("\xEF\xBB\xBF"
                               "line one\r\nline 2\r\n"));

    // Откат: снимок хранит байты «до» и отпечаток записанного, поэтому файл
    // возвращается байт в байт — вместе с BOM и CRLF.
    QCOMPARE(report.snapshots.size(), 1);
    QCOMPARE(report.snapshots.first().path, path);
    QVERIFY(report.snapshots.first().before.startsWith(QByteArray("\xEF\xBB\xBF")));

    const ProjectReplace::UndoReport undone = ProjectReplace::undo(report.snapshots);
    QCOMPARE(undone.files, 1);
    QCOMPARE(undone.restored, QStringList{path});
    file.close();
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("\xEF\xBB\xBF"
                                        "line one\r\nline two\r\n"));
}

void TestProjectReplace::planSkipsUnsafeFiles()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString clean =
        writeFileText(dir.path(), QStringLiteral("clean.txt"), QByteArrayLiteral("needle\n"));
    // Длина задана явно: QByteArray(const char*) обрезал бы строку на NUL,
    // и «двоичный» файл оказался бы обычным текстом.
    const QString binary =
        writeFileText(dir.path(), QStringLiteral("bin.dat"), QByteArray("needle\0\x01", 8));
    // Не UTF-8 (битая последовательность cp1251): перекодировать — испортить.
    const QString legacy =
        writeFileText(dir.path(), QStringLiteral("old.txt"), QByteArray("\xC0\xC1 needle"));
    const QString protectedFile =
        writeFileText(dir.path(), QStringLiteral("open.txt"), QByteArrayLiteral("needle\n"));

    ProjectReplace::Options options;
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        dir.path(), {clean, binary, legacy, protectedFile, QStringLiteral("/etc/passwd")},
        QStringLiteral("needle"), QStringLiteral("x"), options, QStringList{protectedFile});

    QCOMPARE(plan.files.size(), 1);
    QCOMPARE(plan.files.first().file, QStringLiteral("clean.txt"));
    QCOMPARE(plan.skipped.size(), 4);
    QVERIFY(plan.skipped.join(QLatin1Char(';')).contains(QStringLiteral("двоичный")));
    QVERIFY(plan.skipped.join(QLatin1Char(';')).contains(QStringLiteral("не UTF-8")));
    QVERIFY(plan.skipped.join(QLatin1Char(';')).contains(QStringLiteral("несохранёнными")));
    QVERIFY(plan.skipped.join(QLatin1Char(';')).contains(QStringLiteral("вне проекта")));
}

// «Внутри проекта» проверяется каноническими путями: ссылка `alias -> outside`,
// лежащая в дереве, иначе прошла бы как обычный каталог, и замена записала бы
// файл за пределами проекта. Обратная сторона — защита открытых вкладок:
// protectedPaths приходят из другого компонента обычными строками, поэтому
// канонизируются обе стороны, и файл, найденный через ссылку внутри дерева,
// узнаётся как тот же самый.
void TestProjectReplace::planCanonicalPaths()
{
    QTemporaryDir dir;
    QTemporaryDir outside;
    QVERIFY(dir.isValid() && outside.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("sub")));
    writeFileText(outside.path(), QStringLiteral("secret.txt"), QByteArrayLiteral("needle\n"));
    const QString real =
        writeFileText(dir.path(), QStringLiteral("sub/real.txt"), QByteArrayLiteral("needle\n"));
    const QString plain =
        writeFileText(dir.path(), QStringLiteral("plain.txt"), QByteArrayLiteral("needle\n"));
    if (!QFile::link(outside.path(), dir.path() + QStringLiteral("/alias")) ||
        !QFile::link(dir.path() + QStringLiteral("/sub"), dir.path() + QStringLiteral("/inner"))) {
        QSKIP("символические ссылки не поддерживаются");
    }

    ProjectReplace::Options options;
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        dir.path(),
        {dir.path() + QStringLiteral("/alias/secret.txt"), // наружу — нельзя
         dir.path() + QStringLiteral("/inner/real.txt"), // тот же файл через ссылку
         plain},                                         // обычный файл проекта
        QStringLiteral("needle"), QStringLiteral("x"), options, QStringList{real});

    QCOMPARE(plan.files.size(), 1);
    QCOMPARE(plan.files.first().file, QStringLiteral("plain.txt"));
    QCOMPARE(plan.skipped.size(), 2);
    QVERIFY(plan.skipped.join(QLatin1Char(';')).contains(QStringLiteral("вне проекта")));
    QVERIFY(plan.skipped.join(QLatin1Char(';')).contains(QStringLiteral("несохранёнными")));

    const ProjectReplace::Report report = ProjectReplace::apply(plan);
    QCOMPARE(report.files, 1);
    // За ссылкой ничего не тронуто: туда писать было нечего.
    QFile secret(outside.path() + QStringLiteral("/secret.txt"));
    QVERIFY(secret.open(QIODevice::ReadOnly));
    QCOMPARE(secret.readAll(), QByteArrayLiteral("needle\n"));
    secret.close();
    QFile protectedOne(real);
    QVERIFY(protectedOne.open(QIODevice::ReadOnly));
    QCOMPARE(protectedOne.readAll(), QByteArrayLiteral("needle\n"));
    protectedOne.close();
    QFile written(plain);
    QVERIFY(written.open(QIODevice::ReadOnly));
    QCOMPARE(written.readAll(), QByteArrayLiteral("x\n"));
}

void TestProjectReplace::applyNoticesChangedFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFileText(dir.path(), QStringLiteral("a.txt"), QByteArrayLiteral("needle\n"));

    ProjectReplace::Options options;
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        dir.path(), {path}, QStringLiteral("needle"), QStringLiteral("x"), options);
    QCOMPARE(plan.total, 1);

    // Между планом и подтверждением файл правили снаружи: записывать старое
    // содержимое нельзя, а совпадений больше нет — честный отказ.
    writeFileText(dir.path(), QStringLiteral("a.txt"), QByteArrayLiteral("changed\n"));
    const ProjectReplace::Report report = ProjectReplace::apply(plan);
    QCOMPARE(report.files, 0);
    QCOMPARE(report.replaced, 0);
    QCOMPARE(report.failed.size(), 1);
    QVERIFY(report.failed.first().contains(QStringLiteral("совпадений больше нет")));

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("changed\n"));
}

// Откат последней замены: файл, который после неё правили (сохранили в
// редакторе, переключили ветку), не трогается — отмена не должна затирать
// работу, сделанную уже после замены.
void TestProjectReplace::undoRefusesLaterChanges()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString changed =
        writeFileText(dir.path(), QStringLiteral("changed.txt"), QByteArrayLiteral("needle\n"));
    const QString busy =
        writeFileText(dir.path(), QStringLiteral("busy.txt"), QByteArrayLiteral("needle\n"));

    ProjectReplace::Options options;
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        dir.path(), {changed, busy}, QStringLiteral("needle"), QStringLiteral("x"), options);
    const ProjectReplace::Report report = ProjectReplace::apply(plan);
    QCOMPARE(report.files, 2);

    // Один файл поправили снаружи, второй открыт с несохранёнными правками:
    // откат обязан промолчать по обоим, а не затереть чужую работу.
    writeFileText(dir.path(), QStringLiteral("changed.txt"), QByteArrayLiteral("x later\n"));
    const ProjectReplace::UndoReport undone =
        ProjectReplace::undo(report.snapshots, QStringList{busy});
    QCOMPARE(undone.files, 0);
    QCOMPARE(undone.skipped.size(), 2);
    QVERIFY(undone.skipped.join(QLatin1Char(';')).contains(QStringLiteral("изменился после")));
    QVERIFY(undone.skipped.join(QLatin1Char(';')).contains(QStringLiteral("несохранёнными")));

    QFile file(changed);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("x later\n"));
    file.close();
    file.setFileName(busy);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("x\n"));
}

// ── Бюджет контекста: окно модели, оценка и сжатие ──────────────────────────
// Правила, на которых держится сжатие: окно по id модели, цена сообщения,
// дедуп шума в выводе команды и границы групп tool_call/tool_result. Всё это
// чистые функции — проверяются без сети, без модели и без QML.
class TestContextBudget : public QObject
{
    Q_OBJECT

private slots:
    void windowByModelId();
    void percentOfWindow();
    void messageTokensCountsCalls();
    void toolSchemaCountsOverhead();
    void dropOldestKeepsGroupsWhole();
    void dropOldestLeavesShortHistoryAlone();
    void dropOldestAlwaysKeepsLastGroup();
    void commandOutputFoldsRepeats();
    void commandOutputFoldsProgress();
    void commandOutputStripsAnsiAndCarriageReturns();
    void commandOutputCapsLines();
};

void TestContextBudget::windowByModelId()
{
    // Известные семейства — по таблице провайдеров.
    QCOMPARE(ContextBudget::windowForModel(QStringLiteral("deepseek-chat")), 128000);
    QCOMPARE(ContextBudget::windowForModel(QStringLiteral("deepseek-reasoner")), 128000);
    QCOMPARE(ContextBudget::windowForModel(QStringLiteral("llama3.2:3b")), 8192);
    QCOMPARE(ContextBudget::windowForModel(QStringLiteral("claude-3-5-sonnet")), 200000);
    // Неизвестное имя — безопасная середина, а не «сколько угодно»: меньшее окно
    // стоит одного лишнего сжатия, большее — 400 от сервера вместо ответа.
    QCOMPARE(ContextBudget::windowForModel(QStringLiteral("my-tuned-model")), 32768);
    QCOMPARE(ContextBudget::windowForModel(QString()), 32768);
}

void TestContextBudget::percentOfWindow()
{
    QCOMPARE(ContextBudget::percentOf(64000, 128000), 50);
    QCOMPARE(ContextBudget::percentOf(0, 128000), 0);
    // Окно неизвестно — процент не выдумываем.
    QCOMPARE(ContextBudget::percentOf(1000, 0), 0);
    // Больше окна — больше 100%, а не «уперлось в потолок»: именно эта цифра
    // показывает, что запрос вообще не влезет.
    QCOMPARE(ContextBudget::percentOf(160000, 128000), 125);
}

void TestContextBudget::messageTokensCountsCalls()
{
    const QJsonObject user{{QStringLiteral("role"), QStringLiteral("user")},
                           {QStringLiteral("content"), QString(400, QLatin1Char('a'))}};
    // Текст по оценке ChatUsage плюс запас на роль: роль и запятые тоже стоят.
    QCOMPARE(ContextBudget::messageTokens(user),
             ContextBudget::textTokens(user.value("content").toString()) + 4);

    // Вызов инструмента — тоже вход: имя, аргументы и id сервер считает
    // текстом, плюс разметка вызова. Без id шаг с вызовом занижался на 13%.
    const QJsonObject call{
        {QStringLiteral("id"), QStringLiteral("call_1")},
        {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"),
         QJsonObject{{QStringLiteral("name"), QStringLiteral("read_file")},
                     {QStringLiteral("arguments"), QStringLiteral("{\"path\":\"a.cpp\"}")}}}};
    const QJsonObject assistant{{QStringLiteral("role"), QStringLiteral("assistant")},
                                {QStringLiteral("content"), QString()},
                                {QStringLiteral("tool_calls"), QJsonArray{call}}};
    const int expected = 4 + ContextBudget::textTokens(QStringLiteral("call_1")) +
                         ContextBudget::textTokens(QStringLiteral("read_file")) +
                         ContextBudget::textTokens(QStringLiteral("{\"path\":\"a.cpp\"}")) +
                         ContextBudget::kToolCallOverhead;
    QCOMPARE(ContextBudget::messageTokens(assistant), expected);

    // Ответ инструмента ссылается на вызов тем же id: он едет в запросе второй
    // раз, и сервер берёт за него столько же. Проверка держит обе половины.
    const QJsonObject result{{QStringLiteral("role"), QStringLiteral("tool")},
                             {QStringLiteral("tool_call_id"), QStringLiteral("call_1")},
                             {QStringLiteral("content"), QStringLiteral("src\nqml")}};
    QCOMPARE(ContextBudget::messageTokens(result),
             4 + ContextBudget::textTokens(QStringLiteral("call_1")) +
                 ContextBudget::textTokens(QStringLiteral("src\nqml")) +
                 ContextBudget::kToolResultOverhead);
    // Обычное сообщение без идентификаторов обвязку шага не получает.
    QCOMPARE(ContextBudget::messageTokens(user),
             ContextBudget::textTokens(user.value("content").toString()) + 4);
}

// Схема инструментов — не только JSON: сервер берёт разовую обвязку за
// наличие tools и добавку на каждый инструмент (живой замер DeepSeek: 200
// и 13 токенов). Без поправки бюджет занижал вход на 16% на полном наборе
// из девятнадцати — и порог сжатия опаздывал.
void TestContextBudget::toolSchemaCountsOverhead()
{
    QCOMPARE(ContextBudget::toolSchemaTokens(QJsonArray{}), 0);
    const QJsonObject tool{
        {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"),
         QJsonObject{{QStringLiteral("name"), QStringLiteral("list_dir")},
                     {QStringLiteral("description"), QStringLiteral("Файлы каталога.")}}}};
    const QJsonArray one{tool};
    const QJsonArray three{tool, tool, tool};
    const auto textOf = [](const QJsonArray &schema) {
        return ContextBudget::textTokens(
            QString::fromUtf8(QJsonDocument(schema).toJson(QJsonDocument::Compact)));
    };
    QCOMPARE(ContextBudget::toolSchemaTokens(one),
             textOf(one) + ContextBudget::kToolsBase + ContextBudget::kToolOverhead);
    QCOMPARE(ContextBudget::toolSchemaTokens(three),
             textOf(three) + ContextBudget::kToolsBase + 3 * ContextBudget::kToolOverhead);
    // Разовая обвязка одна на схему, а не на инструмент: три инструмента стоят
    // на две добавки больше одного, а не втрое.
    QCOMPARE(ContextBudget::toolSchemaTokens(three) - ContextBudget::toolSchemaTokens(one),
             textOf(three) - textOf(one) + 2 * ContextBudget::kToolOverhead);
}

void TestContextBudget::dropOldestKeepsGroupsWhole()
{
    // Ход агента: два шага с вызовами и финальный текст. Первый вывод дорогой
    // (≈1000 токенов), остальное — мелочь.
    const QJsonObject callOne{{QStringLiteral("id"), QStringLiteral("call_1")},
                              {QStringLiteral("function"),
                               QJsonObject{{QStringLiteral("name"), QStringLiteral("read_file")}}}};
    const QJsonObject callTwo{{QStringLiteral("id"), QStringLiteral("call_2")},
                              {QStringLiteral("function"),
                               QJsonObject{{QStringLiteral("name"), QStringLiteral("list_dir")}}}};
    const QJsonArray messages{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                    {QStringLiteral("content"), QString(4000, QLatin1Char('a'))}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), QString()},
                    {QStringLiteral("tool_calls"), QJsonArray{callOne}}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("tool")},
                    {QStringLiteral("tool_call_id"), QStringLiteral("call_1")},
                    {QStringLiteral("content"), QString(4000, QLatin1Char('b'))}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), QString()},
                    {QStringLiteral("tool_calls"), QJsonArray{callTwo}}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("tool")},
                    {QStringLiteral("tool_call_id"), QStringLiteral("call_2")},
                    {QStringLiteral("content"), QStringLiteral("ok")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), QStringLiteral("готово")}},
    };

    const ContextBudget::Cut cut = ContextBudget::dropOldest(messages, 200);
    QVERIFY(!cut.empty());
    QVERIFY(!cut.kept.isEmpty());
    // Каждый ответ инструмента в остатке имеет свой вызов: иначе сервер
    // ответит 400 «tool message without preceding tool_calls».
    QStringList keptCalls;
    for (const QJsonValue &value : cut.kept) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() == QLatin1String("tool"))
            QVERIFY(keptCalls.contains(message.value(QStringLiteral("tool_call_id")).toString()));
        for (const QJsonValue &call : message.value(QStringLiteral("tool_calls")).toArray())
            keptCalls.append(call.toObject().value(QStringLiteral("id")).toString());
    }
    // И наоборот: вызов без своих ответов в остатке не остаётся — вызовов
    // в остатке ровно столько же, сколько ответов.
    int keptToolResults = 0;
    for (const QJsonValue &value : cut.kept)
        if (value.toObject().value(QStringLiteral("role")).toString() == QLatin1String("tool"))
            ++keptToolResults;
    QCOMPARE(keptCalls.size(), keptToolResults);
    QVERIFY(cut.dropped.size() > 0);
    QCOMPARE(cut.kept.size() + cut.dropped.size(), messages.size());
}

void TestContextBudget::dropOldestLeavesShortHistoryAlone()
{
    const QJsonArray messages{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                    {QStringLiteral("content"), QStringLiteral("привет")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), QStringLiteral("здравствуйте")}},
    };
    const ContextBudget::Cut cut = ContextBudget::dropOldest(messages, 100000);
    QVERIFY(cut.empty());
    QVERIFY(cut.kept.isEmpty());
}

void TestContextBudget::dropOldestAlwaysKeepsLastGroup()
{
    // Даже без бюджета остаётся последняя группа: без неё шаг продолжать нечем.
    const QJsonObject call{{QStringLiteral("id"), QStringLiteral("call_1")},
                           {QStringLiteral("function"),
                            QJsonObject{{QStringLiteral("name"), QStringLiteral("read_file")}}}};
    const QJsonArray messages{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                    {QStringLiteral("content"), QString(4000, QLatin1Char('a'))}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), QString()},
                    {QStringLiteral("tool_calls"), QJsonArray{call}}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("tool")},
                    {QStringLiteral("tool_call_id"), QStringLiteral("call_1")},
                    {QStringLiteral("content"), QStringLiteral("ok")}},
    };
    const ContextBudget::Cut cut = ContextBudget::dropOldest(messages, 0);
    QCOMPARE(cut.kept.size(), 2); // вызов и его ответ — одна группа
    QCOMPARE(cut.dropped.size(), 1);
    QCOMPARE(cut.kept.last().toObject().value(QStringLiteral("role")).toString(),
             QStringLiteral("tool"));
}

void TestContextBudget::commandOutputFoldsRepeats()
{
    QStringList lines{QStringLiteral("make: сборка начинается")};
    for (int i = 0; i < 100; ++i)
        lines.append(QStringLiteral("Warning: deprecated API used"));
    const QString compacted = ContextBudget::compactCommandOutput(lines.join(QLatin1Char('\n')));

    // Сотня одинаковых предупреждений — одна строка со счётчиком: именно они
    // и съедали бюджет, ничего не сообщая.
    QCOMPARE(compacted.count(QStringLiteral("deprecated")), 1);
    QVERIFY(compacted.contains(QStringLiteral("та же строка ещё 99 раз")));
    QVERIFY(compacted.contains(QStringLiteral("сборка начинается")));
}

void TestContextBudget::commandOutputFoldsProgress()
{
    QStringList lines;
    for (int i = 0; i <= 100; ++i)
        lines.append(QStringLiteral("Downloading file.tar.gz: %1%").arg(i));
    const QString compacted = ContextBudget::compactCommandOutput(lines.join(QLatin1Char('\n')));

    // Кадры прогресса отличаются только цифрами — остаётся последний (он и есть
    // итог), а не сто строк по строке на кадр.
    QVERIFY(compacted.contains(QStringLiteral("Downloading file.tar.gz: 100%")));
    QVERIFY(!compacted.contains(QStringLiteral("Downloading file.tar.gz: 50%")));
    QVERIFY(compacted.contains(QStringLiteral("обновлений прогресса пропущено")));
}

void TestContextBudget::commandOutputStripsAnsiAndCarriageReturns()
{
    // Цветной вывод и прогресс через \r: в контексте от них остаётся мусор.
    const QString noisy = QStringLiteral("\x1b[32mOK\x1b[0m\nprogress: 10%\rprogress: 100%\n");
    QCOMPARE(ContextBudget::compactCommandOutput(noisy), QStringLiteral("OK\nprogress: 100%\n"));
}

void TestContextBudget::commandOutputCapsLines()
{
    QStringList lines;
    for (int i = 0; i < 1000; ++i) {
        // Буквенные имена, а не номера: цифровые строка свернулись бы как
        // обновления прогресса, и потолок строк было бы не проверить.
        const QString word = QString(QChar(u'a' + i % 26)) + QChar(u'a' + (i / 26) % 26);
        lines.append(QStringLiteral("line %1 ready").arg(word));
    }
    const QString compacted = ContextBudget::compactCommandOutput(lines.join(QLatin1Char('\n')));

    QVERIFY(compacted.contains(QStringLiteral("пропущено строк вывода: 600")));
    // Голова и хвост на месте: ошибка сборки печатается в конце, и её терять
    // нельзя, а начало — это команда и первые ошибки.
    QVERIFY(compacted.startsWith(QStringLiteral("line aa ready")));
    QVERIFY(compacted.endsWith(lines.last()));
    QVERIFY(compacted.split(QLatin1Char('\n')).size() <= 402);
}

// ── ask_user: карточка вопроса, ответ и таймаут ─────────────────────────────
// Контроллер чата проверяется без сети: транспорт подменяется менеджером,
// который на каждый запрос отдаёт заранее заготовленный ответ сервера, а
// тела запросов складывает для сверки. Так проверяются роли карточки
// вопроса, очередь вызовов шага и то, что ответ (или таймаут) уходит модели
// именно tool-сообщением с тем же tool_call_id.

// Ответ подменённого сервера: тело плюс то, чем handleWebReply решает судьбу
// вызова, — код ответа, Content-Type, Location и ошибка сети. Пока здесь было
// одно тело со статусом 200, любая страница приходила «успехом», и правила
// транспорта (шапка, отказ по коду, ручной редирект, потолок тела, обрыв по
// ошибке) проверить было нечем.
struct FakeReplySpec
{
    // Неявный конструктор от строки: ответы чата в тестах остаются одной
    // строкой, а странице достаточно донабрать поля.
    FakeReplySpec(const QString &body = QStringLiteral("{}")) : body(body) {}

    QString body;
    int status = 200;
    QString contentType;
    // Абсолютный адрес следующего хопа (Location). Относительный не нужен:
    // подмена не знает адреса запроса, а resolve проверяется живьём.
    QString redirect;
    QNetworkReply::NetworkError error = QNetworkReply::NoError;
    // Текст ошибки: то, что в настоящем ответе приходит от сервера/DNS.
    QString errorText = QStringLiteral("подмена транспорта: ошибка сети");
    // Ответ, который не завершается никогда: так проверяется таймаут вызова без
    // двадцати секунд ожидания.
    bool hang = false;
    // Куски SSE: тело приходит по readyRead по кусочку, как у настоящего
    // потока. По умолчанию пусто — ответ приходит целиком (как раньше).
    QStringList chunks;
};

class FakeReply : public QNetworkReply
{
public:
    explicit FakeReply(const FakeReplySpec &spec, QObject *parent = nullptr) : QNetworkReply(parent)
    {
        m_body.setData(spec.body.toUtf8());
        m_body.open(QIODevice::ReadOnly);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, spec.status);
        if (!spec.contentType.isEmpty())
            setHeader(QNetworkRequest::ContentTypeHeader, spec.contentType);
        if (!spec.redirect.isEmpty())
            setAttribute(QNetworkRequest::RedirectionTargetAttribute, QUrl(spec.redirect));
        open(QIODevice::ReadOnly);
        // Ошибку ставим после open() и до finished: open() сбрасывает текст
        // ошибки, а handleWebReply читает error() и errorString() уже в
        // обработчике. Текст — отдельно от кода: QNetworkReply::setError в этой
        // версии Qt запоминает код, а строку нет, и errorString() начинает
        // отдавать «Unknown error».
        if (spec.error != QNetworkReply::NoError) {
            setError(spec.error, spec.errorText);
            setErrorString(spec.errorText);
        }
        m_chunks = spec.chunks;
        m_hang = spec.hang;
        // Поток кусками: каждый кусок — отдельный readyRead, как у настоящего
        // SSE. Иначе стриминг было бы нечем проверить. Зависший поток отдаёт
        // куски и не закрывается: так видно текст до конца ответа.
        if (!m_chunks.isEmpty()) {
            QMetaObject::invokeMethod(this, [this] { emitNextChunk(); }, Qt::QueuedConnection);
            return;
        }
        // Зависший ответ: finished не придёт вовсе — вызов закроет таймаут.
        if (m_hang)
            return;
        // finished — отложенно: контроллер успевает подключиться к сигналу.
        QMetaObject::invokeMethod(
            this,
            [this] {
                setFinished(true);
                emit finished();
            },
            Qt::QueuedConnection);
    }

    void abort() override {}
    qint64 bytesAvailable() const override
    {
        if (!m_chunks.isEmpty())
            return m_stream.size() - m_pos + QNetworkReply::bytesAvailable();
        return m_body.bytesAvailable() + QNetworkReply::bytesAvailable();
    }

protected:
    qint64 readData(char *data, qint64 maxSize) override
    {
        if (m_chunks.isEmpty())
            return m_body.read(data, maxSize);
        // Отдаём только то, что уже пришло потоком: иначе readAll вернул бы и
        // будущие куски.
        const qint64 left = m_stream.size() - m_pos;
        const qint64 take = qMin(maxSize, left);
        if (take > 0) {
            memcpy(data, m_stream.constData() + m_pos, size_t(take));
            m_pos += take;
        }
        return take;
    }

private:
    // Следующий кусок потока: дописываем байты и шлём readyRead. Кончились
    // куски — закрываем ответ, как настоящий сервер после [DONE].
    void emitNextChunk()
    {
        if (m_chunkIndex >= m_chunks.size()) {
            if (m_hang)
                return; // поток остаётся открытым: finished не придёт
            setFinished(true);
            emit finished();
            return;
        }
        m_stream += m_chunks.at(m_chunkIndex++).toUtf8();
        emit readyRead();
        QMetaObject::invokeMethod(this, [this] { emitNextChunk(); }, Qt::QueuedConnection);
    }

    QBuffer m_body;
    QStringList m_chunks;
    bool m_hang = false;
    QByteArray m_stream;
    qint64 m_pos = 0;
    int m_chunkIndex = 0;
};

class FakeNetwork : public QNetworkAccessManager
{
public:
    // Ответы сервера по очереди: шаг 1, страница, шаг 2, … Кончились — пустой
    // объект (финального шага в тесте нет).
    QVector<FakeReplySpec> replies;
    QVector<QByteArray> requests;
    // Адреса запросов по порядку: по ним видно, куда именно пошёл web_fetch и
    // какой хоп выбрал редирект (запрос чата при этом нулевой).
    QVector<QUrl> urls;

protected:
    QNetworkReply *createRequest(Operation operation, const QNetworkRequest &request,
                                 QIODevice *outgoingData = nullptr) override
    {
        Q_UNUSED(operation);
        urls.append(request.url());
        requests.append(outgoingData ? outgoingData->readAll() : QByteArray());
        const FakeReplySpec spec = replies.isEmpty() ? FakeReplySpec() : replies.takeFirst();
        return new FakeReply(spec, this);
    }
};

// ── Сетевые инструменты: адрес, HTML, кодировка, Instant Answer ─────────────
// Проверки без сети: транспорт живёт в ChatController, а здесь всё, что решает,
// куда можно ходить и что из ответа увидит модель.
class TestWebTools : public QObject
{
    Q_OBJECT

private slots:
    void checkUrlAllowsOnlyPublicHttp();
    void htmlToTextKeepsTextAndDropsMarkup();
    void decodeEntitiesIsSinglePass();
    void decodeBodyPrefersBomAndMeta();
    void decodeBodyKnowsSingleByteEncodings();
    void formatPageHasHeaderAndClip();
    void formatAnswerExplainsEmptyAnswer();
    void formatAnswerReadsFieldsAndTopics();
    void livePages();
};

void TestWebTools::checkUrlAllowsOnlyPublicHttp()
{
    QVERIFY(WebTools::checkUrl(QStringLiteral("https://doc.qt.io/qt-6/qurl.html")).isEmpty());
    QVERIFY(WebTools::checkUrl(QStringLiteral("http://example.com:80/a?b=1")).isEmpty());
    QVERIFY(WebTools::checkUrl(QStringLiteral("https://example.com./")).isEmpty());

    // Пробел и не-ASCII в пути — обычное дело в том, что приносит модель:
    // адрес не отвергается, а приводится к процентам, и в сеть уходит именно
    // канонический вариант (что проверили — то и отправили).
    QString normalized;
    QVERIFY2(WebTools::checkUrl(QStringLiteral("https://ru.wikipedia.org/wiki/Qt (framework)"),
                                &normalized)
                 .isEmpty(),
             qPrintable(normalized));
    QCOMPARE(normalized, QStringLiteral("https://ru.wikipedia.org/wiki/Qt%20(framework)"));
    QVERIFY(WebTools::checkUrl(QStringLiteral("https://example.com/путь?q=привет"), &normalized)
                .isEmpty());
    QVERIFY2(!normalized.contains(QLatin1Char(' ')), qPrintable(normalized));
    // Фрагмент на сервер не уходит — и в каноническом адресе его нет.
    QVERIFY(WebTools::checkUrl(QStringLiteral("https://example.com/a#top"), &normalized).isEmpty());
    QCOMPARE(normalized, QStringLiteral("https://example.com/a"));
    // Терпимый разбор проверки не смягчает: логин, порт и localhost — отказ.
    QVERIFY(!WebTools::checkUrl(QStringLiteral("https://user:pass@example.com/a b")).isEmpty());
    QVERIFY(!WebTools::checkUrl(QStringLiteral("http://example.com:22/a b")).isEmpty());
    QVERIFY(!WebTools::checkUrl(QStringLiteral("http://localhost/a b")).isEmpty());

    // Не http(s): ftp, file и имя без схемы — отказ, а не «починю как получится».
    for (const QString &bad :
         {QStringLiteral("file:///etc/passwd"), QStringLiteral("ftp://example.com/x"),
          QStringLiteral("example.com/page")}) {
        QVERIFY2(!WebTools::checkUrl(bad).isEmpty(), qPrintable(bad));
    }
    // Локальные и приватные адреса: IDE не должна ходить ни в localhost, ни в
    // облачные метаданные, ни в домашнюю сеть.
    for (const QString &bad :
         {QStringLiteral("http://localhost:8080/"), QStringLiteral("http://sub.localhost/"),
          QStringLiteral("http://127.0.0.1/"), QStringLiteral("http://[::1]/"),
          QStringLiteral("http://10.1.2.3/"), QStringLiteral("http://192.168.1.1/"),
          QStringLiteral("http://169.254.169.254/latest/meta-data/")}) {
        QVERIFY2(!WebTools::checkUrl(bad).isEmpty(), qPrintable(bad));
    }
    // Логин в URL — это пароль в открытом виде, нестандартный порт — обход
    // «только веб».
    QVERIFY(!WebTools::checkUrl(QStringLiteral("https://user:pass@example.com/")).isEmpty());
    QVERIFY(!WebTools::checkUrl(QStringLiteral("http://example.com:22/")).isEmpty());

    // Хвостовая точка — тот же хост: «localhost.» остаётся loopback.
    QVERIFY(WebTools::isLocalHost(QStringLiteral("LOCALHOST.")));
    QVERIFY(!WebTools::isLocalHost(QStringLiteral("example.com")));
}

void TestWebTools::htmlToTextKeepsTextAndDropsMarkup()
{
    const QString html = QStringLiteral(
        "<!doctype html><html><head><title>Страница</title><style>.a{color:red}</style></head>"
        "<body><h1>Заголовок</h1><p>Первый   абзац &amp; <b>жирный</b>.</p>"
        "<script>var x = '<p>не текст</p>';</script><p>Второй</p></body></html>");
    const QString text = WebTools::htmlToText(html);
    QVERIFY(text.contains(QStringLiteral("Заголовок")));
    QVERIFY2(text.contains(QStringLiteral("Первый абзац & жирный.")), qPrintable(text));
    QVERIFY(text.contains(QStringLiteral("Второй")));
    // Скрипты, стили и <head> — не текст страницы.
    QVERIFY(!text.contains(QStringLiteral("var x")));
    QVERIFY(!text.contains(QStringLiteral("color:red")));
    QVERIFY(!text.contains(QStringLiteral("<p>")));
    // Блочные теги — границы абзацев, а не одна склеенная строка.
    QVERIFY(text.contains(QStringLiteral("Заголовок\n")));
}

void TestWebTools::decodeEntitiesIsSinglePass()
{
    // «&amp;lt;» — это «&lt;», как его увидел автор страницы, а не «<».
    QCOMPARE(WebTools::decodeEntities(QStringLiteral("&amp;lt; &quot;x&quot;")),
             QStringLiteral("&lt; \"x\""));
    QCOMPARE(WebTools::decodeEntities(QStringLiteral("&#39;&#x41;&#1055;")), QStringLiteral("'AП"));
    // Неизвестное имя остаётся как есть: пусть модель увидит странность.
    QCOMPARE(WebTools::decodeEntities(QStringLiteral("&unknown;")), QStringLiteral("&unknown;"));
}

void TestWebTools::decodeBodyPrefersBomAndMeta()
{
    // BOM важнее заголовка: сервер с charset=iso-8859-1 отдал UTF-8.
    const QByteArray bom = QByteArrayLiteral("\xEF\xBB\xBF") + QStringLiteral("Привет").toUtf8();
    QCOMPARE(WebTools::decodeBody(bom, QStringLiteral("text/html; charset=iso-8859-1")),
             QStringLiteral("Привет"));
    // Без BOM и без заголовка кодировка берётся из <meta charset>.
    const QByteArray meta = QStringLiteral("<meta charset=\"utf-8\"><p>тест</p>").toUtf8();
    QCOMPARE(WebTools::decodeBody(meta, QString()),
             QStringLiteral("<meta charset=\"utf-8\"><p>тест</p>"));
}

// Однобайтовые кодировки, которых нет в QStringConverter: живой повод —
// lib.ru отдаёт koi8-r, и без таблицы кириллица приходила бы символами-
// заменителями (до правки — 4746 замен на 7764 символа, 61% текста).
void TestWebTools::decodeBodyKnowsSingleByteEncodings()
{
    // «Привет, мир» в cp1251 и «Привет» в koi8-r — байты известны.
    const QByteArray cp1251 = QByteArray::fromHex("cff0e8e2e5f22c20ece8f0");
    QCOMPARE(WebTools::decodeBody(cp1251, QStringLiteral("text/html; charset=windows-1251")),
             QStringLiteral("Привет, мир"));
    const QByteArray koi8r = QByteArray::fromHex("f0d2c9d7c5d4");
    QCOMPARE(WebTools::decodeBody(koi8r, QStringLiteral("text/html; charset=koi8-r")),
             QStringLiteral("Привет"));
    // Имена у одной кодировки разные, а <meta> без заголовка тоже работает.
    QCOMPARE(WebTools::decodeBody(cp1251, QStringLiteral("text/html; charset=CP1251")),
             QStringLiteral("Привет, мир"));
    const QByteArray meta = QByteArrayLiteral("<meta charset=windows-1251>") + cp1251;
    QVERIFY(WebTools::decodeBody(meta, QString()).contains(QStringLiteral("Привет")));
    // Незнакомая кодировка остаётся UTF-8 с заменителями, но текст не теряется.
    QVERIFY(!WebTools::decodeBody(cp1251, QStringLiteral("text/html; charset=x-nope")).isEmpty());
}

void TestWebTools::formatPageHasHeaderAndClip()
{
    const QString body(WebTools::kFetchTextLimit * 2, QLatin1Char('x'));
    const QString page = WebTools::formatPage(QUrl(QStringLiteral("https://example.com/a")), 200,
                                              QStringLiteral("text/html"), 2048, false, body);
    QVERIFY(page.startsWith(QStringLiteral("url: https://example.com/a")));
    QVERIFY(page.contains(QStringLiteral("http: 200")));
    QVERIFY(page.contains(QStringLiteral("тип: text/html")));
    QVERIFY(page.contains(QStringLiteral("2.0 КБ")));
    QVERIFY(page.contains(QStringLiteral("ответ обрезан")));
    QVERIFY(page.size() < body.size());

    // Пустая страница — честный текст, а не пустота: модель должна понять, что
    // содержимого там нет, и не гадать по обрывку.
    const QString empty = WebTools::formatPage(QUrl(QStringLiteral("https://example.com/b")), 200,
                                               QString(), 0, true, QString());
    QVERIFY(empty.contains(QStringLiteral("пустой текст")));
    QVERIFY(empty.contains(QStringLiteral("тело обрезано")));
}

void TestWebTools::formatAnswerExplainsEmptyAnswer()
{
    const QString answer = WebTools::formatAnswer(QStringLiteral("qt6"), QJsonObject());
    QVERIFY(answer.contains(QStringLiteral("мгновенного ответа нет")));
    // Иначе модель решит, что страниц в интернете не существует.
    QVERIFY(answer.contains(QStringLiteral("web_fetch")));
}

void TestWebTools::formatAnswerReadsFieldsAndTopics()
{
    const QJsonObject flat{
        {QStringLiteral("Text"), QStringLiteral("Qt Creator")},
        {QStringLiteral("FirstURL"), QStringLiteral("https://ru.wikipedia.org/wiki/Qt_Creator")}};
    // Вторая форма RelatedTopics — группа с вложенным Topics.
    const QJsonObject nested{{QStringLiteral("Text"), QStringLiteral("QML")},
                             {QStringLiteral("FirstURL"), QStringLiteral("https://doc.qt.io/qml")}};
    const QJsonObject group{{QStringLiteral("Topics"), QJsonArray{nested}}};

    const QJsonObject root{
        {QStringLiteral("Heading"), QStringLiteral("Qt")},
        {QStringLiteral("AbstractText"), QStringLiteral("Кроссплатформенный фреймворк.")},
        {QStringLiteral("AbstractURL"), QStringLiteral("https://ru.wikipedia.org/wiki/Qt")},
        {QStringLiteral("RelatedTopics"), QJsonArray{flat, group}}};
    const QString text = WebTools::formatAnswer(QStringLiteral("qt"), root);
    QVERIFY(text.contains(QStringLiteral("тема: Qt")));
    QVERIFY(text.contains(QStringLiteral("кратко: Кроссплатформенный фреймворк.")));
    QVERIFY(text.contains(QStringLiteral("источник: https://ru.wikipedia.org/wiki/Qt")));
    QVERIFY(text.contains(QStringLiteral("Qt Creator")));
    QVERIFY(text.contains(QStringLiteral("QML — https://doc.qt.io/qml")));
}

// Живая страница: тело, тип и то, что видно только в заголовках ответа.
// Заглушка про это не расскажет: gzip ставит HTTP-слой Qt, а кодировку
// задаёт сервер, а не <meta> в файле.
namespace {
struct LivePage
{
    QByteArray body;
    QString contentType;
    QByteArray encoding;  // Content-Encoding ответа
    qint64 declared = -1; // Content-Length: сколько байт шло по проводу
    int status = 0;
    qint64 ms = 0; // сколько занял запрос: бюджет хода считается этой цифрой
    QString error;
};

LivePage fetchLive(const QString &address)
{
    LivePage page;
    QNetworkAccessManager network;
    QNetworkRequest request{QUrl(address)};
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("chui_iDE/1.0 (+agent web tools)"));
    request.setRawHeader("Accept", "text/html,application/json;q=0.9,text/plain;q=0.8,*/*;q=0.5");
    QElapsedTimer clock;
    clock.start();
    QNetworkReply *reply = network.get(request);
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(WebTools::kFetchTimeoutMs);
    loop.exec();
    page.ms = clock.elapsed();
    page.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    page.contentType = reply->header(QNetworkRequest::ContentTypeHeader).toString();
    page.encoding = reply->rawHeader("Content-Encoding");
    page.declared = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
    if (reply->error() != QNetworkReply::NoError)
        page.error = reply->errorString();
    page.body = reply->readAll();
    reply->deleteLater();
    return page;
}
} // namespace

// Живой прогон сети: без CHUI_WEB_LIVE=1 проверок нет — ctest не должен
// ходить в интернет по умолчанию. Печатает факты (сжатие, кодировка,
// сколько текста в простыне), а утверждает только то, что ломаться не должно.
void TestWebTools::livePages()
{
    if (!qEnvironmentVariableIsSet("CHUI_WEB_LIVE"))
        QSKIP("живой прогон выключен: нужен CHUI_WEB_LIVE=1");

    // 1. Сжатие. Qt сам просит gzip и, если распаковывает, тело больше
    // Content-Length — именно это и проверяется: если распаковки нет, модель
    // получит бинарь вместо текста.
    const LivePage plain = fetchLive(QStringLiteral("https://example.com/"));
    QVERIFY2(plain.error.isEmpty(), qPrintable(plain.error));
    QCOMPARE(plain.status, 200);
    const QString example = WebTools::pageText(plain.body, plain.contentType);
    qInfo("[INFO] WEB live=example.com encoding=%s declared=%lld body=%d text=%d ms=%lld",
          plain.encoding.constData(), plain.declared, int(plain.body.size()), int(example.size()),
          qint64(plain.ms));
    // Текст, а не вёрстка и не бинарь: содержимое example.com менялось
    // (было «Example Domain», стало «This domain is for use in documentation
    // examples…»), поэтому проверка — про форму, а не про слова.
    QVERIFY2(example.size() > 50, qPrintable(example.left(200)));
    QVERIFY(!example.contains(QLatin1Char('<')));
    QVERIFY(!example.contains(QChar(0xFFFD)));

    // 2. Кодировка из заголовка сервера: lib.ru отдаёт koi8-r без <meta>.
    // До таблицы в WebTools из 7764 символов текста 4746 были заменителями
    // (61%) — теперь кириллица читается. Проверка ровно в этом: нуль замен.
    const LivePage legacy = fetchLive(QStringLiteral("http://www.lib.ru/"));
    if (legacy.error.isEmpty()) {
        const QString legacyText = WebTools::pageText(legacy.body, legacy.contentType);
        const int replaced = legacyText.count(QChar(0xFFFD));
        qInfo("[INFO] WEB live=lib.ru тип=%s text=%d замен=%d", qPrintable(legacy.contentType),
              int(legacyText.size()), replaced);
        QVERIFY(!legacyText.isEmpty());
        QCOMPARE(replaced, 0);
    } else {
        qInfo("[INFO] WEB live=lib.ru недоступен: %s", qPrintable(legacy.error));
    }

    // 3. Страница-простыня: HTML много, текста мало — проверяем, что модель
    // получит осмысленный остаток, а не вёрстку.
    const LivePage heavy = fetchLive(QStringLiteral("https://react.dev/"));
    if (heavy.error.isEmpty()) {
        const QString text = WebTools::pageText(heavy.body, heavy.contentType);
        const QString clipped =
            WebTools::formatPage(QUrl(QStringLiteral("https://react.dev/")), heavy.status,
                                 heavy.contentType, heavy.body.size(), false, text);
        qInfo("[INFO] WEB live=react.dev body=%d text=%d вывод=%d ms=%lld", int(heavy.body.size()),
              int(text.size()), int(clipped.size()), qint64(heavy.ms));
        QVERIFY(!text.isEmpty());
        // Бюджет хода 45 с. Утверждение слабое намеренно: сеть в среде
        // быстрая, и «успели за 20 с» не значит «успеем на медленном канале»,
        // зато видно цифру, а не ощущение.
        QVERIFY(heavy.ms < WebTools::kFetchTimeoutMs);
        // Тегов вёрстки нет, но «</div>» в тексте бывает законно: на react.dev
        // это примеры кода, раскодированные из &lt;/div&gt;. Поэтому утверждение
        // — про шапку и потолок, а не про угловые скобки.
        QVERIFY(clipped.contains(QStringLiteral("url: https://react.dev/")));
        // Шапка не должна съедать потолок: текст — по kFetchTextLimit.
        QVERIFY(clipped.size() <= WebTools::kFetchTextLimit + 400);
    } else {
        qInfo("[INFO] WEB live=react.dev недоступен: %s", qPrintable(heavy.error));
    }

    // 4. Большая страница: тело режется на 512 КБ в ChatController, но время
    // до последнего байта — именно оно решает, хватает ли бюджета хода.
    const LivePage big = fetchLive(QStringLiteral("https://www.kp.ru/"));
    qInfo("[INFO] WEB live=kp.ru body=%d ms=%lld ошибка=%s", int(big.body.size()), qint64(big.ms),
          big.error.isEmpty() ? "нет" : qPrintable(big.error));
    if (big.error.isEmpty())
        QVERIFY(big.ms < WebTools::kFetchTimeoutMs);
}

// Цена схемы инструментов: она едет в каждом запросе шагового цикла, поэтому
// её размер — предмет замера, а не вкуса (см. TASKS.md). Правила (диапазоны
// чтения, base_sha1, edit_file против write_file) держатся одним блоком в
// system, а в описаниях инструментов остаётся назначение одной строкой.
namespace {
int schemaTokens(const QJsonArray &schema)
{
    return ChatUsage::estimateTokens(
        QString::fromUtf8(QJsonDocument(schema).toJson(QJsonDocument::Compact)));
}

QStringList toolNames(const QJsonArray &schema)
{
    QStringList names;
    for (const QJsonValue &value : schema)
        names.append(value.toObject()
                         .value(QStringLiteral("function"))
                         .toObject()
                         .value(QStringLiteral("name"))
                         .toString());
    return names;
}

} // namespace

class TestToolSchema : public QObject
{
    Q_OBJECT

private slots:
    void accessGatesWriteTools();
    void everyToolHasNameArgsAndOneLine();
    void schemaAndRulesFitBudget();
    void scopeDropsUnneededTools();
};

void TestToolSchema::accessGatesWriteTools()
{
    const QStringList full = toolNames(ToolSchema::definitions(QStringLiteral("full")));
    const QStringList ask = toolNames(ToolSchema::definitions(QStringLiteral("ask")));
    // Чтение и вопрос — при любом доступе; правка и запуск команд — только полные.
    // find_references, call_hierarchy и diagnostics здесь же: первые два только
    // спрашивают сервер и читают строки, третий читает уже пришедшую модель.
    for (const QString &name :
         {QStringLiteral("list_dir"), QStringLiteral("read_file"), QStringLiteral("file_skeleton"),
          QStringLiteral("search_text"), QStringLiteral("read_files"),
          QStringLiteral("find_references"), QStringLiteral("call_hierarchy"),
          QStringLiteral("diagnostics"), QStringLiteral("test_command"), QStringLiteral("git_diff"),
          QStringLiteral("ask_user")}) {
        QVERIFY2(full.contains(name), qPrintable(name));
        QVERIFY2(ask.contains(name), qPrintable(name));
    }
    // Сеть — тоже только при полном доступе: вопрос и адрес уходят наружу.
    for (const QString &name :
         {QStringLiteral("edit_file"), QStringLiteral("write_file"), QStringLiteral("delete_file"),
          QStringLiteral("move_file"), QStringLiteral("run_command"), QStringLiteral("code_action"),
          QStringLiteral("web_fetch"), QStringLiteral("web_answer")}) {
        QVERIFY2(full.contains(name), qPrintable(name));
        QVERIFY2(!ask.contains(name), qPrintable(name));
    }
}

// Правила держатся одним блоком в system: в схеме остаются имена и аргументы,
// поэтому описание каждого инструмента — одна короткая строка.
void TestToolSchema::everyToolHasNameArgsAndOneLine()
{
    for (const QString &access : {QStringLiteral("full"), QStringLiteral("ask")}) {
        const QJsonArray schema = ToolSchema::definitions(access);
        QVERIFY(!schema.isEmpty());
        for (const QJsonValue &value : schema) {
            const QJsonObject entry = value.toObject();
            const QJsonObject function = entry.value(QStringLiteral("function")).toObject();
            const QString name = function.value(QStringLiteral("name")).toString();
            const QString description = function.value(QStringLiteral("description")).toString();
            QVERIFY2(!name.isEmpty(), "у инструмента нет имени");
            QVERIFY2(!description.isEmpty(), qPrintable(name));
            QVERIFY2(description.size() <= 110,
                     qPrintable(QStringLiteral("%1: описание %2 символов — это уже правило, "
                                               "ему место в ToolSchema::rules()")
                                    .arg(name)
                                    .arg(description.size())));
            // Аргументы: описан каждый и требуется только описанный.
            const QJsonObject parameters = function.value(QStringLiteral("parameters")).toObject();
            QCOMPARE(parameters.value(QStringLiteral("type")).toString(), QStringLiteral("object"));
            const QJsonObject properties =
                parameters.value(QStringLiteral("properties")).toObject();
            const QJsonArray required = parameters.value(QStringLiteral("required")).toArray();
            for (const QJsonValue &argument : required)
                QVERIFY2(properties.contains(argument.toString()), qPrintable(name));
        }
    }
}

// Потолки из замера: 17 инструментов — схема 1556, правила 329, вместе 1885.
// Последнее поднятие — code_action (семнадцатый: быстрые правки к диагностике
// силами сервера, без угадывания по тексту ошибки); до него было
// 1428 + 329 = 1757 на шестнадцати (rename_symbol).
// Прежняя история: схема 13 инструментов — 1132 токена, правила — 257
// (оценка откалибрована по cl100k/o200k — см. ChatUsage.cpp). Правила едут
// в system на каждом шаге цикла, поэтому их цена и мерится отдельно.
// Запас у потолков небольшой намеренно: рост описаний — повод пересмотреть
// текст, а не повод поднять цифру в тесте. Поднятия: два сетевых инструмента
// (web_fetch/web_answer), затем find_references (четырнадцатый инструмент:
// позиция спрашивается у сервера, а не по тексту) и diagnostics (пятнадцатый:
// срез готовой модели плюс одно предложение правила про «после правки сначала
// диагностика») — у остальных описания не выросли. Дальше то же правило назвало
// и test_command (329 → 334): диагностика без теста оставляла «готово»
// непроверенным. find_symbol (девятнадцатый) уместился без поднятия потолка:
// описания соседних инструментов сжаты на ту же величину (1658 → 1649).
// Последнее поднятие (1649 + 334 → 1696 + 371) — адрес правки символом и
// номерами строк: четыре свойства и одно правило про выбор адреса. Фильтр
// test_command (suite + function) уместился без поднятия: два свойства схемы
// окупились хвостом «проекта» у pathProperty и тройкой описаний (1696 → 1675).
// Поднятие до 1797 + 405 = 2202 — delete_file и move_file (пятнадцатый и
// шестнадцатый в схеме: файл убрать и перенести было нечем — только
// run_command, которого в режиме «Спрашивать» нет вовсе) плюс одна фраза
// правила про них. Описания короткие намеренно, но откат назван в обоих: это
// не подробность, а то, ради чего модель их и выберет.
void TestToolSchema::schemaAndRulesFitBudget()
{
    const QJsonArray full = ToolSchema::definitions(QStringLiteral("full"));
    const QString rules = ToolSchema::rules(QStringLiteral("full"));
    const int tokens = schemaTokens(full);
    const int ruleTokens = ChatUsage::estimateTokens(rules);
    qInfo("[INFO] SCHEMA tools=%d tokens≈%d rules≈%d together≈%d", int(full.size()), tokens,
          ruleTokens, tokens + ruleTokens);
    // Число инструментов проверяется отдельно от суммы токенов: потолок ловит
    // рост описаний, но молча пропускает исчезнувший или добавленный инструмент,
    // если соседние описания сжались на ту же цену. Цифра здесь — утверждение
    // о схеме, а не замер (замер печатает qInfo выше).
    QCOMPARE(full.size(), 21);
    QVERIFY(!rules.isEmpty());
    QVERIFY(tokens > 0);
    // Цифры — замер по 21 инструменту: 1797 + 405 = 2202. Прошлое поднятие —
    // структурная адресация правки (symbol/body, start_line/end_line): это
    // новое умение, а не расписанное описание, и оно убирает из шага агента
    // копирование find целиком. Новые два инструмента — тоже умение (файл
    // убрать и перенести), и цена у них честная: два имени, три свойства и одна
    // фраза правила.
    QVERIFY2(tokens <= 1800, qPrintable(QStringLiteral("схема %1 токенов").arg(tokens)));
    QVERIFY2(ruleTokens <= 410, qPrintable(QStringLiteral("правила %1 токенов").arg(ruleTokens)));
    QVERIFY2(tokens + ruleTokens <= 2210,
             qPrintable(QStringLiteral("вместе %1 токенов").arg(tokens + ruleTokens)));

    // Доступ без правки — схема короче: описаний записи в ней нет.
    const int askTokens = schemaTokens(ToolSchema::definitions(QStringLiteral("ask")));
    QVERIFY(askTokens < tokens);
    QVERIFY(!ToolSchema::rules(QStringLiteral("ask")).isEmpty());

    // Режим подтверждения объявляет ту же схему, что полный доступ: разрешение
    // на вызов спрашивает контроллер, а не схема (TASKS.md, P2.6). Правила у
    // него длиннее ровно на одну фразу — про паузу и отказ.
    QCOMPARE(toolNames(ToolSchema::definitions(QStringLiteral("confirm"))), toolNames(full));
    const QString confirmRules = ToolSchema::rules(QStringLiteral("confirm"));
    QVERIFY2(confirmRules.contains(QStringLiteral("подтверждени")), qPrintable(confirmRules));
    QVERIFY(!ToolSchema::rules(QStringLiteral("full")).contains(QStringLiteral("подтверждени")));
}

// Род задачи, названный человеком командой композера, режет и схему, и правила:
// /explain и /review не правят файлы, /plan не запускает команд, /tests не ходит
// в сеть. Без команды (или с чужой) схема полная: род задачи не угадывается по
// тексту запроса — неполная схема на неверной догадке дороже экономии.
void TestToolSchema::scopeDropsUnneededTools()
{
    const QJsonArray full = ToolSchema::definitions(QStringLiteral("full"));
    const int fullTokens = schemaTokens(full);
    const QStringList fullNames = toolNames(full);
    // Команды нет или она не из списка композера — ровно та же схема.
    QCOMPARE(toolNames(ToolSchema::definitions(QStringLiteral("full"))), fullNames);
    QCOMPARE(toolNames(ToolSchema::definitions(QStringLiteral("full"), QStringLiteral("/nope"))),
             fullNames);
    QCOMPARE(ToolSchema::rules(QStringLiteral("full"), QStringLiteral("/nope")),
             ToolSchema::rules(QStringLiteral("full")));

    // Чтение, символы, вопрос и сеть остаются: объяснение их не меняет.
    const QStringList readTools = {
        QStringLiteral("list_dir"),      QStringLiteral("read_file"),
        QStringLiteral("file_skeleton"), QStringLiteral("search_text"),
        QStringLiteral("read_files"),    QStringLiteral("find_references"),
        QStringLiteral("find_symbol"),   QStringLiteral("call_hierarchy"),
        QStringLiteral("diagnostics"),   QStringLiteral("ask_user"),
        QStringLiteral("web_fetch"),     QStringLiteral("web_answer")};
    // Запись, команды и дифф — в этих родах задачи не нужны.
    const QStringList writeTools = {QStringLiteral("edit_file"),     QStringLiteral("write_file"),
                                    QStringLiteral("delete_file"),   QStringLiteral("move_file"),
                                    QStringLiteral("rename_symbol"), QStringLiteral("code_action"),
                                    QStringLiteral("run_command"),   QStringLiteral("test_command"),
                                    QStringLiteral("git_diff")};
    for (const QString &scope :
         {QStringLiteral("/explain"), QStringLiteral("/review"), QStringLiteral("/plan")}) {
        const QJsonArray schema = ToolSchema::definitions(QStringLiteral("full"), scope);
        const QStringList names = toolNames(schema);
        // Ровно двенадцать: подмножество проверяется списком имён ниже, а число
        // ловит то, чего в списках нет, — новый инструмент, забывший про род
        // задачи и потому попавший в /explain.
        QCOMPARE(names.size(), 12);
        for (const QString &name : readTools)
            QVERIFY2(names.contains(name), qPrintable(scope + QLatin1Char(' ') + name));
        for (const QString &name : writeTools)
            QVERIFY2(!names.contains(name), qPrintable(scope + QLatin1Char(' ') + name));
        const int tokens = schemaTokens(schema);
        QVERIFY2(tokens < fullTokens, qPrintable(scope));
        // Той же линейкой, что и весь бюджет (ChatUsage): выигрыш виден цифрой.
        qInfo("[INFO] SCHEMA scope=%s tools=%d tokens≈%d full≈%d win≈%d", qUtf8Printable(scope),
              int(schema.size()), tokens, fullTokens, fullTokens - tokens);
        // Правила режутся тем же родом задачи: про edit_file и сеть там нечего
        // повторять на каждом шаге.
        const QString scopedRules = ToolSchema::rules(QStringLiteral("full"), scope);
        QVERIFY(ChatUsage::estimateTokens(scopedRules) <
                ChatUsage::estimateTokens(ToolSchema::rules(QStringLiteral("full"))));
    }

    // /tests — другое подмножество: тесты пишутся по коду проекта, поэтому
    // запись, команды и правка остаются, а сеть уходит.
    const QJsonArray tests =
        ToolSchema::definitions(QStringLiteral("full"), QStringLiteral("/tests"));
    const QStringList testsNames = toolNames(tests);
    for (const QString &name : {QStringLiteral("edit_file"), QStringLiteral("test_command"),
                                QStringLiteral("run_command"), QStringLiteral("code_action")})
        QVERIFY2(testsNames.contains(name), qPrintable(name));
    for (const QString &name : {QStringLiteral("web_fetch"), QStringLiteral("web_answer")})
        QVERIFY2(!testsNames.contains(name), qPrintable(name));

    // /fix — весь набор: и чтение, и правка, и сеть, и правила целиком.
    QCOMPARE(toolNames(ToolSchema::definitions(QStringLiteral("full"), QStringLiteral("/fix"))),
             fullNames);
    QCOMPARE(ToolSchema::rules(QStringLiteral("full"), QStringLiteral("/fix")),
             ToolSchema::rules(QStringLiteral("full")));
}

namespace {
// Ответ сервера: текст и/или вызовы инструментов.
QString chatReply(const QString &content, const QJsonArray &calls = QJsonArray())
{
    QJsonObject message{{QStringLiteral("role"), QStringLiteral("assistant")},
                        {QStringLiteral("content"), content}};
    if (!calls.isEmpty())
        message.insert(QStringLiteral("tool_calls"), calls);
    const QJsonObject root{
        {QStringLiteral("choices"), QJsonArray{QJsonObject{{QStringLiteral("message"), message}}}},
        {QStringLiteral("usage"), QJsonObject{{QStringLiteral("prompt_tokens"), 100},
                                              {QStringLiteral("completion_tokens"), 10}}}};
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
}

QJsonObject toolCall(const QString &id, const QString &name, const QJsonObject &arguments)
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"), QJsonObject{{QStringLiteral("name"), name},
                                                 {QStringLiteral("arguments"),
                                                  QString::fromUtf8(QJsonDocument(arguments).toJson(
                                                      QJsonDocument::Compact))}}}};
}

// Вызов ask_user в том виде, в каком его присылает модель.
QJsonObject askUserCall(const QString &question, const QStringList &options,
                        const QString &id = QStringLiteral("call_ask"))
{
    QJsonArray list;
    for (const QString &option : options)
        list.append(option);
    return toolCall(
        id, QStringLiteral("ask_user"),
        QJsonObject{{QStringLiteral("question"), question}, {QStringLiteral("options"), list}});
}

// Обвязка: свой корень «проекта», свой ai.ini (боевой ~/.config не трогаем)
// и подменённый транспорт.
struct ChatFixture
{
    QTemporaryDir project;
    QTemporaryDir config;
    FakeNetwork network;
    std::unique_ptr<ChatController> chat;

    // contextTokens — окно модели в токенах (CHUI_AI_CONTEXT_TOKENS): маленькое
    // окно позволяет проверить автосжатие на нескольких сообщениях.
    // fetchTimeoutSeconds — таймаут сети (CHUI_AI_FETCH_TIMEOUT): без него тест
    // таймаута шёл бы настоящие двадцать секунд. webCalls — бюджет сети на ход
    // (CHUI_AI_WEB_CALLS), webSeconds — тот же бюджет в секундах
    // (CHUI_AI_WEB_SECONDS).
    explicit ChatFixture(const QByteArray &promptTimeoutSeconds = QByteArray(),
                         const QByteArray &contextTokens = QByteArray(),
                         const QByteArray &fetchTimeoutSeconds = QByteArray(),
                         const QByteArray &webCalls = QByteArray(),
                         const QByteArray &webSeconds = QByteArray())
    {
        qputenv("CHUI_AI_INI", QFile::encodeName(config.filePath(QStringLiteral("ai.ini"))));
        // Окружение не должно подсовывать ключ и базу помимо теста.
        qunsetenv("DEEPSEEK_API_KEY");
        qunsetenv("CHUI_AI_API_KEY");
        qunsetenv("OPENAI_API_KEY");
        qunsetenv("CHUI_AI_BASE_URL");
        if (promptTimeoutSeconds.isNull())
            qunsetenv("CHUI_AI_PROMPT_TIMEOUT");
        else
            qputenv("CHUI_AI_PROMPT_TIMEOUT", promptTimeoutSeconds);
        // Окно модели — из окружения, иначе осталось бы от предыдущего теста.
        if (contextTokens.isNull())
            qunsetenv("CHUI_AI_CONTEXT_TOKENS");
        else
            qputenv("CHUI_AI_CONTEXT_TOKENS", contextTokens);
        // Сеть: таймаут вызова и бюджет вызовов на ход — тоже из окружения.
        if (fetchTimeoutSeconds.isNull())
            qunsetenv("CHUI_AI_FETCH_TIMEOUT");
        else
            qputenv("CHUI_AI_FETCH_TIMEOUT", fetchTimeoutSeconds);
        if (webCalls.isNull())
            qunsetenv("CHUI_AI_WEB_CALLS");
        else
            qputenv("CHUI_AI_WEB_CALLS", webCalls);
        if (webSeconds.isNull())
            qunsetenv("CHUI_AI_WEB_SECONDS");
        else
            qputenv("CHUI_AI_WEB_SECONDS", webSeconds);

        chat = std::make_unique<ChatController>();
        chat->setTransport(&network);
        chat->applySettings(QStringLiteral("test-key"), QStringLiteral("http://127.0.0.1:9"),
                            QStringLiteral("test-model"), 0, -1);
        chat->setMode(QStringLiteral("agent"));
        chat->setAccess(QStringLiteral("full"));
        chat->setProjectRoot(project.path());
    }

    // Последняя карточка вопроса: в ленте их бывает несколько (ход за ходом).
    int promptRow() const
    {
        for (int row = chat->rowCount() - 1; row >= 0; --row) {
            if (chat->data(chat->index(row), ChatController::KindRole).toString() ==
                QLatin1String("prompt"))
                return row;
        }
        return -1;
    }

    QVariant role(int row, int role) const { return chat->data(chat->index(row), role); }

    QJsonObject lastRequest() const
    {
        return network.requests.isEmpty()
                   ? QJsonObject()
                   : QJsonDocument::fromJson(network.requests.last()).object();
    }

    // Сообщения истории последнего запроса — по ним видно, что ушло модели.
    QJsonArray lastMessages() const
    {
        return lastRequest().value(QStringLiteral("messages")).toArray();
    }
};

// Сообщение с ролью role и заданным полем: tool_call_id для tool, иначе content.
QJsonObject findMessage(const QJsonArray &messages, const QString &role, const QString &id)
{
    for (const QJsonValue &value : messages) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() != role)
            continue;
        if (id.isEmpty() || message.value(QStringLiteral("tool_call_id")).toString() == id)
            return message;
    }
    return {};
}

// Последняя карточка инструмента в ленте: имя, ok и текст — то, что увидели и
// человек, и модель.
int lastToolRow(const ChatController &chat)
{
    for (int row = chat.rowCount() - 1; row >= 0; --row) {
        if (chat.data(chat.index(row), ChatController::KindRole).toString() ==
            QLatin1String("tool"))
            return row;
    }
    return -1;
}

// Последняя карточка вопроса: живая модель может переспросить, и ответить за
// человека должен прогон, а не человек.
int promptRowOf(const ChatController &chat)
{
    for (int row = chat.rowCount() - 1; row >= 0; --row) {
        if (chat.data(chat.index(row), ChatController::KindRole).toString() ==
            QLatin1String("prompt"))
            return row;
    }
    return -1;
}

// Настройки живого прогона: сначала окружение (DEEPSEEK_API_KEY /
// CHUI_AI_API_KEY), потом боевой ai.ini приложения. Путь конфига QStandardPaths
// строит по имени приложения и организации, а тест называется иначе — на время
// чтения имя подменяется, иначе ключ искали бы в ~/.config/.../chui_ide_tests.
AiSettings liveAiSettings()
{
    const AiSettings fromEnv = AiSettings::fromEnvironment();
    if (!fromEnv.apiKey.isEmpty())
        return fromEnv;

    const QByteArray savedIni = qgetenv("CHUI_AI_INI");
    qunsetenv("CHUI_AI_INI");
    const QString appName = QCoreApplication::applicationName();
    const QString orgName = QCoreApplication::organizationName();
    QCoreApplication::setApplicationName(QStringLiteral("chui_iDE"));
    QCoreApplication::setOrganizationName(QStringLiteral("Saintdizen"));
    const AiSettings settings = AiSettings::load();
    QCoreApplication::setApplicationName(appName);
    QCoreApplication::setOrganizationName(orgName);
    if (savedIni.isEmpty())
        qunsetenv("CHUI_AI_INI");
    else
        qputenv("CHUI_AI_INI", savedIni);
    return settings;
}

// Живой прогон модели — как у LSP и сети: без CHUI_AI_LIVE=1 проверок нет,
// и обычный ctest не зависит ни от сети, ни от ключа.
QString liveAiSkipReason()
{
    if (!qEnvironmentVariableIsSet("CHUI_AI_LIVE"))
        return QStringLiteral("живой прогон выключен: нужен CHUI_AI_LIVE=1");
    if (liveAiSettings().apiKey.isEmpty()) {
        return QStringLiteral("ключ не найден: нужен DEEPSEEK_API_KEY/CHUI_AI_API_KEY "
                              "или ai.ini приложения (%1)")
            .arg(AiSettings::filePath());
    }
    return QString();
}

// Живой pull-сервер объявлен ниже, рядом с остальными LSP-фикстурами; шаг
// агента проверяется выше и без этих имён не соберётся.
QString lspLiveProgram(const QString &program);
QString liveLangServerSkipReason(const QString &program);
QString jsonLiveProgram();
QString liveJsonSkipReason();
void useTempLspSettings(const QTemporaryDir &dir);
} // namespace

class TestChatController : public QObject
{
    Q_OBJECT

private slots:
    void questionWaitsInsteadOfContinuing();
    void queuedQuestionWaitsForIdle();
    void queuedQuestionSkipsAskUserPause();
    // Уведомления о ходе: конец хода и вопрос ask_user — и выключатель в
    // настройках AI.
    void notifierSignalsTurnEnd();
    // Пресет хода: именованный набор mode|access|model|effort|density.
    void presetSwitchesWholeTurn();
    // Профиль провайдера: ключ, база и модель вместе — «DeepSeek ↔ Ollama»
    // одним пунктом, а ключ в подсказке меню не виден.
    void profileSwitchesProvider();
    void promptCountdownTicks();
    void answerContinuesTurn();
    void emptyAnswerIsSkipped();
    // Стриминг ответа (SSE): текст дописывается в ленту по ходу потока, а
    // готовый ответ собирается из дельт — вызовы инструментов тоже (аргументы
    // приходят кусками и склеиваются по index).
    void streamingTextArrivesBeforeFinish();
    void streamingReplyCompletesTurn();
    void streamingCallArgumentsJoin();
    // Повтор при 429/5xx и обрыве сети: шаг повторяется сам, «стоп» снимает паузу.
    void retriesAfterServerError();
    // Сервер без stream_options: поле снимается, шаг повторяется сразу.
    void usageOptOutAfterUnknownField();
    // Обрезка по max_tokens: finish_reason=length виден человеку и даёт «продолжить».
    void truncatedAnswerOffersContinue();
    // Окно истории — по отправляемым сообщениям, а не по строкам ленты.
    void historyWindowCountsOnlySentMessages();
    void timeoutSkipsQuestion();
    void staleTimeoutDoesNotCloseQuestion();
    void toolCallsAfterQuestionWaitTheirTurn();
    void staleClickAndNewTurn();
    void balanceFromServer();
    void gitDiffGoesThroughCommand();
    void findReferencesGoesThroughServer();
    void findSymbolGoesThroughServer();
    void editorContextInStepHeader();
    void editorContextSkipsFullFileWithSelection();
    void renameSymbolWritesFiles();
    void renameSymbolRefusesWhenServerSaysNo();
    void codeActionListsThenApplies();
    void callHierarchyFindsCallers();
    void callHierarchyFindsCallees();
    void callHierarchyRefusesMissingDirection();
    void editFileFormatsThroughServer();
    // Автопроверка правки: ошибки файла — в том же ответе, а не отдельным
    // шагом `diagnostics`.
    void editReportsNewDiagnostics();
    void editUndoRestoresPreviousText();
    // Правка своего вопроса и «ещё раз»: откат ленты до строки вопроса — без
    // второй пары «вопрос-ответ» в истории (rewindToQuestion).
    void editQuestionRewindsTurn();
    void retryQuestionKeepsOneRow();
    // Вложения вопроса живут в строке и в файле треда: «ещё раз» и правка
    // собирают картинки заново — в том числе из перечитанного разговора.
    void attachmentsSurviveRestart();
    // Незавершённый ход: рабочий диалог шага в файле треда и «продолжить»
    // после перезапуска — без повтора уже сделанных вызовов.
    void resumeTurnContinuesInterruptedTurn();
    // Ревизия правок хода: список файлов, дифф против снимка и «вернуть весь ход».
    void turnWritesListAndRevert();
    // Дифф у самой карточки шага и «оставить как есть».
    void toolDiffOpensAndAccepts();
    // Поиск по переписке: строки ленты, сниппет с окном и подсветкой.
    void searchFindsMessagesInFeed();
    // Правила проекта (AGENTS.md) едут в system — и оговоркой о том, что режим
    // и доступ главнее при расхождении.
    void agentsRulesTravelInSystem();
    // Треды: файл на разговор, переключение, заголовок и итог токенов по треду.
    void threadsSwitchAndPersist();
    // Поиск по разговорам: заголовок и текст строк, со строкой совпадения.
    void searchThreadsByText();
    void diagnosticsReachModel();
    void diagnosticsPullsFromServer();
    void webAnswerReachesModel();
    void webFetchReturnsPageText();
    void webFetchEncodesPathWithSpace();
    void webFetchKeepsHttpError();
    void webFetchFollowsRedirectByHand();
    void webFetchFollowsEncodedRedirect();
    void webFetchRefusesPrivateRedirect();
    void webFetchCapsBody();
    void webFetchReportsNetworkError();
    void webFetchTimesOut();
    void webFetchStopsAtTurnBudget();
    void webFetchSpendsTimeBudget();
    void webAnswerReportsBrokenJson();
    void webNeedsFullAccess();
    void confirmModeAsksBeforeWrite();
    void confirmModeSkipsReadOnlyCalls();
    void confirmModeRefusalGoesBackToModel();
    void confirmModeTimeoutDeniesCall();
    void autoCompactsOverBudget();
    void compactNowSummarizesHistory();
    void toolRulesTravelInSystem();
    void effortSelectsReasoningModel();
    void reasoningEffortGoesToRequest();
    void reasoningRemembersPreviousModel();
    void effortBudgetClampsToWindow();
    void clampedBudgetNoteRepeatsEachTurn();
    void levelResetSpeaksWords();
    void thinkingCapabilityComesFromServer();
    // Живой прогон сети (CHUI_AI_LIVE=1): зовёт ли модель web_fetch сама,
    // хватает ли ей 12 КБ текста с шапкой и сколько это стоит по времени.
    // Объявлен раньше соседнего живого слота намеренно: тот снимает
    // CHUI_AI_LIVE перед test_command (рекурсия), и после него этот бы пропустился.
    void liveModelFetchesPage();
    // Живой прогон (CHUI_AI_LIVE=1): зовёт ли модель diagnostics и test_command
    // после правки .cpp — правило едет в system, но проверки не было.
    void liveEditThenDiagnosticsAndTests();
    // Живой pull-сервер на языке из реестра (CHUI_LSP_LIVE=1): шаг `diagnostics`
    // получает ошибку ответом на textDocument/diagnostic, а не заглушкой.
    void liveDiagnosticsPullFromServer();
};

// Вопрос — пауза шага: busy = false, второй запрос не уходит, карточка ждёт.
void TestChatController::questionWaitsInsteadOfContinuing()
{
    ChatFixture f;
    f.network.replies = {
        chatReply("", {askUserCall(QStringLiteral("Какой файл править?"),
                                   {QStringLiteral("a.cpp"), QStringLiteral("b.cpp")})}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());

    QCOMPARE(f.network.requests.size(), 1);
    QVERIFY(!f.chat->busy());
    QVERIFY(f.chat->promptTimeoutMs() > 0);

    const int row = f.promptRow();
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::TextRole).toString(),
             QStringLiteral("Какой файл править?"));
    QCOMPARE(f.role(row, ChatController::PromptOptionsRole).toStringList(),
             (QStringList{QStringLiteral("a.cpp"), QStringLiteral("b.cpp")}));
    QCOMPARE(f.role(row, ChatController::PendingRole).toBool(), true);
    QCOMPARE(f.role(row, ChatController::PromptAnsweredRole).toBool(), false);
}

// Вопрос, набранный в занятом ходе, не выбрасывается молча: он лежит в очереди
// и уходит сам, когда ход закончился (TASKS.md: «Очередь сообщений в занятом
// ходе»). Проверяется без окна — по телам запросов и busyChanged.
void TestChatController::queuedQuestionWaitsForIdle()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("первый")), chatReply(QStringLiteral("второй"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос 1")}});
    QVERIFY(f.chat->busy());
    QCOMPARE(f.chat->queuedText(), QString());

    // Enter в занятом ходе: наружу ничего не уходит, а текст виден композеру
    // (в QML — panel.queuedHint) — вопрос не теряется с концом поля ввода.
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("  вопрос 2 ")},
                                    {QStringLiteral("command"), QStringLiteral("/review")}});
    QCOMPARE(f.chat->queuedText(), QStringLiteral("вопрос 2"));
    QCOMPARE(f.network.requests.size(), 1);

    // Ход кончился — очередь ушла сама, тем же путём, что и обычный вопрос.
    QTRY_COMPARE(f.network.requests.size(), 2);
    QCOMPARE(f.chat->queuedText(), QString());
    const QJsonArray sent = f.lastMessages();
    QVERIFY(!sent.isEmpty());
    QCOMPARE(sent.last().toObject().value(QStringLiteral("role")).toString(),
             QStringLiteral("user"));
    QCOMPARE(sent.last().toObject().value(QStringLiteral("content")).toString(),
             QStringLiteral("вопрос 2"));
    // Ушёл весь запрос, а не один текст: команда /review режет схему инструментов,
    // и edit_file в ней уже нет (см. TestToolSchema::scopeDropsUnneededTools).
    const QJsonArray tools = QJsonDocument::fromJson(f.network.requests.last())
                                 .object()
                                 .value(QStringLiteral("tools"))
                                 .toArray();
    QStringList names;
    for (const QJsonValue &value : tools) {
        names.append(value.toObject()
                         .value(QStringLiteral("function"))
                         .toObject()
                         .value(QStringLiteral("name"))
                         .toString());
    }
    QVERIFY(!names.contains(QStringLiteral("edit_file")));
    QTRY_VERIFY(!f.chat->busy());
    QTRY_VERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("вопрос 2")));
}

// Пауза ask_user — тоже busy = false, но ход жив: отложенный вопрос не должен
// снимать карточку, на которую человек ещё не ответил. Ждём настоящего конца.
void TestChatController::queuedQuestionSkipsAskUserPause()
{
    ChatFixture f;
    f.network.replies = {
        chatReply(QString(), {askUserCall(QStringLiteral("Править?"), {QStringLiteral("да")})}),
        chatReply(QStringLiteral("готово")), chatReply(QStringLiteral("третий"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос 1")}});
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос 2")}});
    QCOMPARE(f.chat->queuedText(), QStringLiteral("вопрос 2"));

    QTRY_VERIFY(f.chat->promptPending());
    // Вопрос ждёт: очередь стоит, карточка жива, нового хода нет.
    QTest::qWait(150);
    QCOMPARE(f.network.requests.size(), 1);
    QVERIFY(f.chat->promptPending());
    QCOMPARE(f.chat->queuedText(), QStringLiteral("вопрос 2"));

    // Ответ закрывает вопрос, ход доходит до конца — только тогда очередь уходит.
    const int row = f.promptRow();
    f.chat->answerPrompt(row, QStringLiteral("да"));
    QTRY_COMPARE(f.network.requests.size(), 3);
    QCOMPARE(f.chat->queuedText(), QString());
    QTRY_VERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("вопрос 2")));
}

// Уведомления: тихий сигнал на конец хода и на вопрос ask_user, и только когда
// они включены в настройках AI. Показ подменён — рабочий стол не нужен
// (TASKS.md: «Уведомление о конце хода и о вопросе ask_user»).
void TestChatController::notifierSignalsTurnEnd()
{
    ChatFixture f;
    Notifier notifier;
    QStringList shown;
    notifier.setPresenter([&shown](const QString &title, const QString &body) {
        shown.append(title + QStringLiteral(": ") + body);
    });
    notifier.attach(f.chat.get());

    f.network.replies = {chatReply(QStringLiteral("готово")), chatReply(QStringLiteral("ладно"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(shown.size(), 1);
    QVERIFY2(shown.first().startsWith(QStringLiteral("ход закончен")), qPrintable(shown.first()));

    // Выключатель в настройках AI: тишина.
    QVERIFY(f.chat->notify());
    f.chat->setNotify(false);
    QVERIFY(!f.chat->notify());
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(shown.size(), 1);
    f.chat->setNotify(true);

    // Пауза ask_user — это «ждёт ответа», а не «ход закончен»: busy гаснет,
    // но ход жив.
    f.network.replies = {
        chatReply(QString(), {askUserCall(QStringLiteral("Править?"), {QStringLiteral("да")})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("правь")}});
    QTRY_VERIFY(f.chat->promptPending());
    QCOMPARE(shown.size(), 2);
    QVERIFY2(shown.last().startsWith(QStringLiteral("агент ждёт ответа")),
             qPrintable(shown.last()));

    // Ответ закрывает вопрос, ход идёт до конца — и только там звонит снова.
    f.chat->answerPrompt(f.promptRow(), QStringLiteral("да"));
    QTRY_COMPARE(shown.size(), 3);
    QVERIFY2(shown.last().startsWith(QStringLiteral("ход закончен")), qPrintable(shown.last()));
}

// Пресет хода — именованный набор mode|access|model|effort|density: одна
// пилюля композера переключает всё сразу, а ручная правка любого значения
// снимает имя набора (TASKS.md: решено — пресет помнит и модель).
void TestChatController::presetSwitchesWholeTurn()
{
    ChatFixture f;
    QVERIFY(f.chat->preset().isEmpty());
    f.chat->setMode(QStringLiteral("agent"));
    f.chat->setAccess(QStringLiteral("full"));
    f.chat->setEffort(QStringLiteral("medium"));
    f.chat->setDensity(QStringLiteral("detailed"));
    f.chat->savePreset(QStringLiteral("быстрый"));
    QCOMPARE(f.chat->preset(), QStringLiteral("быстрый"));
    // Уровень «средний» включает модель с размышлениями — в набор уйдёт уже
    // она, а не быстрая модель фикстуры.
    const QString presetModel = f.chat->modelName();
    QVERIFY(presetModel != QStringLiteral("test-model"));

    // Меню пилюли: «свой набор» плюс сохранённый; состав — в подсказке.
    QVariantList options = f.chat->presetOptions();
    QCOMPARE(options.size(), 2);
    QCOMPARE(options.at(0).toMap().value(QStringLiteral("key")).toString(), QString());
    QCOMPARE(options.at(1).toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("быстрый"));
    QVERIFY2(options.at(1)
                 .toMap()
                 .value(QStringLiteral("hint"))
                 .toString()
                 .contains(QStringLiteral("agent")),
             qPrintable(options.at(1).toMap().value(QStringLiteral("hint")).toString()));

    // Ручная правка — это уже свой набор: имя снимается, значения остаются.
    f.chat->setMode(QStringLiteral("ask"));
    QVERIFY(f.chat->preset().isEmpty());
    QCOMPARE(f.chat->access(), QStringLiteral("full"));

    // Применение набора возвращает всё сразу, включая модель.
    f.chat->setModelName(QStringLiteral("other-model"));
    f.chat->setPreset(QStringLiteral("быстрый"));
    QCOMPARE(f.chat->preset(), QStringLiteral("быстрый"));
    QCOMPARE(f.chat->mode(), QStringLiteral("agent"));
    QCOMPARE(f.chat->access(), QStringLiteral("full"));
    QCOMPARE(f.chat->effort(), QStringLiteral("medium"));
    QCOMPARE(f.chat->density(), QStringLiteral("detailed"));
    QCOMPARE(f.chat->modelName(), presetModel);

    // Набор живёт в ai.ini: новый контроллер (тот же файл) его видит.
    {
        ChatController again;
        QCOMPARE(again.preset(), QStringLiteral("быстрый"));
        QCOMPARE(again.presetOptions().size(), 2);
    }

    // Удаление: пункт исчезает из меню, а если набор был активным — и имя.
    QVERIFY(f.chat->removePreset(QStringLiteral("быстрый")));
    QVERIFY(f.chat->preset().isEmpty());
    QCOMPARE(f.chat->presetOptions().size(), 1);
    QVERIFY(!f.chat->removePreset(QStringLiteral("быстрый")));
}

// Профиль провайдера — ключ, база и модель вместе (TASKS.md, P2.6): пресет
// хода помнит режим и глубину, но не сервер, поэтому «DeepSeek ↔ Ollama» был
// правкой базы руками. Здесь: переключение одним пунктом, подсказка без ключа,
// имя снимается ручной правкой и всё это живёт в том же ai.ini.
void TestChatController::profileSwitchesProvider()
{
    ChatFixture f;
    QVERIFY(f.chat->profile().isEmpty());
    QCOMPARE(f.chat->profileOptions().size(), 1);

    // Первый профиль — как есть: ключ, база (с хвостовой косой — она должна
    // уйти) и модель.
    f.chat->applySettings(QStringLiteral("deepseek-key"),
                          QStringLiteral("https://api.deepseek.com/"),
                          QStringLiteral("deepseek-flash"), 0, -1);
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("https://api.deepseek.com"));
    f.chat->saveProfile(QStringLiteral("DeepSeek"));
    QCOMPARE(f.chat->profile(), QStringLiteral("DeepSeek"));

    // Второй — своя база без ключа: локальный сервер.
    f.chat->applySettings(QString(), QStringLiteral("http://127.0.0.1:11434"),
                          QStringLiteral("qwen3:8b"), 0, -1);
    QVERIFY(f.chat->profile().isEmpty()); // ручная правка снимает имя
    f.chat->saveProfile(QStringLiteral("Ollama"));
    QCOMPARE(f.chat->profile(), QStringLiteral("Ollama"));

    // Меню: «свои настройки» плюс два профиля. Подсказка — хост и модель;
    // ключа в ней нет ни у одного пункта.
    const QVariantList options = f.chat->profileOptions();
    QCOMPARE(options.size(), 3);
    QCOMPARE(options.at(0).toMap().value(QStringLiteral("key")).toString(), QString());
    QCOMPARE(options.at(1).toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("DeepSeek"));
    QCOMPARE(options.at(1).toMap().value(QStringLiteral("hint")).toString(),
             QStringLiteral("api.deepseek.com · deepseek-flash"));
    QCOMPARE(options.at(2).toMap().value(QStringLiteral("hint")).toString(),
             QStringLiteral("127.0.0.1:11434 · qwen3:8b"));
    for (const QVariant &item : options)
        QVERIFY(!item.toMap().value(QStringLiteral("hint")).toString().contains(
            QStringLiteral("deepseek-key")));

    // Переключение — сразу всё три значения.
    f.chat->setProfile(QStringLiteral("deepseek")); // имя без регистра
    QCOMPARE(f.chat->profile(), QStringLiteral("DeepSeek"));
    QCOMPARE(f.chat->apiKey(), QStringLiteral("deepseek-key"));
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("https://api.deepseek.com"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-flash"));

    // Профиль живёт в ai.ini: новый контроллер (тот же файл) его видит.
    {
        ChatController again;
        QCOMPARE(again.profile(), QStringLiteral("DeepSeek"));
        QCOMPARE(again.apiKey(), QStringLiteral("deepseek-key"));
        QCOMPARE(again.profileOptions().size(), 3);
    }

    // «Свои настройки» — имя только снимается, значения остаются.
    f.chat->setProfile(QString());
    QVERIFY(f.chat->profile().isEmpty());
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("https://api.deepseek.com"));

    // Переключение туда-обратно возвращает ту же базу без ключа.
    f.chat->setProfile(QStringLiteral("Ollama"));
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("http://127.0.0.1:11434"));
    QVERIFY(f.chat->apiKey().isEmpty());

    // Во время хода профиль не переключается: tool_call из ответа одного сервера
    // другому не отправить (у него свои id вызовов) — отказ словами, а не 400.
    f.network.replies = {
        chatReply("", {askUserCall(QStringLiteral("Какой файл править?"),
                                   {QStringLiteral("a.cpp")})})};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    f.chat->setProfile(QStringLiteral("DeepSeek"));
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("http://127.0.0.1:11434"));
    QCOMPARE(f.chat->profile(), QStringLiteral("Ollama"));
    QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("идёт ход")),
             qPrintable(f.chat->settingsNote()));
    f.chat->cancel();

    // Удаление: пункт исчезает из меню, активный — снимает и имя.
    QVERIFY(f.chat->removeProfile(QStringLiteral("Ollama")));
    QVERIFY(f.chat->profile().isEmpty());
    QCOMPARE(f.chat->profileOptions().size(), 2);
    QVERIFY(!f.chat->removeProfile(QStringLiteral("Ollama")));
}

// Остаток времени на карточке: его тикает модель (а не QML-таймер в делегате
// с reuseItems), строка та же, что в statusText, а после ответа счётчик
// гаснет вместе с вопросом.
void TestChatController::promptCountdownTicks()
{
    ChatFixture f(QByteArrayLiteral("30"));
    QCOMPARE(f.chat->promptTimeoutMs(), 30000);
    f.network.replies = {
        chatReply("", {askUserCall(QStringLiteral("Править?"), {QStringLiteral("да")})}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    QCOMPARE(f.role(row, ChatController::PromptCountdownRole).toString(),
             QStringLiteral("осталось 0:30"));
    QVERIFY(f.chat->statusText().contains(QStringLiteral("0:30")));

    // Секунда прошла — и карточка, и статус показывают меньший остаток.
    // Сверяем не точное значение: за время ожидания могла пройти не одна.
    QTRY_VERIFY_WITH_TIMEOUT(f.role(row, ChatController::PromptCountdownRole).toString() !=
                                 QStringLiteral("осталось 0:30"),
                             3000);
    QVERIFY(f.role(row, ChatController::PromptCountdownRole)
                .toString()
                .startsWith(QStringLiteral("осталось 0:2")));
    QVERIFY(f.chat->statusText().contains(QStringLiteral("0:2")));

    // Ответ закрывает вопрос: счётчика у карточки больше нет и он не тикает.
    f.chat->answerPrompt(row, QStringLiteral("да"));
    QCOMPARE(f.role(row, ChatController::PromptCountdownRole).toString(), QString());
    QTest::qWait(1200);
    QCOMPARE(f.role(row, ChatController::PromptCountdownRole).toString(), QString());
    QTRY_VERIFY(!f.chat->busy());
}

// Ответ закрывает карточку и уходит модели выводом инструмента — с тем же
// tool_call_id, иначе следующий шаг упрётся в «tool_calls missing».
void TestChatController::answerContinuesTurn()
{
    ChatFixture f;
    f.network.replies = {
        chatReply("", {askUserCall(QStringLiteral("Править?"),
                                   {QStringLiteral("да"), QStringLiteral("нет")})}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    f.chat->answerPrompt(row, QStringLiteral("  да \n"));

    QVERIFY(!f.chat->promptPending());
    QCOMPARE(f.role(row, ChatController::PromptAnsweredRole).toBool(), true);
    QCOMPARE(f.role(row, ChatController::PromptAnswerRole).toString(), QStringLiteral("да"));
    QCOMPARE(f.role(row, ChatController::PendingRole).toBool(), false);

    QTRY_COMPARE(f.network.requests.size(), 2);
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_ask"));
    QVERIFY(!tool.isEmpty());
    QCOMPARE(tool.value(QStringLiteral("content")).toString(), QStringLiteral("да"));
    // Второй шаг закрылся финальным ответом — ход завершён, стадия «ответ».
    QTRY_VERIFY(!f.chat->busy());
    // Текст появляется чуть позже busy: блоки markdown считает пул агента.
    QTRY_VERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("готово")));
}

// «Пропустить» (пустая строка) — тоже tool-сообщение: без него шаг не поедет.
void TestChatController::emptyAnswerIsSkipped()
{
    ChatFixture f;
    f.network.replies = {chatReply("", {askUserCall(QStringLiteral("Править?"), {})}),
                         chatReply(QStringLiteral("ладно"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    f.chat->answerPrompt(row, QString());

    QCOMPARE(f.role(row, ChatController::PromptAnswerRole).toString(), QString());
    QCOMPARE(f.role(row, ChatController::PromptAnsweredRole).toBool(), true);
    QTRY_COMPARE(f.network.requests.size(), 2);
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_ask"));
    QVERIFY(
        tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("без ответа")));
    QTRY_VERIFY(!f.chat->busy());
}

// Стриминг — ради ожидания человека: текст виден до конца ответа. Поток здесь
// не закрывается вовсе (hang), поэтому проверка не зависит от того, успел ли
// цикл событий дойти до finished.
void TestChatController::streamingTextArrivesBeforeFinish()
{
    ChatFixture f;
    FakeReplySpec spec;
    spec.chunks = {QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"При\"}}]}\n\n"),
                   QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"вет\"}}]}\n\n")};
    spec.hang = true;
    f.network.replies = {spec};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("здорово")}});

    // Строка ещё «думает» (pending), а текст уже в ней и виден в ленте.
    QTRY_VERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("Привет")));
    QVERIFY(f.chat->busy());
    const int row = f.chat->rowCount() - 1;
    QCOMPARE(f.role(row, ChatController::KindRole).toString(), QStringLiteral("assistant"));
    QCOMPARE(f.role(row, ChatController::TextRole).toString(), QStringLiteral("Привет"));
    QCOMPARE(f.role(row, ChatController::PendingRole).toBool(), true);
    // Блоки markdown до конца ответа не считаются: делегат показывает сырой текст.
    QCOMPARE(f.role(row, ChatController::BlocksRole).toList().size(), 0);

    // «Стоп» оставляет уже полученное в ленте и закрывает строку.
    f.chat->cancel();
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(f.role(row, ChatController::PendingRole).toBool(), false);
    QVERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("Привет")));
}

// Полный поток: текст собирается из дельт, usage последнего чанка доходит до
// счётчика хода, а строка закрывается обычным путём — с разбором markdown.
void TestChatController::streamingReplyCompletesTurn()
{
    ChatFixture f;
    FakeReplySpec spec;
    spec.chunks = {
        QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"гото\"}}]}\n\n"),
        QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"во\"}}]}\n\n"),
        QStringLiteral("data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"),
        QStringLiteral("data: {\"choices\":[],\"usage\":{\"prompt_tokens\":100,"
                       "\"completion_tokens\":5}}\n\n"),
        QStringLiteral("data: [DONE]\n\n")};
    f.network.replies = {spec};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(!f.chat->busy());

    const int row = f.chat->rowCount() - 1;
    QCOMPARE(f.role(row, ChatController::KindRole).toString(), QStringLiteral("assistant"));
    QCOMPARE(f.role(row, ChatController::TextRole).toString(), QStringLiteral("готово"));
    QCOMPARE(f.role(row, ChatController::TruncatedRole).toBool(), false);
    // usage пришёл последним чанком — счётчик хода его увидел.
    QCOMPARE(f.chat->turnTokens(), 105);
    // Запрос просит поток и usage вместе с ним.
    const QJsonObject request = f.lastRequest();
    QCOMPARE(request.value(QStringLiteral("stream")).toBool(), true);
    QCOMPARE(request.value(QStringLiteral("stream_options"))
                 .toObject()
                 .value(QStringLiteral("include_usage"))
                 .toBool(),
             true);
}

// Аргументы вызова в потоке приходят кусками: без склейки по index инструмент
// получил бы половину JSON.
void TestChatController::streamingCallArgumentsJoin()
{
    ChatFixture f;
    QFile file(f.project.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("int main() {}\n");
    file.close();

    const auto deltaLine = [](const QJsonObject &delta) {
        const QJsonObject chunk{
            {QStringLiteral("choices"),
             QJsonArray{QJsonObject{{QStringLiteral("delta"), delta}}}}};
        return QStringLiteral("data: ")
               + QString::fromUtf8(QJsonDocument(chunk).toJson(QJsonDocument::Compact))
               + QStringLiteral("\n\n");
    };
    const auto callFragment = [](const QJsonObject &function, const QString &id) {
        QJsonObject call{{QStringLiteral("index"), 0},
                         {QStringLiteral("function"), function}};
        if (!id.isEmpty()) {
            call.insert(QStringLiteral("id"), id);
            call.insert(QStringLiteral("type"), QStringLiteral("function"));
        }
        return QJsonObject{{QStringLiteral("tool_calls"), QJsonArray{call}}};
    };
    FakeReplySpec spec;
    spec.chunks = {
        deltaLine(callFragment(QJsonObject{{QStringLiteral("name"), QStringLiteral("read_file")},
                                           {QStringLiteral("arguments"),
                                            QStringLiteral("{\"path\":\"a")}},
                                QStringLiteral("call_read"))),
        deltaLine(callFragment(QJsonObject{{QStringLiteral("arguments"),
                                            QStringLiteral(".cpp\"}")}},
                                QString())),
        QStringLiteral("data: {\"choices\":[{\"delta\":{},\"finish_reason\":"
                       "\"tool_calls\"}]}\n\n")};
    f.network.replies = {spec, chatReply(QStringLiteral("прочитал"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри a.cpp")}});
    QTRY_COMPARE(f.network.requests.size(), 2);
    QTRY_VERIFY(!f.chat->busy());

    // Второй запрос несёт вызов дословно и с полными аргументами.
    QJsonArray calls;
    const QJsonArray messages = f.lastMessages();
    for (const QJsonValue &value : messages) {
        const QJsonArray found = value.toObject().value(QStringLiteral("tool_calls")).toArray();
        if (!found.isEmpty())
            calls = found;
    }
    QCOMPARE(calls.size(), 1);
    const QJsonObject call = calls.first().toObject();
    QCOMPARE(call.value(QStringLiteral("id")).toString(), QStringLiteral("call_read"));
    const QJsonObject function = call.value(QStringLiteral("function")).toObject();
    QCOMPARE(function.value(QStringLiteral("name")).toString(), QStringLiteral("read_file"));
    const QJsonObject arguments =
        QJsonDocument::fromJson(function.value(QStringLiteral("arguments")).toString().toUtf8())
            .object();
    QCOMPARE(arguments.value(QStringLiteral("path")).toString(), QStringLiteral("a.cpp"));

    // И вызов действительно отработал: текст файла ушёл модели ответом.
    const int toolRow = lastToolRow(*f.chat);
    QVERIFY(toolRow >= 0);
    QVERIFY(f.role(toolRow, ChatController::TextRole)
                .toString()
                .contains(QStringLiteral("int main")));
}

// 503 — не «ответа нет», а «попробуем ещё»: шаг повторяется сам, а в ленте
// видно, какой это повтор. Ошибки в ленте при этом нет.
void TestChatController::retriesAfterServerError()
{
    ChatFixture f;
    FakeReplySpec busy;
    busy.status = 503;
    busy.error = QNetworkReply::ServiceUnavailableError;
    busy.body = QStringLiteral("{\"error\":{\"message\":\"перегрузка\"}}");
    f.network.replies = {busy, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_COMPARE_WITH_TIMEOUT(f.network.requests.size(), 2, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 5000);
    QVERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("повтор 2 из 3")));
    // Текст ответа появляется чуть позже busy: блоки markdown считает пул агента.
    QTRY_VERIFY_WITH_TIMEOUT(f.chat->debugDumpFeed().contains(QStringLiteral("готово")), 5000);
    for (int row = 0; row < f.chat->rowCount(); ++row) {
        QVERIFY2(f.role(row, ChatController::KindRole).toString() != QLatin1String("error"),
                 qPrintable(f.chat->debugDumpFeed()));
    }
}

// `stream_options` есть не у всех: сервер, который его не знает (400/422),
// получает запрос второй раз без поля — и уже с текстом, только без счётчика.
void TestChatController::usageOptOutAfterUnknownField()
{
    ChatFixture f;
    FakeReplySpec bad;
    bad.status = 400;
    bad.error = QNetworkReply::ProtocolInvalidOperationError;
    bad.body = QStringLiteral("{\"error\":{\"message\":\"unknown field: stream_options\"}}");
    f.network.replies = {bad, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_COMPARE_WITH_TIMEOUT(f.network.requests.size(), 2, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 5000);

    // Первый запрос просил usage, второй — уже нет.
    QVERIFY(f.network.requests.first().contains("stream_options"));
    QVERIFY(!f.network.requests.last().contains("stream_options"));
    // Поток при этом остаётся включённым, а причина названа в ленте.
    QCOMPARE(f.lastRequest().value(QStringLiteral("stream")).toBool(), true);
    QVERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("stream_options")));
    QTRY_VERIFY_WITH_TIMEOUT(f.chat->debugDumpFeed().contains(QStringLiteral("готово")), 5000);
}

// Потолок ответа режет текст посередине: человек это видит, а «продолжить»
// дошлёт ответ без повтора вопроса — оборванная строка уже есть в истории.
void TestChatController::truncatedAnswerOffersContinue()
{
    ChatFixture f;
    const QJsonObject root{
        {QStringLiteral("choices"),
         QJsonArray{QJsonObject{
             {QStringLiteral("message"),
              QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                          {QStringLiteral("content"), QStringLiteral("начало ответа")}}},
             {QStringLiteral("finish_reason"), QStringLiteral("length")}}}},
        {QStringLiteral("usage"),
         QJsonObject{{QStringLiteral("prompt_tokens"), 100},
                     {QStringLiteral("completion_tokens"), 10}}}};
    f.network.replies = {QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)),
                         chatReply(QStringLiteral("продолжение"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("напиши длинно")}});
    QTRY_VERIFY(!f.chat->busy());

    int row = -1;
    for (int i = f.chat->rowCount() - 1; i >= 0; --i) {
        if (f.role(i, ChatController::KindRole).toString() == QLatin1String("assistant")) {
            row = i;
            break;
        }
    }
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::TruncatedRole).toBool(), true);
    QVERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("оборван")));
    // Блоки (и текст вместе с ними) пишет пул агента: досылу нужен уже
    // готовый текст строки, иначе в истории запроса была бы пустота.
    QTRY_COMPARE(f.role(row, ChatController::TextRole).toString(),
                 QStringLiteral("начало ответа"));

    QVERIFY(f.chat->continueAnswer(row));
    QTRY_COMPARE(f.network.requests.size(), 2);
    QTRY_VERIFY(!f.chat->busy());

    bool sawPartial = false;
    bool sawContinuation = false;
    const QJsonArray messages = f.lastMessages();
    for (const QJsonValue &value : messages) {
        const QJsonObject message = value.toObject();
        const QString content = message.value(QStringLiteral("content")).toString();
        if (message.value(QStringLiteral("role")).toString() == QLatin1String("assistant")
            && content.contains(QStringLiteral("начало ответа")))
            sawPartial = true;
        if (message.value(QStringLiteral("role")).toString() == QLatin1String("user")
            && content.contains(QStringLiteral("продолжи")))
            sawContinuation = true;
    }
    QVERIFY(sawPartial);
    QVERIFY(sawContinuation);
    // Кнопка снята: эта строка больше не обещает «продолжить».
    QCOMPARE(f.role(row, ChatController::TruncatedRole).toBool(), false);
}

// Окно истории считается по сообщениям, которые реально уходят модели:
// служебные строки ленты (цена шага, карточки) в него не входят.
void TestChatController::historyWindowCountsOnlySentMessages()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("первый")), chatReply(QStringLiteral("второй"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("самый первый вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    // Агентский ход оставляет в ленте десятки служебных строк — ровно они и
    // съедали окно истории.
    for (int i = 0; i < 30; ++i)
        f.chat->debugAppend(QStringLiteral("usage"), QStringLiteral("шаг %1 · 100 ток.").arg(i));

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("второй вопрос")}});
    QTRY_COMPARE(f.network.requests.size(), 2);
    QTRY_VERIFY(!f.chat->busy());

    bool sawFirstQuestion = false;
    const QJsonArray messages = f.lastMessages();
    for (const QJsonValue &value : messages) {
        if (value.toObject().value(QStringLiteral("content")).toString().contains(
                QStringLiteral("самый первый вопрос")))
            sawFirstQuestion = true;
    }
    QVERIFY(sawFirstQuestion);
}

// Вопрос без таймаута замораживал бы ход навсегда: по таймауту он закрывается
// как пропущенный, а шаг продолжается сам.
void TestChatController::timeoutSkipsQuestion()
{
    ChatFixture f(QByteArrayLiteral("1")); // CHUI_AI_PROMPT_TIMEOUT=1 с
    QCOMPARE(f.chat->promptTimeoutMs(), 1000);
    f.network.replies = {
        chatReply("", {askUserCall(QStringLiteral("Править?"), {QStringLiteral("да")})}),
        chatReply(QStringLiteral("действую сам"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();

    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->promptPending(), 5000);
    QCOMPARE(f.role(row, ChatController::PromptAnsweredRole).toBool(), true);
    QVERIFY(f.role(row, ChatController::PromptAnswerRole)
                .toString()
                .contains(QStringLiteral("пропущено")));

    QTRY_COMPARE(f.network.requests.size(), 2);
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_ask"));
    QVERIFY(
        tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("не ответил")));
    QTRY_VERIFY(!f.chat->busy());
}

// Запоздавшее срабатывание таймера прошлого вопроса не должно закрывать
// чужой вопрос: человек уже ответил, шаг поехал дальше — таймер, поставленный
// первому вопросу, к этому моменту уже неактуален.
void TestChatController::staleTimeoutDoesNotCloseQuestion()
{
    ChatFixture f;
    f.network.replies = {
        chatReply(QString(), {askUserCall(QStringLiteral("Править?"), {QStringLiteral("да")})}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();

    // Чужое поколение — вопрос остаётся висящим, второй запрос не уходит.
    QVERIFY(f.chat->debugFirePromptTimeout(true));
    QVERIFY(f.chat->promptPending());
    QCOMPARE(f.role(row, ChatController::PromptAnsweredRole).toBool(), false);
    QCOMPARE(f.role(row, ChatController::PromptAnswerRole).toString(), QString());
    QCOMPARE(f.network.requests.size(), 1);

    // Своё поколение — закрывает вопрос как пропущенный и продолжает шаг.
    QVERIFY(f.chat->debugFirePromptTimeout(false));
    QVERIFY(!f.chat->promptPending());
    QCOMPARE(f.role(row, ChatController::PromptAnsweredRole).toBool(), true);
    QTRY_COMPARE(f.network.requests.size(), 2);
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_ask"));
    QVERIFY(
        tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("не ответил")));
    QTRY_VERIFY(!f.chat->busy());
    // Вопроса больше нет — запоздавшему таймеру закрывать нечего.
    QVERIFY(!f.chat->debugFirePromptTimeout(true));
}

// ask_user рядом с write_file в одном шаге: второй вызов ждёт ответа и только
// потом выполняется, а оба tool-сообщения уходят в порядке вызовов.
void TestChatController::toolCallsAfterQuestionWaitTheirTurn()
{
    ChatFixture f;
    const QString target = f.project.filePath(QStringLiteral("note.txt"));
    f.network.replies = {
        chatReply(QString(),
                  {askUserCall(QStringLiteral("Писать?"), {QStringLiteral("да")}),
                   toolCall(QStringLiteral("call_write"), QStringLiteral("write_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("note.txt")},
                                        {QStringLiteral("content"), QStringLiteral("ok")}})}),
        chatReply(QStringLiteral("записал"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("пиши")}});
    QTRY_VERIFY(f.chat->promptPending());
    // Пока вопрос висит, write_file не выполняется.
    QVERIFY(!QFile::exists(target));
    QCOMPARE(f.network.requests.size(), 1);

    const int row = f.promptRow();
    f.chat->answerPrompt(row, QStringLiteral("да"));
    QTRY_VERIFY(QFile::exists(target));
    QFile written(target);
    QVERIFY(written.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(written.readAll()), QStringLiteral("ok"));
    written.close();

    QTRY_COMPARE(f.network.requests.size(), 2);
    const QJsonArray messages = f.lastMessages();
    const QJsonObject asked =
        findMessage(messages, QStringLiteral("tool"), QStringLiteral("call_ask"));
    const QJsonObject wrote =
        findMessage(messages, QStringLiteral("tool"), QStringLiteral("call_write"));
    QVERIFY(!asked.isEmpty());
    QVERIFY(!wrote.isEmpty());
    // Порядок вызовов сохранён: ask_user идёт раньше write_file.
    int askAt = -1;
    int writeAt = -1;
    for (int i = 0; i < messages.size(); ++i) {
        const QString id =
            messages.at(i).toObject().value(QStringLiteral("tool_call_id")).toString();
        if (id == QLatin1String("call_ask"))
            askAt = i;
        if (id == QLatin1String("call_write"))
            writeAt = i;
    }
    QVERIFY(askAt >= 0 && writeAt > askAt);
    QTRY_VERIFY(!f.chat->busy());
}

// Клик по уже закрытой карточке ничего не делает, а новый ход закрывает
// висящий вопрос: карточка не должна остаться «живой» навсегда.
void TestChatController::staleClickAndNewTurn()
{
    ChatFixture f;
    f.network.replies = {
        chatReply("", {askUserCall(QStringLiteral("Править?"), {QStringLiteral("да")})}),
        chatReply(QStringLiteral("первый")),
        // Второй ход: снова вопрос, а затем — снятие и ответ.
        chatReply("", {askUserCall(QStringLiteral("И снова править?"), {QStringLiteral("нет")},
                                   QStringLiteral("call_ask_2"))}),
        chatReply(QStringLiteral("третий"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("первый вопрос")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    f.chat->answerPrompt(row, QStringLiteral("да"));
    QTRY_VERIFY(!f.chat->busy());

    // Повторный клик по закрытой строке — no-op: новых запросов не появляется.
    const int before = f.network.requests.size();
    f.chat->answerPrompt(row, QStringLiteral("ещё раз"));
    QTest::qWait(50);
    QCOMPARE(f.network.requests.size(), before);
    QCOMPARE(f.role(row, ChatController::PromptAnswerRole).toString(), QStringLiteral("да"));

    // Второй ход: вопрос висит, а новый вопрос человека снимает его.
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("второй ход")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int second = f.promptRow();
    QVERIFY(second > row);

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("третий ход")}});
    QCOMPARE(f.role(second, ChatController::PromptAnsweredRole).toBool(), true);
    QVERIFY(f.role(second, ChatController::PromptAnswerRole)
                .toString()
                .contains(QStringLiteral("снят")));
    QVERIFY(!f.chat->promptPending());
    QTRY_VERIFY(!f.chat->busy());
}

// Остаток на счёте: окно «Информация о сессии» спрашивает его по требованию
// (GET /user/balance), а строку собирает AiBalance, а не QML.
void TestChatController::balanceFromServer()
{
    ChatFixture f;
    // До первого запроса остатка нет — окно рисует «неизвестен».
    QCOMPARE(f.chat->balanceText(), QString());
    QVERIFY(!f.chat->balanceBusy());

    const QJsonObject reply{
        {QStringLiteral("is_available"), true},
        {QStringLiteral("balance_infos"),
         QJsonArray{QJsonObject{{QStringLiteral("currency"), QStringLiteral("CNY")},
                                {QStringLiteral("total_balance"), QStringLiteral("110.00")}}}}};
    f.network.replies = {QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact))};

    f.chat->refreshBalance();
    QVERIFY(f.chat->balanceBusy());
    QTRY_VERIFY(!f.chat->balanceBusy());
    QCOMPARE(f.chat->balanceText(), QStringLiteral("остаток: 110.00 CNY"));
    QCOMPARE(f.chat->balanceNote(), QString());

    // Сервер ответил, но остатка не прислал (так делают чужие
    // OpenAI-совместимые прокси): цифра остаётся прежней, а пояснение
    // говорит, почему она не обновилась.
    f.network.replies = {QStringLiteral("{}")};
    f.chat->refreshBalance();
    QTRY_VERIFY(!f.chat->balanceBusy());
    QCOMPARE(f.chat->balanceText(), QStringLiteral("остаток: 110.00 CNY"));
    QVERIFY(f.chat->balanceNote().contains(QStringLiteral("остатка в ответе нет")));
}

// git_diff — не файловый инструмент, а готовая команда: карточка должна
// получить настоящий diff из репозитория проекта, а не отказ «неизвестный
// инструмент».
void TestChatController::gitDiffGoesThroughCommand()
{
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        QSKIP("git не установлен");

    ChatFixture f;
    QVERIFY(runGit(f.project.path(), {QStringLiteral("init"), QStringLiteral("-q")}));
    const QString file = f.project.path() + QStringLiteral("/a.txt");
    QFile a(file);
    QVERIFY(a.open(QIODevice::WriteOnly));
    a.write("one\n");
    a.close();
    QVERIFY(runGit(f.project.path(), {QStringLiteral("add"), QStringLiteral("a.txt")}));
    QVERIFY(runGit(f.project.path(),
                   {QStringLiteral("-c"), QStringLiteral("user.email=t@t"), QStringLiteral("-c"),
                    QStringLiteral("user.name=t"), QStringLiteral("commit"), QStringLiteral("-qm"),
                    QStringLiteral("init")}));
    QVERIFY(a.open(QIODevice::WriteOnly));
    a.write("two\n");
    a.close();

    f.network.replies = {chatReply("", {toolCall(QStringLiteral("call_diff"),
                                                 QStringLiteral("git_diff"), QJsonObject())}),
                         chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что изменилось?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    int row = -1;
    for (int i = f.chat->rowCount() - 1; i >= 0; --i) {
        if (f.role(i, ChatController::KindRole).toString() == QLatin1String("tool")) {
            row = i;
            break;
        }
    }
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("git_diff"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY(card.contains(QStringLiteral("-one")));
    QVERIFY(card.contains(QStringLiteral("+two")));
}

// find_references — единственный инструмент, чей ответ ждёт языковой сервер.
// Проверяется вся цепочка: вызов в схеме → запрос менеджеру → чтение строк
// контекста → карточка и tool-сообщение модели.
void TestChatController::findReferencesGoesThroughServer()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("a.qml"));
    const QString other = f.project.filePath(QStringLiteral("other.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("a.qml"),
                      QByteArrayLiteral("int foo = 1;\nint bar = foo;\n")) == a);
    QVERIFY(
        !writeFile(f.project, QStringLiteral("other.qml"), QByteArrayLiteral("int baz = foo;\n"))
             .isEmpty());

    // Настройки серверов и заглушка — во временных файлах, как у TestLsp.
    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    // Тот же приём, что и в TestLsp: боевой lsp.ini машины не должен решать,
    // поднимается ли сервер в тесте.
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    // Холодный старт: сервер сначала поднимается, и первый вызов ответил бы
    // «ещё запускается» — прогреваем, как это делает открытая вкладка.
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsReferences(a), 10000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_ref"), QStringLiteral("find_references"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("a.qml")},
                                        {QStringLiteral("line"), 2}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("кто использует foo?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(),
             QStringLiteral("find_references"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    // Место в открытом файле и место в файле, которого сервер не открывал:
    // путь берётся из ответа, а строка-контекст — с диска.
    QVERIFY2(card.contains(QStringLiteral("a.qml:2: int bar = foo;")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("other.qml:1: int baz = foo;")), qPrintable(card));

    // Модели ушёл тот же список: без tool-сообщения шаг упрётся в «tool_calls missing».
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_ref"));
    QVERIFY(tool.contains(QStringLiteral("content")));
    QVERIFY(
        tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("other.qml:1")));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// find_symbol — «где объявлен» без чтения файлов: имя уходит серверу
// (workspace/symbol), ответ сводится к «container::name (вид) — путь:строка».
// Объявление без диапазона остаётся путём: такой ответ не пропадает.
void TestChatController::findSymbolGoesThroughServer()
{
    ChatFixture f;
    // Заглушка отвечает на объявления URI открытого документа — он и нужен.
    const QString a = f.project.filePath(QStringLiteral("a.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("a.qml"),
                      QByteArrayLiteral("int foo = 1;\nint bar = foo;\n")) == a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    // Открытых документов нет: сервер поднимается для первого файла проекта.
    manager.prepareWorkspaceSymbols();
    QTRY_VERIFY_WITH_TIMEOUT(manager.prepareWorkspaceSymbols(), 10000);
    // Заглушка называет объявления по URI открытого документа: открываем файл
    // после подъёма сервера — проверены оба пути, и старт с нуля, и ответ.
    QVERIFY(manager.prepareDocument(a));

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_sym"), QStringLiteral("find_symbol"),
                            QJsonObject{{QStringLiteral("query"), QStringLiteral("send")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("где объявлен send?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("find_symbol"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    // Контейнер, вид и место с диапазоном — одной строкой, строка — с 1.
    QVERIFY2(card.contains(QStringLiteral("Chat::send (method) — a.qml:3")), qPrintable(card));
    // Объявление без диапазона — только путь, но тоже в списке.
    QVERIFY2(card.contains(QStringLiteral("sendImpl (function) — a.qml")), qPrintable(card));

    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_sym"));
    QVERIFY(
        tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("Chat::send")));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// Шапка шага: путь открытого файла и диапазон выделения едут в первом же
// сообщении — «поправь тут» перестаёт требовать read_file. Текст выделения —
// только если его прислал композер (флаг контекста активного файла).
void TestChatController::editorContextInStepHeader()
{
    ChatFixture f;
    // Файл в корне проекта: writeFile не создаёт каталогов, а путь в шапке
    // всё равно проверяется от корня ("foo.cpp", не абсолютный).
    const QString path = f.project.filePath(QStringLiteral("foo.cpp"));
    QVERIFY(!writeFile(f.project, QStringLiteral("foo.cpp"),
                       QByteArrayLiteral("int a = 1;\nint b = 2;\n"))
                 .isEmpty());

    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("поправь тут")},
                    {QStringLiteral("editor"),
                     QVariantMap{{QStringLiteral("path"), path},
                                 {QStringLiteral("from"), 3},
                                 {QStringLiteral("to"), 4},
                                 {QStringLiteral("text"), QStringLiteral("int a = 1;")}}}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    QString user;
    const QJsonArray messages = f.lastMessages();
    for (const QJsonValue &value : messages) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() == QLatin1String("user"))
            user = message.value(QStringLiteral("content")).toString();
    }
    // Путь — от корня проекта, строки — как в редакторе (с 1), и правило
    // «тут» рядом с диапазоном, а не отдельным блоком правил.
    QVERIFY2(user.contains(QStringLiteral("Открыт файл foo.cpp, выделены строки 3–4")),
             qPrintable(user));
    QVERIFY2(user.contains(QStringLiteral("«Тут» — это выделение")), qPrintable(user));
    QVERIFY2(user.contains(QStringLiteral("Выделено:")), qPrintable(user));
    QVERIFY2(user.contains(QStringLiteral("int a = 1;")), qPrintable(user));
    // Сам вопрос — после шапки: модель читает сверху вниз и «тут» уже знает.
    QVERIFY(user.indexOf(QStringLiteral("Открыт файл")) <
            user.indexOf(QStringLiteral("поправь тут")));
}

// Полный текст активного документа при выделении не едет вторым блоком: файл
// шёл дважды (шапка с выделением плюс всё содержимое), а платили за него на
// каждом шаге. Взамен приходит строка о том, что остального текста модель не
// видит. Без выделения (каретка) файл по-прежнему едет целиком: экономить
// не на чем.
void TestChatController::editorContextSkipsFullFileWithSelection()
{
    ChatFixture f;
    const QString path = f.project.filePath(QStringLiteral("foo.cpp"));
    const QByteArray body = QByteArrayLiteral("int a = 1;\nint b = 2;\n");
    QVERIFY(!writeFile(f.project, QStringLiteral("foo.cpp"), body).isEmpty());

    // Содержимое последнего вопроса человека: шапка контекста приклеена к нему.
    const auto lastUser = [&f]() {
        QString text;
        const QJsonArray messages = f.lastMessages();
        for (const QJsonValue &value : messages) {
            const QJsonObject message = value.toObject();
            if (message.value(QStringLiteral("role")).toString() == QLatin1String("user"))
                text = message.value(QStringLiteral("content")).toString();
        }
        return text;
    };

    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("поправь тут")},
                    {QStringLiteral("contextName"), QStringLiteral("foo.cpp")},
                    {QStringLiteral("contextText"), QString::fromUtf8(body)},
                    {QStringLiteral("editor"),
                     QVariantMap{{QStringLiteral("path"), path},
                                 {QStringLiteral("from"), 1},
                                 {QStringLiteral("to"), 1},
                                 {QStringLiteral("text"), QStringLiteral("int a = 1;")}}}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    QString user = lastUser();
    QVERIFY2(user.contains(QStringLiteral("Выделено:")), qPrintable(user));
    QVERIFY2(user.contains(QStringLiteral("целиком не приложен")), qPrintable(user));
    // Вторая строка есть только в полном тексте — его в этом ходу быть не должно.
    QVERIFY2(!user.contains(QStringLiteral("int b = 2;")), qPrintable(user));

    // Каретка без выделения: полный текст едет, иначе модели нечего читать.
    f.network.replies = {chatReply(QStringLiteral("ладно"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("что в файле?")},
                    {QStringLiteral("contextName"), QStringLiteral("foo.cpp")},
                    {QStringLiteral("contextText"), QString::fromUtf8(body)},
                    {QStringLiteral("editor"), QVariantMap{{QStringLiteral("path"), path},
                                                           {QStringLiteral("from"), 2},
                                                           {QStringLiteral("to"), 2},
                                                           {QStringLiteral("empty"), true}}}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    user = lastUser();
    QVERIFY2(user.contains(QStringLiteral("int b = 2;")), qPrintable(user));
    QVERIFY2(!user.contains(QStringLiteral("целиком не приложен")), qPrintable(user));
}

// Форматирование после правки: edit_file пишет файл, а выровнять тронутые
// строки агент просит у сервера — сразу, своим запросом rangeFormatting.
// Заглушка вставляет отступ в начало файла, тест проверяет, что правка
// форматирования легла на диск и что вызов завершился как успешный.
void TestChatController::editFileFormatsThroughServer()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("c.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("c.qml"), QByteArrayLiteral("int foo = 1;\n")) ==
            a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    // Прогрев: на холодном старте агент честно не ждёт форматирование.
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsRangeFormatting(a), 10000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("c.qml")},
                                        {QStringLiteral("find"), QStringLiteral("1")},
                                        {QStringLiteral("replace"), QStringLiteral("2")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("поправь единицу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("edit_file"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    // Правка инструмента + правка форматирования: заглушка вставляет четыре
    // пробела в начало файла.
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()), QStringLiteral("    int foo = 2;\n"));
    file.close();

    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_edit"));
    QVERIFY(tool.value(QStringLiteral("content"))
                .toString()
                .contains(QStringLiteral("отформатировано")));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// Автопроверка правки: после edit_file ошибки файла приходят в том же ответе
// инструмента, а не отдельным шагом `diagnostics` (TASKS.md). Срез берётся из
// панели «Проблемы» после pull-запроса того же вида, что у самого инструмента.
void TestChatController::editReportsNewDiagnostics()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("post.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("post.qml"), QByteArrayLiteral("int foo = 1;\n")) ==
            a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_PULL", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    DiagnosticsModel model;
    model.setRootPath(f.project.path());
    LspManager manager;
    manager.setProjectRoot(f.project.path());
    // Модель панели в приложении обновляет ApplicationController; в тесте его нет.
    QObject::connect(&manager, &LspManager::diagnostics, &model,
                     [&model](const QString &path, const QVariantList &items) {
                         model.setFileDiagnostics(path, items);
                     });
    f.chat->setLsp(&manager);
    f.chat->setDiagnostics(&model);

    // Прогрев: правке нужен живой сервер, а не «starting».
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsPullDiagnostics(a), 10000);
    // До правки проблем в модели нет — значит всё, что придёт после записи, новое.
    model.clearAll();

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("post.qml")},
                                        {QStringLiteral("find"), QStringLiteral("1")},
                                        {QStringLiteral("replace"), QStringLiteral("2")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("поправь")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("edit_file"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_edit"));
    const QString content = tool.value(QStringLiteral("content")).toString();
    QVERIFY2(content.contains(QStringLiteral("новых ошибок 1")), qPrintable(content));
    QVERIFY2(content.contains(QStringLiteral("post.qml")), qPrintable(content));

    // Второй заход: та же ошибка была в файле и до правки — новых нет.
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit2"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("post.qml")},
                                        {QStringLiteral("find"), QStringLiteral("2")},
                                        {QStringLiteral("replace"), QStringLiteral("3")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё раз")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    const QJsonObject tool2 =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_edit2"));
    const QString content2 = tool2.value(QStringLiteral("content")).toString();
    QVERIFY2(content2.contains(QStringLiteral("новых ошибок нет")), qPrintable(content2));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    f.chat->setDiagnostics(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_PULL");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// «Вернуть как было» в ленте шага: карточка правки помнит снимок прежнего
// текста (ai/FileHistory), кнопка возвращает файл к нему и после этого
// откатывать больше нечего — повторный вызов пуст, файл не тронут.
void TestChatController::editUndoRestoresPreviousText()
{
    ChatFixture f;
    const QString path = f.project.filePath(QStringLiteral("u.txt"));
    QVERIFY(writeFile(f.project, QStringLiteral("u.txt"), QByteArrayLiteral("old\n")) == path);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("u.txt")},
                                        {QStringLiteral("find"), QStringLiteral("old")},
                                        {QStringLiteral("replace"), QStringLiteral("new")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("замени")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("edit_file"));
    // Путь в роли — не просто признак: по нему QML рисует кнопку, а человек
    // видит, что именно откатится.
    QCOMPARE(f.role(row, ChatController::ToolUndoRole).toString(), QStringLiteral("u.txt"));
    QCOMPARE(readFileText(path), QStringLiteral("new\n"));

    const QString reverted = f.chat->revertToolWrite(row);
    QVERIFY2(reverted.contains(QStringLiteral("вернул")), qPrintable(reverted));
    QCOMPARE(readFileText(path), QStringLiteral("old\n"));
    QVERIFY(f.role(row, ChatController::ToolUndoRole).toString().isEmpty());
    QVERIFY(f.role(row, ChatController::ToolSummaryRole)
                .toString()
                .contains(QStringLiteral("возвращено")));

    // Снимок израсходован: повторный откат ничего не делает и ничего не портит.
    QVERIFY(f.chat->revertToolWrite(row).isEmpty());
    QCOMPARE(readFileText(path), QStringLiteral("old\n"));
}
// Правка своего вопроса: лента откатывается до строки вопроса, текст в ней
// заменяется, и ход начинается заново — второй пары «вопрос-ответ» в истории
// не появляется, а модели уходит именно исправленный вопрос.
void TestChatController::editQuestionRewindsTurn()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("первый ответ")),
                         chatReply(QStringLiteral("второй ответ"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("первый вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    const int afterFirst = f.chat->rowCount();
    QVERIFY(afterFirst >= 2);
    QCOMPARE(f.chat->questionText(0), QStringLiteral("первый вопрос"));
    // Не вопрос — нечего и править.
    QVERIFY(f.chat->questionText(afterFirst - 1).isEmpty());

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("исправленный вопрос")},
                                    {QStringLiteral("rewindRow"), 0}});
    QTRY_VERIFY(!f.chat->busy());

    // Строк столько же: хвост снят, а вторая пара не добавилась.
    QCOMPARE(f.chat->rowCount(), afterFirst);
    QCOMPARE(f.role(0, ChatController::KindRole).toString(), QStringLiteral("user"));
    QCOMPARE(f.role(0, ChatController::TextRole).toString(), QStringLiteral("исправленный вопрос"));
    // Ответ приезжает уже после busy = false: markdown разбирается в пуле.
    QTRY_COMPARE(f.role(afterFirst - 1, ChatController::TextRole).toString(),
                 QStringLiteral("второй ответ"));
    // Модели ушёл ровно один вопрос — исправленный.
    const QJsonArray sent = f.lastMessages();
    QCOMPARE(findMessage(sent, QStringLiteral("user"), QString())
                 .value(QStringLiteral("content"))
                 .toString(),
             QStringLiteral("исправленный вопрос"));
    int userRows = 0;
    for (int row = 0; row < f.chat->rowCount(); ++row) {
        if (f.role(row, ChatController::KindRole).toString() == QLatin1String("user"))
            ++userRows;
    }
    QCOMPARE(userRows, 1);
}

// «Ещё раз»: тот же вопрос без второй пары в ленте — строка вопроса остаётся
// одна, ответ перезаписывается, а не копится.
void TestChatController::retryQuestionKeepsOneRow()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("первый ответ")),
                         chatReply(QStringLiteral("второй ответ"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    const int afterFirst = f.chat->rowCount();

    QVERIFY(f.chat->retryQuestion(0));
    QTRY_VERIFY(!f.chat->busy());

    QCOMPARE(f.network.requests.size(), 2);
    QCOMPARE(f.chat->rowCount(), afterFirst);
    QCOMPARE(f.role(0, ChatController::TextRole).toString(), QStringLiteral("вопрос"));
    QTRY_COMPARE(f.role(afterFirst - 1, ChatController::TextRole).toString(),
                 QStringLiteral("второй ответ"));
    // Строку без вопроса откатывать некуда — «ещё раз» честно отказывает.
    QVERIFY(!f.chat->retryQuestion(afterFirst - 1));
}

// Вложения переживают перезапуск (TASKS.md, P2.6): в строке и в файле треда
// лежат пути и размеры, а не байты, поэтому картинка читается с диска заново.
// Проверяется три входа: ход с вложением, «ещё раз» не у последнего вопроса и
// «ещё раз» после переоткрытия разговора.
void TestChatController::attachmentsSurviveRestart()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    const QString imagePath = f.project.filePath(QStringLiteral("shot.png"));
    QVERIFY(testImage(64, 64).save(imagePath, "PNG"));
    f.chat->setVision(true);

    // Сколько раз картинка реально уехала частями content.
    const auto imageParts = [](const QJsonArray &messages) {
        int count = 0;
        for (const QJsonValue &value : messages) {
            const QJsonArray parts =
                value.toObject().value(QStringLiteral("content")).toArray();
            for (const QJsonValue &part : parts) {
                if (part.toObject().value(QStringLiteral("type")).toString() ==
                    QLatin1String("image_url"))
                    ++count;
            }
        }
        return count;
    };

    f.network.replies = {chatReply(QStringLiteral("первый ответ")),
                         chatReply(QStringLiteral("второй ответ")),
                         chatReply(QStringLiteral("третий ответ")),
                         chatReply(QStringLiteral("четвёртый ответ"))};
    const QVariantMap attachment{{QStringLiteral("name"), QStringLiteral("shot.png")},
                                 {QStringLiteral("path"), imagePath},
                                 {QStringLiteral("type"), QStringLiteral("image")},
                                 {QStringLiteral("width"), 64},
                                 {QStringLiteral("height"), 64},
                                 {QStringLiteral("tokens"), 1200}};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что на картинке")},
                                    {QStringLiteral("attachments"),
                                     QVariantList{attachment}}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(imageParts(f.lastMessages()), 1);

    // Второй вопрос без вложений: строка первого вопроса перестала быть последней.
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("а теперь без картинки")}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(imageParts(f.lastMessages()), 0);

    // «Ещё раз» не у последнего вопроса: картинки берутся из самой строки.
    QVERIFY(f.chat->retryQuestion(0));
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(imageParts(f.lastMessages()), 1);

    // В файле треда — путь, а не байты: иначе разговор с картинкой весил бы
    // мегабайты, а откат первого вопроса стал бы невозможен после перезапуска.
    QVERIFY(f.chat->saveThread());
    const QString id = f.chat->threadId();
    bool foundThread = false;
    for (QDirIterator walk(history.path(), {QStringLiteral("*.json")}, QDir::Files,
                           QDirIterator::Subdirectories);
         walk.hasNext();) {
        QFile file(walk.next());
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray json = file.readAll();
        if (!json.contains("shot.png"))
            continue;
        foundThread = true;
        QVERIFY(!json.contains("base64"));
    }
    QVERIFY(foundThread);

    // Перезапуск: тот же файл, пустая лента в памяти — «ещё раз» из треда.
    f.chat->newThread();
    QVERIFY(f.chat->openThread(id));
    // Чипы в пузыре вопроса: роль отдаёт вложения строки, а не композера —
    // у картинки есть превью, у файла оно пустое (чип покажет имя).
    const QVariantList chips = f.role(0, ChatController::AttachmentsRole).toList();
    QCOMPARE(chips.size(), 1);
    const QVariantMap chip = chips.first().toMap();
    QCOMPARE(chip.value(QStringLiteral("name")).toString(), QStringLiteral("shot.png"));
    QVERIFY(chip.value(QStringLiteral("image")).toBool());
    QVERIFY(chip.value(QStringLiteral("previewUrl")).toString().startsWith(
        QStringLiteral("file://")));
    QVERIFY(f.chat->retryQuestion(0));
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(imageParts(f.lastMessages()), 1);
    // Индикатор хода знает цену вложений до ответа сервера — оценка из строки.
    QVERIFY(f.chat->turnUsageText().contains(QStringLiteral("1200")));

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Ход, оборванный перезапуском (TASKS.md, P2.6): в файле треда остаётся рабочий
// диалог шага, поэтому продолжение идёт с того же места — сделанный вызов не
// повторяется и второго вопроса в ленте не появляется.
void TestChatController::resumeTurnContinuesInterruptedTurn()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    QString threadId;
    {
        ChatFixture f;
        QVERIFY(!writeFile(f.project, QStringLiteral("a.txt"), QByteArrayLiteral("hello\n"))
                     .isEmpty());
        // Первый шаг — вызов инструмента, второй запрос висит: так выглядит
        // оборванный ход (аналог падения — процесса-владельца больше нет).
        FakeReplySpec hang;
        hang.hang = true;
        f.network.replies = {chatReply(QString(),
                                       {toolCall(QStringLiteral("call_read"),
                                                 QStringLiteral("read_file"),
                                                 QJsonObject{{QStringLiteral("path"),
                                                              QStringLiteral("a.txt")}})}),
                             hang};
        f.chat->sendRequest(QVariantMap{{QStringLiteral("text"),
                                         QStringLiteral("прочитай a.txt")}});
        // Второй запрос ушёл — первый шаг закрыт целиком (вызов и ответ на него).
        QTRY_COMPARE(f.network.requests.size(), 2);
        QVERIFY(lastToolRow(*f.chat) > 0);
        QVERIFY(f.chat->busy());
        // Именно так ход и попадает на диск в бою: на границе шага (postStep).
        QVERIFY(f.chat->saveThread());
        threadId = f.chat->threadId();
    }

    // Перезапуск: другой контроллер, тот же файл треда и тот же каталог истории.
    ChatFixture g;
    QVERIFY(g.chat->openThread(threadId));
    QVERIFY(g.chat->resumeAvailable());
    QVERIFY2(g.chat->resumeHint().contains(QStringLiteral("1")), qPrintable(g.chat->resumeHint()));
    // Идущий ход продолжать нельзя — только оборванный.
    QVERIFY(!g.chat->busy());

    g.network.replies = {chatReply(QStringLiteral("готово"))};
    QVERIFY(g.chat->resumeTurn());
    QVERIFY(!g.chat->resumeAvailable());
    QTRY_VERIFY(!g.chat->busy());

    // Модели ушёл тот же рабочий диалог: её вызов и ответ инструмента — без
    // второго вопроса и без повторного чтения файла.
    const QJsonArray sent = g.lastMessages();
    const QJsonObject tool = findMessage(sent, QStringLiteral("tool"),
                                         QStringLiteral("call_read"));
    QVERIFY(!tool.isEmpty());
    QVERIFY(tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("hello")));
    bool callBack = false;
    for (const QJsonValue &value : sent) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() != QLatin1String("assistant"))
            continue;
        if (!message.value(QStringLiteral("tool_calls")).toArray().isEmpty())
            callBack = true;
    }
    QVERIFY(callBack);
    QCOMPARE(findMessage(sent, QStringLiteral("user"), QString())
                 .value(QStringLiteral("content"))
                 .toString(),
             QStringLiteral("прочитай a.txt"));
    QTRY_VERIFY(g.chat->debugDumpFeed().contains(QStringLiteral("готово")));

    // Ход дошёл до ответа — продолжать в нём больше нечего, и в файл он тоже
    // больше не пишется.
    QTRY_VERIFY(g.chat->rowCount() > 0);
    QVERIFY(g.chat->saveThread());
    QVERIFY(!g.chat->resumeAvailable());
    bool turnInFile = false;
    for (QDirIterator walk(history.path(), {QStringLiteral("*.json")}, QDir::Files,
                           QDirIterator::Subdirectories);
         walk.hasNext();) {
        QFile file(walk.next());
        QVERIFY(file.open(QIODevice::ReadOnly));
        if (file.readAll().contains("\"turn\""))
            turnInFile = true;
    }
    QVERIFY(!turnInFile);

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Ревизия правок хода: список того, что тронул ход, дифф «на диске» против
// снимка и откат всего хода. Честная граница проверяется отдельно: снимок один
// на файл, поэтому после отката список пуст.
void TestChatController::turnWritesListAndRevert()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    const QString path = f.project.filePath(QStringLiteral("t.txt"));
    QVERIFY(writeFile(f.project, QStringLiteral("t.txt"), QByteArrayLiteral("old\n")) == path);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("t.txt")},
                                        {QStringLiteral("find"), QStringLiteral("old")},
                                        {QStringLiteral("replace"), QStringLiteral("new")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("замени")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(readFileText(path), QStringLiteral("new\n"));

    const QVariantList writes = f.chat->turnWrites();
    QCOMPARE(writes.size(), 1);
    const QVariantMap write = writes.first().toMap();
    QCOMPARE(write.value(QStringLiteral("path")).toString(), QStringLiteral("t.txt"));

    // Дифф — readonly-просмотр для панели: снимок «old» против диска «new».
    const QString diff = f.chat->turnWriteDiff(write.value(QStringLiteral("row")).toInt());
    QVERIFY2(diff.contains(QStringLiteral("new")), qPrintable(diff));
    QVERIFY2(diff.contains(QStringLiteral("old")), qPrintable(diff));

    const QString reverted = f.chat->revertTurnWrites();
    QVERIFY2(reverted.contains(QStringLiteral("вернул")), qPrintable(reverted));
    QCOMPARE(readFileText(path), QStringLiteral("old\n"));
    // Снимок израсходован: список правок хода пуст, второй откат нечего делать.
    QVERIFY(f.chat->turnWrites().isEmpty());
    QVERIFY(f.chat->revertTurnWrites().contains(QStringLiteral("нечего")));

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Дифф прямо в ленте (TASKS.md, «Чат»): та же строка, что у панели «Правки
// хода», но у самой карточки шага — и «оставить как есть» без правки файла.
void TestChatController::toolDiffOpensAndAccepts()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    const QString path = f.project.filePath(QStringLiteral("t.txt"));
    QVERIFY(writeFile(f.project, QStringLiteral("t.txt"), QByteArrayLiteral("old\n")) == path);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("t.txt")},
                                        {QStringLiteral("find"), QStringLiteral("old")},
                                        {QStringLiteral("replace"), QStringLiteral("new")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("замени")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    // По умолчанию блок спрятан: дифф читает файл с диска, а не бесплатен.
    QCOMPARE(f.role(row, ChatController::ToolDiffRole).toString(), QString());

    // Первый клик — открыть, второй — закрыть: состояние живёт в модели.
    const QString diff = f.chat->toggleToolDiff(row);
    QVERIFY2(diff.contains(QStringLiteral("new")), qPrintable(diff));
    QVERIFY2(diff.contains(QStringLiteral("old")), qPrintable(diff));
    QCOMPARE(f.role(row, ChatController::ToolDiffRole).toString(), diff);
    QCOMPARE(f.chat->toggleToolDiff(row), QString());
    QCOMPARE(f.role(row, ChatController::ToolDiffRole).toString(), QString());

    // «Оставить как есть» — решение человека, а не правка файла: снимок
    // забывается, откат по этой карточке больше не предлагается.
    f.chat->toggleToolDiff(row);
    QVERIFY2(f.chat->acceptToolWrite(row).contains(QStringLiteral("оставил")), "нет итога");
    QCOMPARE(f.role(row, ChatController::ToolUndoRole).toString(), QString());
    QCOMPARE(f.role(row, ChatController::ToolDiffRole).toString(), QString());
    QVERIFY(f.role(row, ChatController::ToolSummaryRole).toString()
                .contains(QStringLiteral("оставлено")));
    QCOMPARE(readFileText(path), QStringLiteral("new\n"));
    QVERIFY(f.chat->turnWrites().isEmpty());
    // И диффа, и откатa больше нет: снимок израсходован решением, а не правкой.
    QCOMPARE(f.chat->toggleToolDiff(row), QString());
    QVERIFY(f.chat->revertToolWrite(row).isEmpty());

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Поиск по переписке: по строке на совпадение, с окном вокруг него и
// подсветкой. Пустой запрос — пустой список: «искать всё» — это не поиск.
void TestChatController::searchFindsMessagesInFeed()
{
    ChatFixture f;
    f.chat->debugAppend(QStringLiteral("user"), QStringLiteral("где чинится падение?"));
    f.chat->debugAppend(QStringLiteral("tool"),
                        QStringLiteral("строка без совпадения\n"
                                       "  int Broken(void) { return 1; }  \n"));
    f.chat->debugAppend(QStringLiteral("assistant"), QStringLiteral("в функции <Broken>"));

    QVERIFY(f.chat->searchMessages(QString()).isEmpty());
    QVERIFY(f.chat->searchMessages(QStringLiteral("   ")).isEmpty());
    QVERIFY(f.chat->searchMessages(QStringLiteral("нет-такого")).isEmpty());

    const QVariantList hits = f.chat->searchMessages(QStringLiteral("broken"));
    QCOMPARE(hits.size(), 2);
    const QVariantMap first = hits.at(0).toMap();
    // Номер строки — как у ленты: по нему QML прокручивает к найденному.
    QCOMPARE(first.value(QStringLiteral("row")).toInt(), 1);
    QCOMPARE(first.value(QStringLiteral("kind")).toString(), QStringLiteral("tool"));
    // Отступы срезаны, совпадение — внутри строки, а не в её начале.
    QCOMPARE(first.value(QStringLiteral("snippet")).toString(),
             QStringLiteral("int Broken(void) { return 1; }"));
    QVERIFY(first.value(QStringLiteral("html")).toString()
                .contains(QStringLiteral("<b>Broken</b>")));

    // «<» в тексте экранируется: подсветка не должна превращаться в разметку
    // из чужого ответа.
    const QVariantMap second = hits.at(1).toMap();
    QCOMPARE(second.value(QStringLiteral("row")).toInt(), 2);
    const QString html = second.value(QStringLiteral("html")).toString();
    QVERIFY2(html.contains(QStringLiteral("&lt;")), qPrintable(html));
    QVERIFY2(!html.contains(QStringLiteral("<Broken>")), qPrintable(html));

    // Длинная строка обрезается окном вокруг совпадения: в минифицированном
    // коде начало строки совпадения не показывает.
    f.chat->debugAppend(QStringLiteral("tool"),
                        QString(200, QLatin1Char('a')) + QStringLiteral("Needle")
                            + QString(200, QLatin1Char('b')));
    const QVariantList longHits = f.chat->searchMessages(QStringLiteral("needle"));
    QCOMPARE(longHits.size(), 1);
    const QString snippet = longHits.first().toMap().value(QStringLiteral("snippet")).toString();
    QVERIFY2(snippet.size() <= 122, qPrintable(snippet));
    QVERIFY2(snippet.contains(QStringLiteral("Needle")), qPrintable(snippet));
    QVERIFY2(snippet.startsWith(QStringLiteral("…")), qPrintable(snippet));
    QVERIFY2(snippet.endsWith(QStringLiteral("…")), qPrintable(snippet));
}

// Правила проекта: AGENTS.md в корне едет в system, а не в историю, и стоит
// после режима и доступа — файл не может включить запись в режиме «Вопрос».
void TestChatController::agentsRulesTravelInSystem()
{
    ChatFixture f;
    const QString rule = QStringLiteral("Собирать только через cmake --build build.");
    QVERIFY(writeFile(f.project, QStringLiteral("AGENTS.md"), rule.toUtf8() + "\n") ==
            f.project.filePath(QStringLiteral("AGENTS.md")));

    f.network.replies = {chatReply(QStringLiteral("ок"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(!f.chat->busy());

    const QJsonObject system = findMessage(f.lastMessages(), QStringLiteral("system"), QString());
    const QString text = system.value(QStringLiteral("content")).toString();
    QVERIFY2(text.contains(rule), qPrintable(text));
    QVERIFY(text.contains(QStringLiteral("главнее режим и доступ")));
    // Режим и доступ по-прежнему впереди правил: файл их не заменяет.
    QVERIFY(text.indexOf(QStringLiteral("Доступ полный")) < text.indexOf(rule));

    // Файла нет — и блока правил в system тоже нет, без пустой шапки.
    QVERIFY(QFile::remove(f.project.filePath(QStringLiteral("AGENTS.md"))));
    f.network.replies = {chatReply(QStringLiteral("ок"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё")}});
    QTRY_VERIFY(!f.chat->busy());
    const QString next = findMessage(f.lastMessages(), QStringLiteral("system"), QString())
                             .value(QStringLiteral("content"))
                             .toString();
    QVERIFY(!next.contains(QStringLiteral("Правила проекта")));
}

// Треды: разговор — файл в каталоге истории. Новый разговор сохраняет прежний,
// переключение возвращает его ленту, заголовок берётся из первого вопроса, а
// итог токенов считается по строкам, а не по текущему ходу.
void TestChatController::threadsSwitchAndPersist()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("ответ один")),
                         chatReply(QStringLiteral("ответ два"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("первый вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    const int rowsOfFirst = f.chat->rowCount();
    const QString firstId = f.chat->threadId();
    QVERIFY(!firstId.isEmpty());
    QCOMPARE(f.chat->threadTitle(), QStringLiteral("первый вопрос"));
    // Итог по треду — сумма по строкам вопросов: 100 вход + 10 выход из заглушки.
    QCOMPARE(f.chat->threadUsageText(), QStringLiteral("тред: 110 ток."));
    QVERIFY(f.chat->saveThread());

    // Новый разговор: лента пустая, прежний лежит в списке.
    f.chat->newThread();
    QCOMPARE(f.chat->rowCount(), 0);
    QVERIFY(f.chat->threadId().isEmpty());
    const QVariantList threads = f.chat->threads();
    QCOMPARE(threads.size(), 1);
    const QVariantMap meta = threads.first().toMap();
    QCOMPARE(meta.value(QStringLiteral("id")).toString(), firstId);
    QCOMPARE(meta.value(QStringLiteral("title")).toString(), QStringLiteral("первый вопрос"));
    QCOMPARE(meta.value(QStringLiteral("tokens")).toInt(), 110);

    // Второй разговор — отдельным файлом, а не поверх первого.
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("второй вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(f.chat->threadId() != firstId);
    QVERIFY(f.chat->saveThread());
    QCOMPARE(f.chat->threads().size(), 2);

    // Переключение возвращает ленту первого разговора целиком.
    QVERIFY(f.chat->openThread(firstId));
    QCOMPARE(f.chat->rowCount(), rowsOfFirst);
    QCOMPARE(f.role(0, ChatController::TextRole).toString(), QStringLiteral("первый вопрос"));
    QCOMPARE(f.chat->threadTitle(), QStringLiteral("первый вопрос"));
    QCOMPARE(f.chat->threadUsageText(), QStringLiteral("тред: 110 ток."));
    // Ход не идёт: цена хода у перечитанного разговора своя и нулевая.
    QCOMPARE(f.chat->turnUsageText(), QString());

    // Удаление: файла больше нет, и открыть его нельзя.
    QVERIFY(f.chat->removeThread(firstId));
    QCOMPARE(f.chat->rowCount(), 0);
    QVERIFY(!f.chat->openThread(firstId));

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}
// Поиск по разговорам: заголовок и текст строк одного файла — поэтому ищет
// контроллер, а список разговоров остаётся тем же списком.
void TestChatController::searchThreadsByText()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("про полимеры")),
                         chatReply(QStringLiteral("про другое")),
                         chatReply(QStringLiteral("про третье"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("первый вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    // Текст ответа пишется после разбора markdown в пуле агента: к моменту
    // «ход кончился» строка уже есть, а текст в ней ещё пуст — ждём его, иначе
    // на диск уйдёт пустой ответ.
    QTRY_VERIFY(f.chat->rowCount() > 1);
    QTRY_VERIFY(!f.role(1, ChatController::TextRole).toString().isEmpty());
    QVERIFY(f.chat->saveThread());
    const QString firstId = f.chat->threadId();
    f.chat->newThread();
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("второй вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    QTRY_VERIFY(f.chat->rowCount() > 1);
    QTRY_VERIFY(!f.role(1, ChatController::TextRole).toString().isEmpty());
    QVERIFY(f.chat->saveThread());
    const QString secondId = f.chat->threadId();

    // Пустой запрос — не поиск: список остаётся списком.
    QCOMPARE(f.chat->searchThreads(QStringLiteral("  ")).size(), 2);
    QVERIFY(f.chat->searchThreads(QStringLiteral("нет-такого")).isEmpty());

    // Совпадение в тексте ответа: разговор найден вместе со строкой ленты,
    // на которой его открывать.
    const QVariantList byText = f.chat->searchThreads(QStringLiteral("полимер"));
    QCOMPARE(byText.size(), 1);
    const QVariantMap textHit = byText.first().toMap();
    QCOMPARE(textHit.value(QStringLiteral("id")).toString(), firstId);
    QCOMPARE(textHit.value(QStringLiteral("row")).toInt(), 1);
    QVERIFY(textHit.value(QStringLiteral("snippet")).toString()
                .contains(QStringLiteral("полимер")));

    // Совпадение в тексте первого вопроса второго разговора — тоже строка 0.
    const QVariantList byPrompt = f.chat->searchThreads(QStringLiteral("второй"));
    QCOMPARE(byPrompt.size(), 1);
    QCOMPARE(byPrompt.first().toMap().value(QStringLiteral("id")).toString(), secondId);
    QCOMPARE(byPrompt.first().toMap().value(QStringLiteral("row")).toInt(), 0);

    // Заголовок и текст расходятся после «правки вопроса»: заголовок остаётся
    // от первого вопроса, а строка уже другая. Тогда разговор находится по
    // заголовку, и строки для перехода нет (−1) — открывается начало.
    QVERIFY(f.chat->openThread(firstId));
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"),
                                     QStringLiteral("совсем другой вопрос")},
                                    {QStringLiteral("rewindRow"), 0}});
    QTRY_VERIFY(!f.chat->busy());
    QTRY_VERIFY(!f.role(1, ChatController::TextRole).toString().isEmpty());
    QVERIFY(f.chat->saveThread());
    const QVariantList byTitle = f.chat->searchThreads(QStringLiteral("первый"));
    QCOMPARE(byTitle.size(), 1);
    const QVariantMap titleHit = byTitle.first().toMap();
    QCOMPARE(titleHit.value(QStringLiteral("id")).toString(), firstId);
    QCOMPARE(titleHit.value(QStringLiteral("row")).toInt(), -1);
    QVERIFY(titleHit.value(QStringLiteral("snippet")).toString()
                .contains(QStringLiteral("заголовке")));

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// rename_symbol — три шага: подготовка, правки у сервера, запись на диск.
// Проверяется и то, что правки легли именно в файл, а не только в карточку:
// модель после ответа работает с диском как с источником истины.
void TestChatController::renameSymbolWritesFiles()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("a.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("a.qml"),
                      QByteArrayLiteral("int foo = 1;\nint bar = foo;\n")) == a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsRename(a), 10000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_rename"), QStringLiteral("rename_symbol"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("a.qml")},
                                        {QStringLiteral("line"), 1},
                                        {QStringLiteral("character"), 5},
                                        {QStringLiteral("new_name"), QStringLiteral("qux")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("переименуй foo в qux")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("rename_symbol"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("qux")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("a.qml")), qPrintable(card));

    // Правка на диске: заглушка меняет первое имя в строке 0.
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(file.readAll());
    file.close();
    QCOMPARE(text, QStringLiteral("int qux = 1;\nint bar = foo;\n"));

    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_rename"));
    QVERIFY(tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("qux")));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// prepareRename с null — «переименовать нельзя»: вызов обязан закончиться
// ошибкой с причиной, а не «правок нет» и не записью вслепую.
void TestChatController::renameSymbolRefusesWhenServerSaysNo()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("b.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("b.qml"), QByteArrayLiteral("int foo = 1;\n")) ==
            a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsRename(a), 10000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_rename"), QStringLiteral("rename_symbol"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("b.qml")},
                                        {QStringLiteral("line"), 1},
                                        // Колонка 100 — то самое «нельзя» (0-based 99).
                                        {QStringLiteral("character"), 100},
                                        {QStringLiteral("new_name"), QStringLiteral("qux")}})}),
        chatReply(QStringLiteral("не вышло"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("переименуй")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("rename_symbol"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    QVERIFY(f.role(row, ChatController::TextRole).toString().contains(QStringLiteral("нельзя")));

    // Файл не тронут: отказ до правок.
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()), QStringLiteral("int foo = 1;\n"));
    file.close();

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// code_action — два ответа сервера подряд, как у rename: без index агент
// получает список действий с номерами, с index — применяет выбранное. Проверяется
// и то, что правки легли в файл, и что недоступное действие честно помечено.
void TestChatController::codeActionListsThenApplies()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("act.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("act.qml"), QByteArrayLiteral("int foo = 1;\n")) ==
            a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsCodeActions(a), 10000);

    // Три ответа модели: список, применение выбранного номера и итог.
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_actions"), QStringLiteral("code_action"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("act.qml")},
                                        {QStringLiteral("line"), 1}})}),
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_apply"), QStringLiteral("code_action"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("act.qml")},
                                        {QStringLiteral("line"), 1},
                                        {QStringLiteral("index"), 1}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("поправь ошибку в act.qml")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 30000);

    // Список: номера с 1 (по ним и повторяют вызов) и причина недоступности
    // второго действия — без неё модель тыкала бы в него вслепую.
    const QJsonObject listed =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_actions"));
    const QString listText = listed.value(QStringLiteral("content")).toString();
    QVERIFY2(listText.contains(QStringLiteral("1. Добавить #include <cstdio> [quickfix]")),
             qPrintable(listText));
    QVERIFY2(listText.contains(QStringLiteral("недоступно: нужен C++20")), qPrintable(listText));
    QVERIFY2(listText.contains(QStringLiteral("повтори вызов с index")), qPrintable(listText));

    // Применение: правка сервера на диске, а не только в карточке.
    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("code_action"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()),
             QStringLiteral("#include <cstdio>\nint foo = 1;\n"));
    file.close();

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// call_hierarchy — «кто это зовёт»: обратный ход к find_references. Заглушка
// отдаёт один вызывающий символ с двумя местами вызова; в карточке должны быть
// имя символа, имя вызывающего и строка ВЫЗОВА (из fromRanges), а не строка
// объявления вызывающего.
void TestChatController::callHierarchyFindsCallers()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("call.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("call.qml"),
                      QByteArrayLiteral("function foo() {}\nfunction caller() {\n")) == a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsCallHierarchy(a), 10000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_hier"), QStringLiteral("call_hierarchy"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("call.qml")},
                                        {QStringLiteral("line"), 1},
                                        {QStringLiteral("character"), 10}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("кто зовёт foo")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 30000);

    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_hier"));
    const QString text = message.value(QStringLiteral("content")).toString();
    QVERIFY2(text.contains(QStringLiteral("символ: foo (function)")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("вызовов: 1")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("bar")), qPrintable(text));
    // Строка 6 (с 1) — место вызова из fromRanges; строка 2 было бы объявление.
    QVERIFY2(text.contains(QStringLiteral("call.qml:6")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("зовёт 2 раз")), qPrintable(text));

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(),
             QStringLiteral("call_hierarchy"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// Второе направление того же инструмента: direction=outgoing возвращает не
// вызывающих, а тех, кого зовёт сам символ. Разбор ответа другой (to вместо
// from), поэтому проверяется отдельно: строка — из fromRanges, а не из
// объявления вызываемого.
void TestChatController::callHierarchyFindsCallees()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("call.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("call.qml"),
                      QByteArrayLiteral("function foo() { baz() }\nfunction baz() {}\n")) == a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsCallHierarchy(a), 10000);
    QVERIFY(manager.supportsOutgoingCalls(a));

    f.network.replies = {
        chatReply(
            QString(),
            {toolCall(QStringLiteral("call_out"), QStringLiteral("call_hierarchy"),
                      QJsonObject{{QStringLiteral("path"), QStringLiteral("call.qml")},
                                  {QStringLiteral("line"), 1},
                                  {QStringLiteral("character"), 10},
                                  {QStringLiteral("direction"), QStringLiteral("outgoing")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("кого зовёт foo")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 30000);

    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_out"));
    const QString text = message.value(QStringLiteral("content")).toString();
    QVERIFY2(text.contains(QStringLiteral("символ: foo (function)")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("исходящих вызовов: 1")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("baz")), qPrintable(text));
    // Строка 7 (с 1) — место вызова из fromRanges; 4 было бы объявление baz.
    QVERIFY2(text.contains(QStringLiteral("call.qml:7")), qPrintable(text));

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// Сервер объявил только incomingCalls: второе направление должно отказать
// словами, а не вернуть пустой список («никого не зовёт»).
void TestChatController::callHierarchyRefusesMissingDirection()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("call.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("call.qml"),
                      QByteArrayLiteral("function foo() {}\n")) == a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_STUB_NO_OUT", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsIncomingCalls(a), 10000);
    QVERIFY(!manager.supportsOutgoingCalls(a));

    f.network.replies = {
        chatReply(
            QString(),
            {toolCall(QStringLiteral("call_out"), QStringLiteral("call_hierarchy"),
                      QJsonObject{{QStringLiteral("path"), QStringLiteral("call.qml")},
                                  {QStringLiteral("line"), 1},
                                  {QStringLiteral("direction"), QStringLiteral("outgoing")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("кого зовёт foo")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 30000);

    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_out"));
    const QString text = message.value(QStringLiteral("content")).toString();
    QVERIFY2(text.contains(QStringLiteral("не умеет искать исходящие вызовы")), qPrintable(text));

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_STUB_NO_OUT");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// diagnostics — срез модели в UI-потоке: запроса к серверу нет, ошибки уже
// пришли push-ом. Проверяется, что до модели дошли строки, а не голая «нет»,
// и что отбор по файлу работает.
void TestChatController::diagnosticsReachModel()
{
    ChatFixture f;
    DiagnosticsModel model;
    model.setRootPath(f.project.path());
    const QString a = f.project.filePath(QStringLiteral("a.cpp"));
    // Строки и колонки — LSP-координаты (с нуля), как их прислал бы сервер.
    model.setFileDiagnostics(
        a,
        QVariantList{QVariantMap{{QStringLiteral("line"), 2},
                                 {QStringLiteral("character"), 4},
                                 {QStringLiteral("severity"), 1},
                                 {QStringLiteral("message"), QStringLiteral("нет такой функции")},
                                 {QStringLiteral("source"), QStringLiteral("clangd")}}});
    f.chat->setDiagnostics(&model);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_diag"), QStringLiteral("diagnostics"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("a.cpp")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что сломалось?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("diagnostics"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    // Строка с 1, источник в скобках — то, что нужно модели, чтобы понять,
    // чей сервер это сказал.
    QVERIFY2(card.contains(QStringLiteral("a.cpp:3: ошибка: нет такой функции (clangd)")),
             qPrintable(card));
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_diag"));
    QVERIFY(tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("ошибок 1")));

    // Файл без диагностики — честное «проблем нет», а не пустая карточка и не
    // ошибка инструмента: сервер просто ничего не говорил про этот файл.
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_clean"), QStringLiteral("diagnostics"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("b.cpp")}})}),
        chatReply(QStringLiteral("чисто"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("а b.cpp?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    const int cleanRow = lastToolRow(*f.chat);
    QVERIFY(cleanRow >= 0);
    QCOMPARE(f.role(cleanRow, ChatController::ToolOkRole).toBool(), true);
    QVERIFY2(f.role(cleanRow, ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("b.cpp: проблем нет")),
             qPrintable(f.role(cleanRow, ChatController::TextRole).toString()));

    f.chat->setDiagnostics(nullptr);
}

// Диагностика по запросу: агент пишет файлы мимо редактора, а clangd 3.17 push
// после такой правки не шлёт — поэтому ветка `diagnostics` сначала спрашивает
// сервер сама и ждёт ответа (не дольше kDiagnosticsTimeoutMs), и только потом
// отдаёт срез модели.
void TestChatController::diagnosticsPullsFromServer()
{
    ChatFixture f;
    DiagnosticsModel model;
    model.setRootPath(f.project.path());
    const QString a = f.project.filePath(QStringLiteral("pull.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("pull.qml"),
                      QByteArrayLiteral("int foo = 1;\nint bar = 2;\n")) == a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_PULL", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    // Модель панели в приложении обновляет ApplicationController; в тесте его
    // нет, поэтому сигнал менеджера ведём в модель сами — так же, как это
    // делает агент в бою.
    QObject::connect(&manager, &LspManager::diagnostics, &model,
                     [&model](const QString &path, const QVariantList &items) {
                         model.setFileDiagnostics(path, items);
                     });
    f.chat->setLsp(&manager);
    f.chat->setDiagnostics(&model);

    // Холодный старт: без открытого документа спросить некого.
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsPullDiagnostics(a), 10000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_pull"), QStringLiteral("diagnostics"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("pull.qml")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что с ошибками?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    // Ошибка пришла из ответа на запрос, а не из push: заглушка push шлёт —
    // сразу после ответа на workspace/configuration, — но вызов агента ждёт
    // pullDiagnostics (строка 1 в push, строка 2 в ответе на запрос).
    QCOMPARE(model.count(), 1);
    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("diagnostics"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("pull.qml:2: ошибка")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("ошибок 1")), qPrintable(card));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    f.chat->setDiagnostics(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_PULL");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// web_answer — свой асинхронный путь: не QProcess, а QNetworkReply, и шаг
// продолжается из его finished. Проверяем, что тело Instant Answer дошло до
// модели tool-сообщением с тем же id, а в ленту легла разобранная карточка.
void TestChatController::webAnswerReachesModel()
{
    ChatFixture f;
    const QJsonObject instant{
        {QStringLiteral("Heading"), QStringLiteral("Qt")},
        {QStringLiteral("AbstractText"), QStringLiteral("Кроссплатформенный фреймворк.")},
        {QStringLiteral("AbstractURL"), QStringLiteral("https://ru.wikipedia.org/wiki/Qt")}};
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_web"), QStringLiteral("web_answer"),
                            QJsonObject{{QStringLiteral("query"), QStringLiteral("qt")}})}),
        QString::fromUtf8(QJsonDocument(instant).toJson(QJsonDocument::Compact)),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что такое Qt?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    int row = -1;
    for (int i = f.chat->rowCount() - 1; i >= 0; --i) {
        if (f.role(i, ChatController::KindRole).toString() == QLatin1String("tool")) {
            row = i;
            break;
        }
    }
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("web_answer"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("Кроссплатформенный фреймворк.")), qPrintable(card));

    // Следующий запрос обязан увидеть tool-сообщение с тем же id: иначе сервер
    // ответит «assistant message with tool_calls missing».
    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_web"));
    QVERIFY(!message.isEmpty());
    QVERIFY(message.value(QStringLiteral("content"))
                .toString()
                .contains(QStringLiteral("мгновенный ответ")));

    // Схема при полном доступе объявляет сетевые инструменты — иначе модель
    // о них не знает, сколько бы кода ни было в контроллере.
    const QJsonArray tools = f.lastRequest().value(QStringLiteral("tools")).toArray();
    QVERIFY(toolNames(tools).contains(QStringLiteral("web_answer")));
    QVERIFY(toolNames(tools).contains(QStringLiteral("web_fetch")));
}

// ── Транспорт сети: страница, код ответа, редирект, потолки, права ───────────
// Транспорт — единственное место сетевых инструментов, которое до сих пор не
// было покрыто: проверки адреса и разбор HTML живут в TestWebTools, а что
// делает handleWebReply с настоящим ответом сервера — видно только здесь.
void TestChatController::webFetchReturnsPageText()
{
    ChatFixture f;
    FakeReplySpec page{
        QStringLiteral("<html><head><title>Т</title></head><body><h1>Заголовок</h1>"
                       "<script>var x = 1;</script><p>Первый абзац &amp; хвост</p></body></html>")};
    page.contentType = QStringLiteral("text/html; charset=utf-8");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/a")}})}),
        page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("web_fetch"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    // Шапка: адрес, код, тип. Без неё модель гадает по обрывку текста.
    QVERIFY2(card.contains(QStringLiteral("url: https://example.com/a")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("http: 200")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("тип: text/html; charset=utf-8")), qPrintable(card));
    // HTML разобран в текст: ни разметки, ни скриптов в выводе нет.
    QVERIFY2(card.contains(QStringLiteral("Первый абзац & хвост")), qPrintable(card));
    QVERIFY(!card.contains(QStringLiteral("var x")));
    QVERIFY(!card.contains(QStringLiteral("<h1>")));

    // GET ушёл по адресу инструмента; в очереди адресов он второй (первый —
    // запрос шага, третий — продолжение шага после инструмента).
    QCOMPARE(f.network.urls.size(), 3);
    QCOMPARE(f.network.urls.at(1).toString(), QStringLiteral("https://example.com/a"));
}

// Ссылка с пробелом в пути («…/Qt (framework)») доходит до сервера: раньше
// строгий разбор адреса отвергал её до запроса. В сеть уходит канонический
// адрес с %20 — тот же, который проверили (checkUrl отдаёт его наружу).
void TestChatController::webFetchEncodesPathWithSpace()
{
    ChatFixture f;
    FakeReplySpec page{QStringLiteral("<html><body><p>страница</p></body></html>")};
    page.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                            QJsonObject{{QStringLiteral("url"),
                                         QStringLiteral("https://example.com/Qt (framework)")}})}),
        page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    QCOMPARE(f.network.urls.size(), 3);
    // Сравниваем кодированный вид: QUrl::toString() пробел раскодирует.
    QCOMPARE(QString::fromUtf8(f.network.urls.at(1).toEncoded()),
             QStringLiteral("https://example.com/Qt%20(framework)"));
}

// Страница с 404 — всё ещё текст для модели, но зелёной карточка быть не должна.
void TestChatController::webFetchKeepsHttpError()
{
    ChatFixture f;
    FakeReplySpec missing{QStringLiteral("<html><body><p>Страница не найдена</p></body></html>")};
    missing.status = 404;
    missing.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/gone")}})}),
        missing, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("http: 404")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("Страница не найдена")), qPrintable(card));
}

// Редирект идёт вторым запросом, а не внутри QNetworkAccessManager: каждый хоп
// проверяется заново, и в карточке — конечный адрес, а не первый.
void TestChatController::webFetchFollowsRedirectByHand()
{
    ChatFixture f;
    FakeReplySpec jump;
    jump.status = 302;
    jump.redirect = QStringLiteral("https://example.com/final");
    FakeReplySpec page{QStringLiteral("<p>Конец маршрута</p>")};
    page.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                            QJsonObject{{QStringLiteral("url"),
                                         QStringLiteral("https://example.com/start")}})}),
        jump, page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("url: https://example.com/final")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("Конец маршрута")), qPrintable(card));

    // Два GET: start и final. Одного запроса с автоматическим редиректом быть не
    // должно — именно поэтому политика редиректов ручная.
    QCOMPARE(f.network.urls.size(), 4);
    QCOMPARE(f.network.urls.at(2).toString(), QStringLiteral("https://example.com/final"));
}

// Адрес редиректа QUrl отдаёт раскодированным: «%20» в query превращался в
// пробел, и собранный нами же адрес получал отказ «url не разобран». Проверка
// приватности должна видеть адрес в том виде, в каком он уйдёт в сеть.
void TestChatController::webFetchFollowsEncodedRedirect()
{
    ChatFixture f;
    FakeReplySpec jump;
    jump.status = 302;
    jump.redirect = QStringLiteral("https://example.com/final?q=Qt%20Creator");
    FakeReplySpec page{QStringLiteral("<p>Поиск по Qt Creator</p>")};
    page.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                            QJsonObject{{QStringLiteral("url"),
                                         QStringLiteral("https://example.com/start")}})}),
        jump, page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    QVERIFY2(f.role(row, ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("Поиск по Qt Creator")),
             qPrintable(f.role(row, ChatController::TextRole).toString()));

    // Второй хоп ушёл туда же, куда вёл Location, и ничего не потерял в пути.
    QCOMPARE(f.network.urls.size(), 4);
    QCOMPARE(f.network.urls.at(2).toEncoded(),
             QByteArrayLiteral("https://example.com/final?q=Qt%20Creator"));
}

// Публичная ссылка на приватный адрес — главный обход запрета: второй хоп не
// должен уйти вообще.
void TestChatController::webFetchRefusesPrivateRedirect()
{
    ChatFixture f;
    FakeReplySpec jump;
    jump.status = 302;
    jump.redirect = QStringLiteral("http://192.168.1.1/admin");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/jump")}})}),
        jump, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("редирект на запрещённый адрес")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("192.168.1.1")), qPrintable(card));
    // Второго хопа не было: приватный адрес не запрашивался.
    QCOMPARE(f.network.urls.size(), 3);
}

// Потолок тела — наш срез, а не ошибка сети: вызов остаётся успешным, но шапка
// говорит, что страница не вся.
void TestChatController::webFetchCapsBody()
{
    ChatFixture f;
    FakeReplySpec huge{QString(WebTools::kFetchMaxBytes + 4096, QLatin1Char('x'))};
    huge.contentType = QStringLiteral("text/plain");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/huge")}})}),
        huge, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    // Обрыв по нашему потолку — не ошибка сети (см. handleWebReply).
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("тело обрезано")), qPrintable(card));

    // Второй потолок (12 КБ) виден в том, что ушло модели: в ленте карточка режется
    // раньше (kToolFeedLimit), и пометка о срезе до неё не доходит.
    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_fetch"));
    const QString sent = message.value(QStringLiteral("content")).toString();
    QVERIFY2(sent.contains(QStringLiteral("ответ обрезан")), qPrintable(sent.left(200)));
    QVERIFY(sent.size() < WebTools::kFetchTextLimit + 1024);
}

// Ошибка сети без ответа сервера: модели уходит причина, карточка — красная.
void TestChatController::webFetchReportsNetworkError()
{
    ChatFixture f;
    FakeReplySpec broken;
    broken.status = 0; // HTTP-ответа не было вовсе
    broken.error = QNetworkReply::HostNotFoundError;
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://none.example/x")}})}),
        broken, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("ошибка сети")), qPrintable(card));
    // Кода ответа не было — значит, в выводе только причина, без «HTTP 0 ·».
    QVERIFY(!card.contains(QStringLiteral("HTTP")));
}

// Instant Answer, который не разобрался в JSON: честная ошибка, а не пустой
// «мгновенный ответ». Заодно видно, что вопрос ушёл параметром q.
void TestChatController::webAnswerReportsBrokenJson()
{
    ChatFixture f;
    FakeReplySpec broken{QStringLiteral("<html><body>не json</body></html>")};
    broken.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_web"), QStringLiteral("web_answer"),
                            QJsonObject{{QStringLiteral("query"), QStringLiteral("qt creator")}})}),
        broken, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что такое Qt?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    QVERIFY2(f.role(row, ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("Instant Answer не разобрался")),
             qPrintable(f.role(row, ChatController::TextRole).toString()));

    const QUrl asked = f.network.urls.at(1);
    QCOMPARE(asked.host(), QStringLiteral("api.duckduckgo.com"));
    QVERIFY(asked.query().contains(QStringLiteral("q=qt creator")));
    QVERIFY(asked.query().contains(QStringLiteral("no_html=1")));
}

// Сеть — исходящий трафик, и «Спрашивать» её не разрешает: отказ приходит и в
// карточку, и модели, а запрос наружу не уходит.
void TestChatController::webNeedsFullAccess()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("ask"));
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/a")}})}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    QVERIFY2(
        f.role(row, ChatController::TextRole).toString().contains(QStringLiteral("сеть запрещена")),
        qPrintable(f.role(row, ChatController::TextRole).toString()));
    // Наружу ушли только запросы к модели (шаг и его продолжение) — GET не было.
    QCOMPARE(f.network.urls.size(), 2);
}

// Доступ «Спрашивать по одному вызову» (TASKS.md, P2.6): инструменты правки
// объявлены, но каждый такой вызов сначала спрашивает человека. Схема у него
// та же, что при полном доступе, — иначе модель не знала бы, что правка вообще
// возможна, и подтверждать было бы нечего.
void TestChatController::confirmModeAsksBeforeWrite()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("confirm"));
    const QString path = f.project.filePath(QStringLiteral("n.txt"));
    QVERIFY(!QFile::exists(path));

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_write"), QStringLiteral("write_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("n.txt")},
                                        {QStringLiteral("content"), QStringLiteral("привет\n")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("создай файл")}});

    // Пауза: карточка ждёт решения, а файла ещё нет.
    QTRY_VERIFY(f.chat->promptPending());
    QVERIFY(!f.chat->busy());
    QVERIFY(!QFile::exists(path));
    QCOMPARE(f.network.requests.size(), 1);

    QStringList schemaNames;
    for (const QJsonValue &value :
         QJsonDocument::fromJson(f.network.requests.first())
             .object()
             .value(QStringLiteral("tools"))
             .toArray())
        schemaNames.append(value.toObject()
                               .value(QStringLiteral("function"))
                               .toObject()
                               .value(QStringLiteral("name"))
                               .toString());
    QVERIFY(schemaNames.contains(QStringLiteral("write_file")));
    QVERIFY(schemaNames.contains(QStringLiteral("run_command")));

    const int row = f.promptRow();
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::PromptApprovalRole).toBool(), true);
    // Форма та же, что у ask_user: варианты кнопками.
    QCOMPARE(f.role(row, ChatController::PromptOptionsRole).toStringList(),
             (QStringList{QStringLiteral("Разрешить"), QStringLiteral("Отклонить")}));
    // В шапке видно, что именно разрешают: инструмент и путь.
    const QString question = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(question.contains(QStringLiteral("write_file")), qPrintable(question));
    QVERIFY2(question.contains(QStringLiteral("n.txt")), qPrintable(question));

    // Разрешение — вызов идёт ровно тем же путём, что и при полном доступе.
    f.chat->answerPrompt(row, QStringLiteral("Разрешить"));
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(readFileText(path), QStringLiteral("привет\n"));
    const int toolRow = lastToolRow(*f.chat);
    QVERIFY(toolRow >= 0);
    QCOMPARE(f.role(toolRow, ChatController::ToolNameRole).toString(), QStringLiteral("write_file"));
    QCOMPARE(f.role(toolRow, ChatController::ToolOkRole).toBool(), true);
    // Карточка закрыта ответом, а шаг продолжился: модель получила вывод вызова.
    QCOMPARE(f.role(f.promptRow(), ChatController::PromptAnsweredRole).toBool(), true);
    QCOMPARE(f.role(f.promptRow(), ChatController::PromptAnswerRole).toString(),
             QStringLiteral("Разрешить"));
    QCOMPARE(f.network.requests.size(), 2);
}

// Чтение, поиск и диагностика ничего не меняют: в режиме подтверждения они идут
// без карточек. Иначе ход в двадцать чтений дал бы двадцать вопросов подряд, и
// подтверждение перестало бы быть контролем.
void TestChatController::confirmModeSkipsReadOnlyCalls()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("confirm"));
    const QString path = f.project.filePath(QStringLiteral("r.txt"));
    QVERIFY(writeFile(f.project, QStringLiteral("r.txt"), QByteArrayLiteral("строка\n")) == path);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_read"), QStringLiteral("read_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("r.txt")}})}),
        chatReply(QStringLiteral("прочитал"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри файл")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    QVERIFY(!f.chat->promptPending());
    QCOMPARE(f.promptRow(), -1);
    const int toolRow = lastToolRow(*f.chat);
    QVERIFY(toolRow >= 0);
    QCOMPARE(f.role(toolRow, ChatController::ToolNameRole).toString(), QStringLiteral("read_file"));
    QCOMPARE(f.role(toolRow, ChatController::ToolOkRole).toBool(), true);
    QCOMPARE(f.network.requests.size(), 2);
}

// Отказ — это решение человека, а не ошибка инструмента: модели уходит текст
// «человек отклонил» с пояснением (если его написали), карточка в ленте не
// красная, а вызов не выполняется. Ход при этом продолжается.
void TestChatController::confirmModeRefusalGoesBackToModel()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("confirm"));
    const QString path = f.project.filePath(QStringLiteral("n.txt"));

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_write"), QStringLiteral("write_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("n.txt")},
                                        {QStringLiteral("content"), QStringLiteral("привет\n")}})}),
        chatReply(QStringLiteral("ладно, объясню текстом"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("создай файл")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    QVERIFY(row >= 0);

    // Свой ответ вместо кнопки: пояснение к отказу не теряется.
    f.chat->answerPrompt(row, QStringLiteral("не надо, объясни"));
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    QVERIFY(!QFile::exists(path));
    const int toolRow = lastToolRow(*f.chat);
    QVERIFY(toolRow >= 0);
    // ok = true: отказ — не сбой инструмента.
    QCOMPARE(f.role(toolRow, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(toolRow, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("отклонён")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("объясни")), qPrintable(card));
    // Шаг продолжился с отказом в истории вызовов.
    QCOMPARE(f.network.requests.size(), 2);
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_write"));
    QVERIFY2(tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("отклонён")),
             qPrintable(tool.value(QStringLiteral("content")).toString()));
}

// Молчание не бывает согласием: по таймауту подтверждение закрывается отказом,
// файл не пишется, а ход идёт дальше (см. startApproval).
void TestChatController::confirmModeTimeoutDeniesCall()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("confirm"));
    const QString path = f.project.filePath(QStringLiteral("n.txt"));

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_write"), QStringLiteral("write_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("n.txt")},
                                        {QStringLiteral("content"), QStringLiteral("привет\n")}})}),
        chatReply(QStringLiteral("не буду"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("создай файл")}});
    QTRY_VERIFY(f.chat->promptPending());
    QVERIFY(f.chat->debugFirePromptTimeout(false));
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    QVERIFY(!QFile::exists(path));
    const int toolRow = lastToolRow(*f.chat);
    QVERIFY(toolRow >= 0);
    QVERIFY2(f.role(toolRow, ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("отклонён")),
             qPrintable(f.role(toolRow, ChatController::TextRole).toString()));
}

// Таймаут закрывает вызов, а не шаг: ответа нет вовсе, а ход доходит до ответа
// модели. Секунда вместо двадцати — через CHUI_AI_FETCH_TIMEOUT (ChatFixture).
void TestChatController::webFetchTimesOut()
{
    ChatFixture f(QByteArray(), QByteArray(), QByteArrayLiteral("1"));
    FakeReplySpec stuck;
    stuck.hang = true; // finished не придёт вовсе
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/slow")}})}),
        stuck, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("таймаут 1 с")), qPrintable(card));

    // Шаг продолжился: GET ушёл, а после таймаута модель получила вывод вызова.
    QCOMPARE(f.network.urls.size(), 3);
    QCOMPARE(f.network.urls.at(1).toString(), QStringLiteral("https://example.com/slow"));
    QVERIFY(findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_fetch"))
                .value(QStringLiteral("content"))
                .toString()
                .contains(QStringLiteral("таймаут")));
}

// Бюджет сети на ход: вызов сверх него получает отказ, а шаг идёт дальше — у
// модели уже есть первая страница, и замирать шагу незачем.
void TestChatController::webFetchStopsAtTurnBudget()
{
    ChatFixture f(QByteArray(), QByteArray(), QByteArray(), QByteArrayLiteral("1"));
    FakeReplySpec page{QStringLiteral("<p>Первая страница</p>")};
    page.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_one"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/one")}}),
                              toolCall(QStringLiteral("call_two"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/two")}})}),
        page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой две")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    QVector<int> cards;
    for (int row = 0; row < f.chat->rowCount(); ++row) {
        if (f.role(row, ChatController::KindRole).toString() == QLatin1String("tool"))
            cards.append(row);
    }
    QCOMPARE(cards.size(), 2);

    // Первый вызов дошёл до страницы, второй — нет: отказ по бюджету.
    QCOMPARE(f.role(cards.at(0), ChatController::ToolOkRole).toBool(), true);
    QVERIFY2(f.role(cards.at(0), ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("Первая страница")),
             qPrintable(f.role(cards.at(0), ChatController::TextRole).toString()));
    QCOMPARE(f.role(cards.at(1), ChatController::ToolOkRole).toBool(), false);
    const QString refused = f.role(cards.at(1), ChatController::TextRole).toString();
    QVERIFY2(refused.contains(QStringLiteral("бюджет сети на ход исчерпан")), qPrintable(refused));
    QVERIFY2(refused.contains(QStringLiteral("1 вызовов из 1")), qPrintable(refused));

    // Второго GET не было: шаг, первая страница, продолжение шага.
    QCOMPARE(f.network.urls.size(), 3);
    QCOMPARE(f.network.urls.at(1).toString(), QStringLiteral("https://example.com/one"));
}

// Второй бюджет сети — по времени, а не по числу вызовов: вызовов отпущено
// восемь, но один зависший сайт съедает единственную секунду бюджета хода, и
// второй вызов получает отказ, а шаг идёт дальше. Остаток бюджета режет и
// таймаут: вызов закрылся по «таймаут 1 с», а не по двадцати.
void TestChatController::webFetchSpendsTimeBudget()
{
    ChatFixture f(QByteArray(), QByteArray(), QByteArrayLiteral("1"), QByteArrayLiteral("8"),
                  QByteArrayLiteral("1"));
    FakeReplySpec stuck;
    stuck.hang = true; // finished не придёт вовсе: время съест таймаут
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_one"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/slow")}}),
                              toolCall(QStringLiteral("call_two"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/two")}})}),
        stuck, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой две")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    QVector<int> cards;
    for (int row = 0; row < f.chat->rowCount(); ++row) {
        if (f.role(row, ChatController::KindRole).toString() == QLatin1String("tool"))
            cards.append(row);
    }
    QCOMPARE(cards.size(), 2);

    QCOMPARE(f.role(cards.at(0), ChatController::ToolOkRole).toBool(), false);
    QVERIFY2(f.role(cards.at(0), ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("таймаут 1 с")),
             qPrintable(f.role(cards.at(0), ChatController::TextRole).toString()));
    QCOMPARE(f.role(cards.at(1), ChatController::ToolOkRole).toBool(), false);
    const QString refused = f.role(cards.at(1), ChatController::TextRole).toString();
    QVERIFY2(refused.contains(QStringLiteral("бюджет времени сети на ход исчерпан")),
             qPrintable(refused));
    QVERIFY2(refused.contains(QStringLiteral("1 с из 1")), qPrintable(refused));

    // Второго GET не было: шаг, зависший адрес, продолжение шага.
    QCOMPARE(f.network.urls.size(), 3);
    QCOMPARE(f.network.urls.at(1).toString(), QStringLiteral("https://example.com/slow"));
}

// Автосжатие: ход ушёл за порог окна — перед следующим шагом старые сообщения
// заменяются сводкой модели. Сводка заказывается тем же /chat/completions,
// поэтому в очереди ответов выглядит как обычный ответ.
void TestChatController::autoCompactsOverBudget()
{
    // Окно маленькое (CHUI_AI_CONTEXT_TOKENS): порог 75% от 3000 токенов
    // наступает уже после одного read_file, и сжатие видно по запросам.
    ChatFixture f(QByteArray(), QByteArrayLiteral("3000"));

    QFile big(f.project.filePath(QStringLiteral("big.txt")));
    QVERIFY(big.open(QIODevice::WriteOnly));
    for (int line = 0; line < 150; ++line)
        big.write(QByteArray(60, 'x') + '\n');
    big.close();

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_read"), QStringLiteral("read_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("big.txt")}})}),
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_list"), QStringLiteral("list_dir"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral(".")}})}),
        chatReply(QStringLiteral("Сводка: прочитан big.txt, в проекте один файл")),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри проект")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    QCOMPARE(f.network.requests.size(), 4);

    // Третий запрос — сводка: своя инструкция, а не шаг агента, и в дампе —
    // именно вывод инструмента.
    const QString compactBody = QString::fromUtf8(f.network.requests.at(2));
    const QJsonObject compact = QJsonDocument::fromJson(f.network.requests.at(2)).object();
    QVERIFY(compact.value(QStringLiteral("messages"))
                .toArray()
                .first()
                .toObject()
                .value(QStringLiteral("content"))
                .toString()
                .contains(QStringLiteral("сжимаешь историю")));
    QVERIFY(compactBody.contains(QStringLiteral("Вывод инструмента")));

    // Финальный запрос: история заменена сводкой, большой вывод выпал,
    // а последняя группа (вызов + ответ) осталась — без неё шаг не продолжить.
    const QJsonArray messages = f.lastMessages();
    bool hasSummary = false;
    int toolResults = 0;
    for (const QJsonValue &value : messages) {
        const QJsonObject message = value.toObject();
        const QString role = message.value(QStringLiteral("role")).toString();
        const QString content = message.value(QStringLiteral("content")).toString();
        if (role == QLatin1String("system") &&
            content.contains(QStringLiteral("Сводка предыдущей работы")))
            hasSummary = true;
        if (role == QLatin1String("tool")) {
            ++toolResults;
            // Это уже list_dir, а не прочитанные 150 строк.
            QVERIFY(content.size() < 1000);
        }
    }
    QVERIFY(hasSummary);
    QCOMPARE(toolResults, 1);
    // Запрос снова влезает в окно. Требовать меньше 75% нельзя: одна схема
    // инструментов в агентском режиме стоит ≈2 тыс. токенов (описания с
    // правилами чтения), и на игрушечном окне в 3000 она сама — львиная доля.
    QVERIFY2(f.chat->contextTokens() < 3000, qPrintable(f.chat->contextText()));
}

// Кнопка «Сжать контекст»: сводка заказывается без ожидания порога, а лента
// остаётся целиком — из запроса уходит, а не с экрана.
void TestChatController::compactNowSummarizesHistory()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("первый ответ")),
                         chatReply(QStringLiteral("второй ответ"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос один")}});
    QTRY_VERIFY(!f.chat->busy());
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос два")}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(f.network.requests.size(), 2);
    QVERIFY(f.chat->canCompact());

    f.network.replies = {chatReply(QStringLiteral("Сводка: обсуждали два вопроса"))};
    f.chat->compactNow();
    QTRY_COMPARE(f.network.requests.size(), 3);
    // Сводка применена и видна строкой в ленте; сама лента не тронута.
    QTRY_COMPARE(f.chat->rowCount(), 5);
    QCOMPARE(f.role(4, ChatController::KindRole).toString(), QStringLiteral("notice"));
    QCOMPARE(f.role(0, ChatController::KindRole).toString(), QStringLiteral("user"));
    QCOMPARE(f.role(0, ChatController::TextRole).toString(), QStringLiteral("вопрос один"));

    // Следующий запрос везёт сводку вместо выпавшей части переписки.
    f.network.replies = {chatReply(QStringLiteral("третий ответ"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос три")}});
    QTRY_VERIFY(!f.chat->busy());

    bool hasSummary = false;
    bool hasFirstQuestion = false;
    for (const QJsonValue &value : f.lastMessages()) {
        const QString content = value.toObject().value(QStringLiteral("content")).toString();
        if (content.contains(QStringLiteral("Сводка предыдущей работы")))
            hasSummary = true;
        if (content.contains(QStringLiteral("вопрос один")))
            hasFirstQuestion = true;
    }
    QVERIFY(hasSummary);
    QVERIFY(!hasFirstQuestion);
}

// Правила работы с инструментами едут в system, а не повторяются в описаниях
// схемы: именно это сократило её цену (см. TestToolSchema). Проверка здесь —
// потому что собирает запрос ChatController, а не ToolSchema.
void TestChatController::toolRulesTravelInSystem()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри проект")}});
    QTRY_VERIFY(!f.chat->busy());

    const QJsonArray messages = f.lastMessages();
    QVERIFY(!messages.isEmpty());
    const QJsonObject system = messages.first().toObject();
    QCOMPARE(system.value(QStringLiteral("role")).toString(), QStringLiteral("system"));
    const QString systemText = system.value(QStringLiteral("content")).toString();
    QVERIFY(systemText.contains(QStringLiteral("Как работать инструментами")));
    // Полный доступ — значит и правила правки на месте.
    QVERIFY(systemText.contains(QStringLiteral("base_sha1")));

    // Схема в запросе есть, а правил в ней нет: только назначение одной строкой.
    const QJsonArray tools = f.lastRequest().value(QStringLiteral("tools")).toArray();
    QVERIFY(!tools.isEmpty());
    for (const QJsonValue &value : tools) {
        const QString description = value.toObject()
                                        .value(QStringLiteral("function"))
                                        .toObject()
                                        .value(QStringLiteral("description"))
                                        .toString();
        QVERIFY2(!description.contains(QStringLiteral("base_sha1")), qPrintable(description));
    }
}

// Уровень размышлений — не отдельный параметр API: он включает думающую
// модель и задаёт бюджет ответа (max_tokens). Поэтому проверяется не только
// нормализация значений, но и то, что выбор уровня действительно переключает
// модель: иначе пилюля композера обещала бы глубину, которой нет.
void TestChatController::effortSelectsReasoningModel()
{
    // Всё неизвестное — auto: пилюля не должна показывать несуществующий уровень.
    QCOMPARE(AiSettings::normalizeEffort(QStringLiteral("HIGH")), QStringLiteral("high"));
    QCOMPARE(AiSettings::normalizeEffort(QStringLiteral("  medium ")), QStringLiteral("medium"));
    QCOMPARE(AiSettings::normalizeEffort(QStringLiteral("max")), QStringLiteral("auto"));
    QCOMPARE(AiSettings::normalizeEffort(QString()), QStringLiteral("auto"));

    // Бюджеты уровней: auto — ничего не навязывать (0 — maxTokens из конфига).
    AiSettings settings;
    settings.effort = QStringLiteral("auto");
    QCOMPARE(settings.effortTokens(), 0);
    settings.effort = QStringLiteral("low");
    QCOMPARE(settings.effortTokens(), 1024);
    settings.effort = QStringLiteral("medium");
    QCOMPARE(settings.effortTokens(), 4096);
    settings.effort = QStringLiteral("high");
    QCOMPARE(settings.effortTokens(), 8192);

    // Режим размышлений кодируется именем модели: flash — быстрая, …-pro — думает.
    QVERIFY(!AiSettings::isReasoningModel(QStringLiteral("deepseek-flash")));
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("deepseek-v4-pro")));
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("o3-reasoner")));
    // o-серия думает без pro в имени — это то самое место, где шторка и пилюля
    // расходились: регулярка шторки знала ^o\d, композер — нет.
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("o1")));
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("o3-mini")));
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("deepseek-r1")));
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("DeepSeek-V4-Pro")));
    QVERIFY(!AiSettings::isReasoningModel(QString()));
    QVERIFY(!AiSettings::isReasoningModel(QStringLiteral("qwen2.5-coder:32b")));
    QVERIFY(
        AiSettings::supportsReasoning({QStringLiteral("llama3"), QStringLiteral("qwen-reason")}));
    QVERIFY(!AiSettings::supportsReasoning({QStringLiteral("llama3")}));

    ChatFixture f;
    f.chat->setModelName(QStringLiteral("deepseek-flash"));
    QVERIFY(!f.chat->reasoning());
    // Запасной список (пока /models не спросили) знает pro — значит переключать есть на что.
    QVERIFY(f.chat->reasoningAvailable());
    QCOMPARE(f.chat->reasoningModel(), QStringLiteral("deepseek-v4-pro"));
    // QML (шторка и значки композера) спрашивает признак у ChatController,
    // поэтому прокси обязан отвечать тем же, что правило в AiSettings.
    QVERIFY(f.chat->isReasoningModel(QStringLiteral("o3-mini")));
    QVERIFY(!f.chat->isReasoningModel(QStringLiteral("deepseek-flash")));

    // «Высокая» на быстрой модели включает думающую: бюджет без размышлений — обман.
    f.chat->setEffort(QStringLiteral("high"));
    QCOMPARE(f.chat->effort(), QStringLiteral("high"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-v4-pro"));
    QVERIFY(f.chat->reasoning());

    // Бюджет доезжает до запроса: высокий уровень — это max_tokens 8192.
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(f.lastRequest().value(QStringLiteral("max_tokens")).toInt(), 8192);
    // У размышляющей модели temperature не шлётся: API её игнорирует.
    QVERIFY(!f.lastRequest().contains(QStringLiteral("temperature")));

    // «Авто» — «не навязывать»: модель не откатывается, решает человек.
    f.chat->setEffort(QStringLiteral("auto"));
    QCOMPARE(f.chat->effort(), QStringLiteral("auto"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-v4-pro"));

    // Вернули быструю модель руками — уровень гаснет вместе с моделью:
    // бюджет без размышлений обещал бы глубину, которой нет.
    f.chat->setEffort(QStringLiteral("medium"));
    QCOMPARE(f.chat->effort(), QStringLiteral("medium"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-v4-pro"));
    f.chat->setModelName(QStringLiteral("deepseek-flash"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-flash"));
    QCOMPARE(f.chat->effort(), QStringLiteral("auto"));

    // Уровень в терминах сервера: живой DeepSeek объявляет low/high/max и
    // валидирует параметр строго, поэтому шлём только из его же списка.
    const QStringList deepseek{QStringLiteral("low"), QStringLiteral("high"),
                               QStringLiteral("max")};
    QCOMPARE(AiSettings::effortParam(QStringLiteral("low"), deepseek), QStringLiteral("low"));
    QCOMPARE(AiSettings::effortParam(QStringLiteral("high"), deepseek), QStringLiteral("high"));
    // medium в списке нет — из двух равных расстояний берём более глубокий.
    QCOMPARE(AiSettings::effortParam(QStringLiteral("medium"), deepseek), QStringLiteral("high"));
    QCOMPARE(AiSettings::effortParam(QStringLiteral("high"), QStringList{QStringLiteral("max")}),
             QStringLiteral("max"));
    QCOMPARE(AiSettings::effortParam(QStringLiteral("low"), QStringList{QStringLiteral("minimal")}),
             QStringLiteral("minimal"));
    // auto и молчание сервера — параметра нет вовсе.
    QVERIFY(AiSettings::effortParam(QStringLiteral("auto"), deepseek).isEmpty());
    QVERIFY(AiSettings::effortParam(QStringLiteral("high"), QStringList()).isEmpty());
    // Чужое слово в списке сервера не повод слать его как есть.
    QVERIFY(AiSettings::effortParam(QStringLiteral("low"), QStringList{QStringLiteral("banana")})
                .isEmpty());
}

// Глубина размышлений едет параметром reasoning_effort, когда сервер сам объявил
// уровни (живой DeepSeek: effort.supported_levels в /models). До этого уровня
// подменялся одним max_tokens — глубину он не задаёт, только режет цепочку.
void TestChatController::reasoningEffortGoesToRequest()
{
    ChatFixture f;
    const QJsonObject root = QJsonDocument::fromJson(R"({
        "object": "list",
        "data": [
            { "id": "deepseek-flash", "context_window": 1048576,
              "effort": { "supported_levels": ["low", "high", "max"] } },
            { "id": "silent-model" }
        ]
    })")
                                 .object();
    f.network.replies = {QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact))};
    f.chat->testConnection();
    QTRY_COMPARE(f.chat->availableModels().size(), 2);

    // Окно — из ответа сервера, а не из таблицы провайдеров: у deepseek
    // в таблице 128000, живой сервер называет 1048576.
    f.chat->setModelName(QStringLiteral("deepseek-flash"));
    QCOMPARE(f.chat->contextWindow(), 1048576);
    // «Думает» — из объявленных уровней: по имени deepseek-flash «быстрая»,
    // и уровень у неё гас бы в auto.
    QVERIFY(f.chat->reasoning());

    f.chat->setEffort(QStringLiteral("high"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-flash"));
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(f.lastRequest().value(QStringLiteral("reasoning_effort")).toString(),
             QStringLiteral("high"));

    // Уровень, которого сервер не объявлял, становится ближайшим.
    f.chat->setEffort(QStringLiteral("medium"));
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё")}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(f.lastRequest().value(QStringLiteral("reasoning_effort")).toString(),
             QStringLiteral("high"));

    // «Auto» — не навязывать: параметра в теле нет (потолок остаётся).
    f.chat->setEffort(QStringLiteral("auto"));
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё")}});
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(!f.lastRequest().contains(QStringLiteral("reasoning_effort")));

    // Модель без объявленных уровней: параметр не шлём — сервер про глубину
    // молчал, и неизвестное поле ему ни к чему. Уровень у неё гаснет в auto:
    // раз сервер глубину не объявил, обещать нечего.
    f.chat->setModelName(QStringLiteral("silent-model"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("silent-model"));
    QCOMPARE(f.chat->effort(), QStringLiteral("auto"));
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё")}});
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(!f.lastRequest().contains(QStringLiteral("reasoning_effort")));
}

// «Снял размышления» ведёт туда, откуда пришёл: прежняя модель живёт в ai.ini
// (prevModel), а не берётся первым не-reasoning id из списка — так с
// qwen2.5-coder:32b человек оказывался на deepseek-flash.
void TestChatController::reasoningRemembersPreviousModel()
{
    QTemporaryDir config;
    const QByteArray savedIni = qgetenv("CHUI_AI_INI");
    qputenv("CHUI_AI_INI", QFile::encodeName(config.filePath(QStringLiteral("ai.ini"))));

    const QStringList known{QStringLiteral("deepseek-flash"), QStringLiteral("qwen2.5-coder:32b"),
                            QStringLiteral("deepseek-v4-pro")};
    AiSettings settings;
    settings.model = QStringLiteral("qwen2.5-coder:32b");
    QVERIFY(settings.setReasoning(true, known));
    QCOMPARE(settings.model, QStringLiteral("deepseek-v4-pro"));
    QCOMPARE(settings.prevModel, QStringLiteral("qwen2.5-coder:32b"));

    // Выключили — вернулись на свою модель, а не на первый не-reasoning id
    // списка (им был бы deepseek-flash).
    QVERIFY(settings.setReasoning(false, known));
    QCOMPARE(settings.model, QStringLiteral("qwen2.5-coder:32b"));

    // prevModel переживает перезапуск: он в ai.ini, а не только в памяти.
    QVERIFY(settings.setReasoning(true, known));
    settings.save();
    AiSettings reloaded = AiSettings::load();
    QCOMPARE(reloaded.prevModel, QStringLiteral("qwen2.5-coder:32b"));
    QVERIFY(reloaded.reasoning());
    QVERIFY(reloaded.setReasoning(false, known));
    QCOMPARE(reloaded.model, QStringLiteral("qwen2.5-coder:32b"));

    // Модели, которой у провайдера больше нет, в кандидаты не берём: иначе
    // получили бы 400 от сервера вместо ответа.
    AiSettings gone;
    gone.model = QStringLiteral("deepseek-v4-pro");
    gone.prevModel = QStringLiteral("qwen2.5-coder:32b");
    QVERIFY(gone.setReasoning(false, {QStringLiteral("deepseek-flash")}));
    QCOMPARE(gone.model, QStringLiteral("deepseek-flash"));

    if (savedIni.isEmpty())
        qunsetenv("CHUI_AI_INI");
    else
        qputenv("CHUI_AI_INI", savedIni);
}

// Признак «думает» — из ответа /models, а не из имени: выбор модели и пилюля
// уровня идут по тому же ответу, что и список моделей.
void TestChatController::thinkingCapabilityComesFromServer()
{
    ChatFixture f;
    const QJsonObject root = QJsonDocument::fromJson(R"({
        "data": [
            { "id": "qwen3:8b", "capabilities": ["completion", "thinking"] },
            { "id": "llama3:8b", "capabilities": ["completion"] },
            { "id": "vendor-x-pro", "capabilities": ["completion"] }
        ]
    })")
                                 .object();
    f.network.replies = {QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact))};
    f.chat->testConnection();
    QTRY_COMPARE(f.chat->availableModels().size(), 3);

    // Думает без «reason» в имени; «-pro» у чужого провайдера — обычная модель.
    QVERIFY(f.chat->isReasoningModel(QStringLiteral("qwen3:8b")));
    QVERIFY(!f.chat->isReasoningModel(QStringLiteral("vendor-x-pro")));
    // Про эту модель сервер молчал — имя остаётся запасным путём.
    QVERIFY(f.chat->isReasoningModel(QStringLiteral("deepseek-v4-pro")));
    QVERIFY(f.chat->reasoningAvailable());

    // «Низкая» включает именно ту модель, про которую сервер сказал «думает».
    f.chat->setModelName(QStringLiteral("vendor-x-pro"));
    QVERIFY(!f.chat->reasoning());
    f.chat->setEffort(QStringLiteral("low"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("qwen3:8b"));
    QVERIFY(f.chat->reasoning());

    // Снятие уровня ведёт назад, на модель, с которой включали.
    f.chat->setEffort(QStringLiteral("auto"));
    f.chat->setReasoning(false);
    QCOMPARE(f.chat->modelName(), QStringLiteral("vendor-x-pro"));
}

// Бюджет уровня не спорит с окном модели: «Высокая» на модели с окном в 4К
// раньше слала max_tokens=8192 и получала отказ сервера — шаг падал молча.
// Цифры подсказки пилюли считаются той же функцией, что и запрос.
void TestChatController::effortBudgetClampsToWindow()
{
    // «Авто» — не навязывать ничего, окно неизвестно — не урезать, а остаток
    // окна — это и есть потолок ответа.
    QCOMPARE(ContextBudget::fitAnswerTokens(0, 4096, 1000), 0);
    QCOMPARE(ContextBudget::fitAnswerTokens(8192, 0, 0), 8192);
    QCOMPARE(ContextBudget::fitAnswerTokens(1024, 8192, 1000), 1024);
    QCOMPARE(ContextBudget::fitAnswerTokens(8192, 8192, 1000), 7192);
    QCOMPARE(ContextBudget::fitAnswerTokens(8192, 4096, 1000), 3096);
    // Вопрос уже не влезает — минимум, а не отрицательный потолок.
    QCOMPARE(ContextBudget::fitAnswerTokens(8192, 4096, 5000), ContextBudget::kMinAnswer);

    // Большое окно — цифры подсказки те же, что в таблице уровней.
    ChatFixture wide;
    QCOMPARE(wide.chat->effortBudgetText(), QStringLiteral("1024 / 4096 / 8192 ток."));

    // Окно в 4К: те же уровни, но потолок урезан окном — и в подсказке, и в запросе.
    ChatFixture narrow(QByteArray(), QByteArrayLiteral("4096"));
    const QString hint = narrow.chat->effortBudgetText();
    QVERIFY2(!hint.contains(QStringLiteral("8192")), qPrintable(hint));
    QVERIFY2(hint.endsWith(QStringLiteral(" ток.")), qPrintable(hint));

    narrow.chat->setModelName(QStringLiteral("deepseek-flash"));
    narrow.chat->setEffort(QStringLiteral("high"));
    QCOMPARE(narrow.chat->modelName(), QStringLiteral("deepseek-v4-pro"));
    narrow.network.replies = {chatReply(QStringLiteral("готово"))};
    narrow.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY_WITH_TIMEOUT(!narrow.chat->busy(), 15000);

    const int sent = narrow.lastRequest().value(QStringLiteral("max_tokens")).toInt();
    QVERIFY2(sent < 8192, qPrintable(QString::number(sent)));
    QVERIFY2(sent >= ContextBudget::kMinAnswer, qPrintable(QString::number(sent)));
    // Об урезании сказано человеку: молча «Высокая» отвечала бы бюджетом 256.
    QVERIFY2(narrow.chat->settingsNote().contains(QStringLiteral("бюджет ответа урезан")),
             qPrintable(narrow.chat->settingsNote()));
}

// Заметка об урезанном окном бюджете — один раз за ход, но в новом ходу снова:
// иначе после первого же вопроса «Высокая» навсегда теряла бы объяснение
// (флаг m_budgetNoteShown сбрасывается в beginTurn, а не живёт у сессии).
void TestChatController::clampedBudgetNoteRepeatsEachTurn()
{
    ChatFixture narrow(QByteArray(), QByteArrayLiteral("4096"));
    narrow.chat->setModelName(QStringLiteral("deepseek-flash"));
    narrow.chat->setEffort(QStringLiteral("high"));

    narrow.network.replies = {chatReply(QStringLiteral("готово"))};
    narrow.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY_WITH_TIMEOUT(!narrow.chat->busy(), 15000);
    const QString first = narrow.chat->settingsNote();
    QVERIFY2(first.contains(QStringLiteral("бюджет ответа урезан")), qPrintable(first));
    // В заметке — цифры: сколько попросили и сколько осталось.
    QVERIFY2(first.contains(QStringLiteral("вместо 8192 ток.")), qPrintable(first));

    // Второй ход: заметку убираем руками — новый ход обязан сказать снова.
    narrow.chat->setSettingsNote(QString());
    narrow.network.replies = {chatReply(QStringLiteral("и снова готово"))};
    narrow.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё раз")}});
    QTRY_VERIFY_WITH_TIMEOUT(!narrow.chat->busy(), 15000);
    QVERIFY2(narrow.chat->settingsNote().contains(QStringLiteral("бюджет ответа урезан")),
             qPrintable(narrow.chat->settingsNote()));

    // Широкое окно и бюджет в пределах него: заметки нет вовсе.
    ChatFixture wide;
    wide.chat->setModelName(QStringLiteral("deepseek-flash"));
    wide.chat->setEffort(QStringLiteral("high"));
    wide.network.replies = {chatReply(QStringLiteral("готово"))};
    wide.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY_WITH_TIMEOUT(!wide.chat->busy(), 15000);
    QVERIFY2(!wide.chat->settingsNote().contains(QStringLiteral("бюджет ответа урезан")),
             qPrintable(wide.chat->settingsNote()));
}

// Сброс уровня не молчит: при загрузке (CHUI_AI_EFFORT=high и быстрая модель)
// и при сохранении настроек с быстрой моделью человек видит причину в
// settingsNote — иначе он ищет настройку, которой уже нет.
void TestChatController::levelResetSpeaksWords()
{
    QTemporaryDir config;
    const QByteArray savedIni = qgetenv("CHUI_AI_INI");
    const QByteArray savedModel = qgetenv("CHUI_AI_MODEL");
    const QByteArray savedEffort = qgetenv("CHUI_AI_EFFORT");
    qputenv("CHUI_AI_INI", QFile::encodeName(config.filePath(QStringLiteral("ai.ini"))));
    qputenv("CHUI_AI_MODEL", QByteArrayLiteral("deepseek-flash"));
    qputenv("CHUI_AI_EFFORT", QByteArrayLiteral("high"));
    {
        ChatController chat;
        QCOMPARE(chat.effort(), QStringLiteral("auto"));
        QVERIFY2(chat.settingsNote().contains(QStringLiteral("уровень размышлений сброшен")),
                 qPrintable(chat.settingsNote()));
    }

    // Тот же сброс при сохранении настроек: шторка выбрала быструю модель —
    // уровень гаснет, и об этом сказано.
    {
        ChatFixture f;
        f.chat->setEffort(QStringLiteral("high"));
        QCOMPARE(f.chat->effort(), QStringLiteral("high"));
        f.chat->applySettings(QStringLiteral("test-key"), QStringLiteral("http://127.0.0.1:9"),
                              QStringLiteral("deepseek-flash"), 0, -1);
        QCOMPARE(f.chat->effort(), QStringLiteral("auto"));
        QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("уровень размышлений сброшен")),
                 qPrintable(f.chat->settingsNote()));
    }

    if (savedIni.isEmpty())
        qunsetenv("CHUI_AI_INI");
    else
        qputenv("CHUI_AI_INI", savedIni);
    if (savedModel.isEmpty())
        qunsetenv("CHUI_AI_MODEL");
    else
        qputenv("CHUI_AI_MODEL", savedModel);
    if (savedEffort.isEmpty())
        qunsetenv("CHUI_AI_EFFORT");
    else
        qputenv("CHUI_AI_EFFORT", savedEffort);
}

// Живой прогон правила «после правки .cpp/.qml — diagnostics, потом
// test_command, и «готово»» (TASKS.md, P2). Проверяется не код, а модель:
// правило едет в system на каждом шаге, а зовёт ли она инструменты сама —
// было неясно. Задача нарочно не упоминает ни диагностику, ни тесты,
// иначе проверялось бы послушание подсказке, а не правило.
void TestChatController::liveEditThenDiagnosticsAndTests()
{
    const QString skip = liveAiSkipReason();
    if (!skip.isEmpty())
        QSKIP(qPrintable(skip));

    const AiSettings settings = liveAiSettings();
    QVERIFY2(!settings.apiKey.isEmpty(), "ключ не найден ни в окружении, ни в ai.ini");

    // Настоящий проект с тестами: корень — первый предок каталога сборки с
    // CMakeLists.txt (бинарь лежит в build/tests, а не в build/). Временного
    // каталога мало: test_command ищет CTest/pytest/npm в корне, и без них шаг
    // правила теряет смысл.
    QString root = QCoreApplication::applicationDirPath();
    while (!root.isEmpty() && !QFile::exists(root + QStringLiteral("/CMakeLists.txt"))) {
        const QString parent = QFileInfo(root).dir().absolutePath();
        if (parent == root)
            break;
        root = parent;
    }
    const QString command = FileTools::testCommand(root);
    QVERIFY2(!command.isEmpty(),
             qPrintable(QStringLiteral("в %1 нет тестов: нужен проект с тестами").arg(root)));

    // Правка — в build/ (он в .gitignore): правило проверяется на настоящем
    // .cpp, а дерево git остаётся чистым, даже если прогон упадёт.
    const QString file = QDir(root).filePath(QStringLiteral("build/live-rule-edit.cpp"));
    {
        QFile write(file);
        QVERIFY(write.open(QIODevice::WriteOnly | QIODevice::Truncate));
        write.write("// Живой прогон правила: правка .cpp открывает диагностику и тесты.\n"
                    "int liveRuleValue()\n"
                    "{\n"
                    "    return 1;\n"
                    "}\n");
    }
    // Мусор за собой убираем при любом исходе — включая падение проверок.
    struct Cleanup
    {
        QString path;
        ~Cleanup() { QFile::remove(path); }
    } cleanup{file};

    // Рекурсия: test_command этого проекта — ctest, а в дочернем процессе
    // CHUI_AI_LIVE снова включил бы этот же слот. Ему там делать нечего.
    qunsetenv("CHUI_AI_LIVE");

    DiagnosticsModel model;
    model.setRootPath(root);
    ChatController chat;
    chat.setDiagnostics(&model);
    chat.setProjectRoot(root);
    chat.setMode(QStringLiteral("agent"));
    chat.setAccess(QStringLiteral("full"));
    chat.applySettings(settings.apiKey, settings.baseUrl, settings.model, settings.maxTokens,
                       settings.temperature);

    chat.sendRequest(QVariantMap{
        {QStringLiteral("text"),
         QStringLiteral("В файле build/live-rule-edit.cpp функция liveRuleValue возвращает "
                        "1 — пусть возвращает 2. Больше в проекте ничего не меняй.")}});
    QTRY_VERIFY_WITH_TIMEOUT(chat.busy(), 15000);

    // Ход живой: чтение файла, правка, диагностика и тесты. Дедлайн щедрый,
    // но конечный — зациклившуюся модель прогон ждать не должен.
    constexpr int kDeadlineMs = 300000;
    QElapsedTimer clock;
    clock.start();
    while (chat.busy() && clock.elapsed() < kDeadlineMs) {
        QTest::qWait(200);
        if (chat.promptPending())
            chat.answerPrompt(promptRowOf(chat), QStringLiteral("да, так и делай"));
    }
    if (chat.busy())
        chat.cancel();
    QVERIFY2(!chat.busy(), "ход не уложился в 300 с");

    QStringList tools;
    for (int row = 0; row < chat.rowCount(); ++row) {
        if (chat.data(chat.index(row), ChatController::KindRole).toString() ==
            QLatin1String("tool"))
            tools.append(chat.data(chat.index(row), ChatController::ToolNameRole).toString());
    }
    const QString trace = tools.join(QStringLiteral(" → "));
    qInfo().noquote() << "живой ход:" << trace;

    int written = tools.indexOf(QStringLiteral("edit_file"));
    const int wrote = tools.indexOf(QStringLiteral("write_file"));
    if (written < 0 || (wrote >= 0 && wrote < written))
        written = wrote;
    QVERIFY2(written >= 0, qPrintable(QStringLiteral("правки не было: %1").arg(trace)));

    const int diag = tools.indexOf(QStringLiteral("diagnostics"), written + 1);
    QVERIFY2(diag > written,
             qPrintable(QStringLiteral("diagnostics не позван после правки: %1").arg(trace)));

    const int tests = tools.indexOf(QStringLiteral("test_command"), diag + 1);
    QVERIFY2(tests > diag, qPrintable(QStringLiteral("test_command не позван после "
                                                     "diagnostics: %1")
                                          .arg(trace)));

    // Файл правда поправлен: иначе проверка была бы про ленту, а не про работу.
    QFile edited(file);
    QVERIFY(edited.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(edited.readAll());
    QVERIFY2(text.contains(QStringLiteral("return 2")), qPrintable(text));
}

// Живой pull-сервер на языке из реестра (TASKS.md, P3). До этой записи json
// жил только в тесте клиента (`liveJsonPullDiagnostics`): ветка была снята,
// а шаг агента — только заглушкой. Теперь json в реестре редактора, и сервер
// поднимается тем же путём, что clangd/qmlls, только программа называется
// окружением: во временном проекте node_modules нет (как CHUI_LSP_CPP="clangd").
// Предмет проверки — карточка шага: json push не шлёт вовсе, значит ошибка
// в ней могла появиться только из ответа на textDocument/diagnostic.
void TestChatController::liveDiagnosticsPullFromServer()
{
    const QString skip = liveJsonSkipReason();
    if (!skip.isEmpty())
        QSKIP(qPrintable(skip));

    ChatFixture f;
    // Висячая запятая: ошибка самого json, без схем и настроек.
    const QString a = writeFile(f.project, QStringLiteral("a.json"),
                                QByteArrayLiteral("{\n  \"a\": 1,\n  \"b\": 2,\n}\n"));
    QVERIFY(!a.isEmpty());

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    useTempLspSettings(lspDir);
    // Заглушку соседних тестов не тащим: она подменяет программу сервера.
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_PULL");
    qputenv("CHUI_LSP_JSON", (jsonLiveProgram() + QStringLiteral(" --stdio")).toUtf8());

    DiagnosticsModel model;
    model.setRootPath(f.project.path());
    LspManager manager;
    manager.setProjectRoot(f.project.path());
    // Модель панели в приложении обновляет ApplicationController; в тесте его
    // нет, поэтому сигнал менеджера ведём в модель сами — так же, как в бою.
    QObject::connect(&manager, &LspManager::diagnostics, &model,
                     [&model](const QString &path, const QVariantList &items) {
                         model.setFileDiagnostics(path, items);
                     });
    f.chat->setLsp(&manager);
    f.chat->setDiagnostics(&model);

    // Язык — из реестра: расширение .json получает сервер, а не пустую строку.
    QCOMPARE(manager.languageForPath(a), QStringLiteral("json"));
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsPullDiagnostics(a), 60000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_pull"), QStringLiteral("diagnostics"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("a.json")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что с ошибками?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 60000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("diagnostics"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    qInfo("[INFO] TOOL live=json diagnostics: %s", qPrintable(card));
    // Запятая в третьей строке, с единицы — как видит человек.
    QVERIFY2(card.contains(QStringLiteral("a.json:3: ошибка")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("ошибок 1")), qPrintable(card));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    f.chat->setDiagnostics(nullptr);
    qunsetenv("CHUI_LSP_JSON");
    qunsetenv("CHUI_LSP_INI");
}

// Живой прогон сетевых инструментов моделью (TASKS.md, P2). До ключа сеть
// проверялась только нами: `TestWebTools::livePages` снимал страницы сам, а
// зовёт ли модель `web_fetch` и что она делает с 12 КБ текста и шапкой — не
// видел никто. Задача называет адрес и просит цифры из шапки: без вызова
// инструмента ответить нечем, поэтому «позвала» — факт, а не догадка.
void TestChatController::liveModelFetchesPage()
{
    const QString skip = liveAiSkipReason();
    if (!skip.isEmpty())
        QSKIP(qPrintable(skip));

    const AiSettings settings = liveAiSettings();
    QVERIFY2(!settings.apiKey.isEmpty(), "ключ не найден ни в окружении, ни в ai.ini");

    // Транспорт настоящий: подмена проверена в webFetch* выше, а здесь предмет —
    // живая сеть и живая модель. Каталог проекта нужен не сети, а схеме: без
    // существующего корня toolsEnabled() false, и модель инструментов не видит
    // вовсе (первый прогон так и ответил — по памяти, без вызова). Каталог
    // пустой: файловым инструментам в нём делать нечего.
    QTemporaryDir project;
    QVERIFY(project.isValid());
    ChatController chat;
    chat.setProjectRoot(project.path());
    chat.setMode(QStringLiteral("agent"));
    chat.setAccess(QStringLiteral("full"));
    chat.applySettings(settings.apiKey, settings.baseUrl, settings.model, settings.maxTokens,
                       settings.temperature);

    struct Turn
    {
        qint64 ms = -1; // -1 — не уложились в дедлайн
        QStringList tools;
        QString output; // вывод последнего вызова: он же — сообщение модели
        QString answer; // последний непустой ответ ассистента
        int toolMs = 0;
        bool ok = false;
    };

    // Ход целиком: пока модель шагает, вопрос (если переспросит) закрывает
    // прогон, а не человек. Дедлайн щедрый и конечный: зациклившуюся модель
    // ждать не надо.
    const auto runTurn = [&chat](const QString &text) {
        Turn turn;
        const int first = chat.rowCount();
        QElapsedTimer clock;
        clock.start();
        chat.sendRequest(QVariantMap{{QStringLiteral("text"), text}});
        constexpr int kDeadlineMs = 180000;
        while (chat.busy() && clock.elapsed() < kDeadlineMs) {
            QTest::qWait(100);
            if (chat.promptPending())
                chat.answerPrompt(promptRowOf(chat), QStringLiteral("да, так и делай"));
        }
        if (chat.busy()) {
            chat.cancel();
            return turn;
        }
        turn.ms = clock.elapsed();
        for (int row = first; row < chat.rowCount(); ++row) {
            const QString kind = chat.data(chat.index(row), ChatController::KindRole).toString();
            if (kind == QLatin1String("tool")) {
                turn.tools.append(
                    chat.data(chat.index(row), ChatController::ToolNameRole).toString());
                turn.output = chat.data(chat.index(row), ChatController::TextRole).toString();
                turn.toolMs = chat.data(chat.index(row), ChatController::ToolMsRole).toInt();
                turn.ok = chat.data(chat.index(row), ChatController::ToolOkRole).toBool();
            } else if (kind == QLatin1String("assistant")) {
                const QString answer =
                    chat.data(chat.index(row), ChatController::TextRole).toString();
                if (!answer.trimmed().isEmpty())
                    turn.answer = answer;
            }
        }
        return turn;
    };

    // 1. Маленькая страница: про код ответа и текст можно узнать только вызовом —
    // обе цифры есть в шапке, которую собирает WebTools::formatPage.
    const Turn page = runTurn(QStringLiteral(
        "Через web_fetch открой https://example.com/ и ответь одним сообщением: какой http-код "
        "в шапке ответа и что написано в тексте страницы. Адрес ничем не заменяй."));
    const QString trace = page.tools.isEmpty() ? QStringLiteral("(вызовов не было)")
                                               : page.tools.join(QStringLiteral(" → "));
    qInfo().noquote() << "живой ход 1:" << trace << "·" << page.ms << "мс";
    QVERIFY2(page.ms >= 0, "ход 1 не уложился в 180 с");
    QVERIFY2(page.tools.contains(QStringLiteral("web_fetch")),
             qPrintable(QStringLiteral("модель не позвала web_fetch: %1").arg(trace)));
    QVERIFY2(page.ok, qPrintable(page.output.left(300)));
    // Шапка в карточке — та же строка, что ушла модели (completeCallAsync получает
    // ровно этот output): видно и адрес, и код.
    QVERIFY2(page.output.contains(QStringLiteral("url: https://example.com/")),
             qPrintable(page.output.left(300)));
    QVERIFY2(page.output.contains(QStringLiteral("http: 200")), qPrintable(page.output.left(300)));
    // Текст страницы дошёл, а не одна шапка. Замен-заменителей быть не должно:
    // их даёт неверная кодировка, а не сеть.
    QVERIFY(page.output.size() > 100);
    QVERIFY(!page.output.contains(QChar(0xFFFD)));
    // Модель прочитала шапку: код назван в ответе.
    QVERIFY2(page.answer.contains(QStringLiteral("200")), qPrintable(page.answer));
    qInfo().noquote() << "ответ 1:" << page.answer.left(300);

    // 2. Статья, которая в 12 КБ не влезает: потолок вывода проверяется только на
    // тексте длиннее него. react.dev для этого не годится — 252 КБ вёрстки дают
    // 8149 символов текста (это и записано живьём в livePages), а вот статья
    // Википедии даёт десятки килобайт, и «… ответ обрезан» в выводе — это
    // clipToBytes, а не сеть. Модель о пометке спрашивают прямо: видно, доходит
    // ли до неё факт обрезки вместе с текстом.
    const Turn heavy = runTurn(QStringLiteral(
        "Через web_fetch открой https://ru.wikipedia.org/wiki/Qt и ответь одним сообщением: "
        "сколько примерно символов текста ты получил, было ли в конце пометка об обрезке и о чём "
        "эта страница. Оценивай по полученному тексту, а не по памяти."));
    const QString heavyTrace = heavy.tools.isEmpty() ? QStringLiteral("(вызовов не было)")
                                                     : heavy.tools.join(QStringLiteral(" → "));
    qInfo().noquote() << "живой ход 2:" << heavyTrace << "·" << heavy.ms << "мс";
    QVERIFY2(heavy.ms >= 0, "ход 2 не уложился в 180 с");
    QVERIFY2(heavy.tools.contains(QStringLiteral("web_fetch")),
             qPrintable(QStringLiteral("модель не позвала web_fetch: %1").arg(heavyTrace)));
    QVERIFY2(heavy.ok, qPrintable(heavy.output.left(300)));
    QVERIFY2(heavy.output.contains(QStringLiteral("http: 200")),
             qPrintable(heavy.output.left(300)));
    QVERIFY2(heavy.output.contains(QStringLiteral("url: https://ru.wikipedia.org/wiki/Qt")),
             qPrintable(heavy.output.left(300)));
    // Потолок 12 КБ вместе с шапкой — на этой же странице своим запросом:
    // карточка о размере ушедшего модели молчит (в ней только начало вывода,
    // kToolFeedLines), а formatPage — та же функция, которой контроллер
    // собирает вывод.
    const QString article = QStringLiteral("https://ru.wikipedia.org/wiki/Qt");
    const LivePage wiki = fetchLive(article);
    QVERIFY2(wiki.error.isEmpty(), qPrintable(wiki.error));
    const QString wikiText = WebTools::pageText(wiki.body, wiki.contentType);
    const QString wikiOut = WebTools::formatPage(QUrl(article), wiki.status, wiki.contentType,
                                                 wiki.body.size(), false, wikiText);
    const int split = wikiOut.indexOf(QStringLiteral("\n---\n"));
    QVERIFY(split > 0);
    // Потолок считается в байтах UTF-8 (kFetchTextLimit), а QString::size() —
    // единицы UTF-16: 12 000 символов кириллицы проходили бы как 24 КБ. Поэтому
    // и здесь байты, а не length().
    const int outBytes = int(wikiOut.toUtf8().size());
    const int headBytes = int(wikiOut.left(split).toUtf8().size());
    const int textBytes = outBytes - headBytes - 5; // минус "\n---\n"
    qInfo("[INFO] WEB live=12КБ html=%d текст=%d симв. вывод=%d Б (шапка %d Б, текст %d Б), "
          "лента=%d симв.",
          int(wiki.body.size()), int(wikiText.size()), outBytes, headBytes, textBytes,
          int(heavy.output.size()));
    // Карточка короче вывода: в ленте видно начало, а модели ушёл потолок. Если
    // это перестанет быть так, сравнение поймает.
    QVERIFY2(heavy.output.size() < wikiOut.size(),
             qPrintable(QStringLiteral("в карточке не меньше, чем в выводе: %1 против %2")
                            .arg(heavy.output.size())
                            .arg(wikiOut.size())));
    // Страница правда длиннее потолка — иначе обрезать было бы нечего, и
    // проверка говорила бы о маленькой странице.
    QVERIFY2(wikiOut.contains(QStringLiteral("… ответ обрезан")),
             qPrintable(QStringLiteral("обрезки нет, текст %1 симв.").arg(wikiText.size())));
    QVERIFY2(outBytes <= WebTools::kFetchTextLimit + headBytes + 20,
             qPrintable(QStringLiteral("вывод больше потолка: %1 Б").arg(outBytes)));
    // Шапка не съедает потолок: текста в выводе почти столько, сколько обещано.
    QVERIFY2(textBytes > WebTools::kFetchTextLimit - 300,
             qPrintable(QStringLiteral("текста меньше потолка: %1 Б").arg(textBytes)));

    // Ответ — про эту страницу, а не про сеть вообще: имя из текста названо.
    QVERIFY2(heavy.answer.contains(QStringLiteral("Qt")), qPrintable(heavy.answer));
    // Обрезку модель назвала сама — значит, пометка доехала до неё вместе с
    // текстом, а не осталась в нашем коде.
    const bool noticed = heavy.answer.contains(QStringLiteral("обрезан"));
    qInfo().noquote() << "ответ 2:" << heavy.answer.left(400) << "· обрезку назвал:" << noticed;
    QVERIFY2(noticed, qPrintable(heavy.answer));

    // Бюджет времени сети: цифры, а не ощущение. Вызов живёт в потолке 20 с,
    // ход — в бюджете 45 с на сеть; здесь один вызов на ход, поэтому видно,
    // сколько именно секунд отпущено модели, а сколько съела наша сеть.
    QVERIFY2(page.toolMs < WebTools::kFetchTimeoutMs,
             qPrintable(QStringLiteral("вызов дольше потолка: %1 мс").arg(page.toolMs)));
    QVERIFY2(heavy.toolMs < WebTools::kFetchTimeoutMs,
             qPrintable(QStringLiteral("вызов дольше потолка: %1 мс").arg(heavy.toolMs)));
    qInfo("[INFO] WEB live моделью: пример=%dмс/%lldмс ход, статья=%dмс/%lldмс ход, "
          "шапка=%d Б (потолок вызова %d мс, бюджет хода %d с)",
          page.toolMs, page.ms, heavy.toolMs, heavy.ms, headBytes, WebTools::kFetchTimeoutMs,
          WebTools::kWebSecondsPerTurn);
}

// ── ask_user: вёрстка карточки вопроса ───────────────────────────────────────
// Пиксельных тестов в проекте нет, поэтому карточка проверяется живьём:
// qml/PromptCard.qml собирается в модуль ChuiIde (см. tests/CMakeLists.txt),
// поднимается QML-движком без окна — и тест смотрит то, что иначе видно только
// на снимке CHUI_DEBUG_SHOT: шапку с остатком времени, нумерацию вариантов,
// поле ответа, подпись после ответа и то, что клик уходит сигналом.
class TestPromptCard : public QObject
{
    Q_OBJECT

private slots:
    void pendingShowsQuestionOptionsAndCountdown();
    void answeredHidesControlsAndShowsAnswer();
    void answerAndSkipGoBySignals();
};

namespace {
// Карточка из того же файла, что и в приложении: если вёрстка уедет,
// тест это заметит — копии файла в тестах нет.
struct Card
{
    QQmlEngine engine;
    std::unique_ptr<QObject> object;
    QQuickItem *item = nullptr;

    bool open(const QVariantMap &props = QVariantMap())
    {
        // Тип берётся из модуля ChuiIde (qmldir собирается из qml/ приложения),
        // а не по пути к файлу: так тест ловит и то, что карточка забыта в
        // QML_FILES, и то, что она переименована.
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral("import ChuiIde\nPromptCard {}"), QUrl());
        object.reset(component.create());
        if (!object) {
            qWarning("PromptCard: %s", qUtf8Printable(component.errorString()));
            return false;
        }
        item = qobject_cast<QQuickItem *>(object.get());
        if (!item) {
            qWarning("PromptCard: корень не Item (QQuickItem)");
            return false;
        }
        object->setProperty("autoFocus", false); // окна нет — фокус некуда
        object->setProperty("width", 480);       // раскладка как в ленте
        for (auto it = props.cbegin(); it != props.cend(); ++it)
            object->setProperty(it.key().toUtf8().constData(), it.value());
        return true;
    }

    QObject *child(const char *name) const
    {
        return item ? item->findChild<QObject *>(QString::fromLatin1(name)) : nullptr;
    }

    QString text(const char *name) const
    {
        QObject *obj = child(name);
        return obj ? obj->property("text").toString() : QString();
    }

    bool visibleOf(const char *name) const
    {
        QObject *obj = child(name);
        return obj ? obj->property("visible").toBool() : false;
    }

    // Варианты создаёт Repeater: у делегатов QObject-родитель — сам Repeater,
    // поэтому findChild по карточке их не видит, а itemAt(count) — видит.
    QObject *optionsRepeater() const { return child("promptOptions"); }

    int optionCount() const
    {
        QObject *repeater = optionsRepeater();
        return repeater ? repeater->property("count").toInt() : -1;
    }

    QObject *optionAt(int index) const
    {
        QObject *repeater = optionsRepeater();
        QQuickItem *button = nullptr;
        if (!repeater ||
            !QMetaObject::invokeMethod(repeater, "itemAt", Q_RETURN_ARG(QQuickItem *, button),
                                       Q_ARG(int, index)))
            return nullptr;
        return button;
    }
};
} // namespace

// Открытая карточка: вопрос, нумерованные варианты, поле и обе кнопки,
// а в шапке — пауза хода и остаток времени из модели.
void TestPromptCard::pendingShowsQuestionOptionsAndCountdown()
{
    Card card;
    QVERIFY(card.open(
        {{QStringLiteral("question"), QStringLiteral("Править?")},
         {QStringLiteral("options"),
          QStringList{QStringLiteral("да"), QStringLiteral("нет"), QStringLiteral("покажи план")}},
         {QStringLiteral("countdown"), QStringLiteral("осталось 14:59")}}));

    QCOMPARE(card.text("promptQuestion"), QStringLiteral("Править?"));
    QCOMPARE(card.text("promptHeader"),
             QStringLiteral("вопрос агента · ждёт ответа · осталось 14:59"));

    QCOMPARE(card.optionCount(), 3);
    QObject *first = card.optionAt(0);
    QObject *third = card.optionAt(2);
    QVERIFY(first && third);
    QCOMPARE(first->property("text").toString(), QStringLiteral("1. да"));
    QCOMPARE(third->property("text").toString(), QStringLiteral("3. покажи план"));

    // Свой ответ: поле и кнопки видны, подписи — как в карточке.
    QVERIFY(card.visibleOf("promptOptionsFlow"));
    QVERIFY(card.visibleOf("promptInputRow"));
    QVERIFY(card.child("promptAnswer"));
    QCOMPARE(card.text("promptSubmit"), QStringLiteral("Ответить"));
    QCOMPARE(card.text("promptSkip"), QStringLiteral("Пропустить"));
    // Подписи ответа у открытого вопроса нет.
    QVERIFY(!card.visibleOf("promptAnswerLabel"));

    // Без таймаута в шапке нет счётчика, но пауза названа.
    Card noTimeout;
    QVERIFY(noTimeout.open({{QStringLiteral("question"), QStringLiteral("Править?")}}));
    QCOMPARE(noTimeout.text("promptHeader"), QStringLiteral("вопрос агента · ждёт ответа"));
}

// Закрытая карточка: кнопки и поле убраны, вместо них — что выбрали.
void TestPromptCard::answeredHidesControlsAndShowsAnswer()
{
    Card card;
    QVERIFY(card.open({{QStringLiteral("question"), QStringLiteral("Править?")},
                       {QStringLiteral("options"), QStringList{QStringLiteral("да")}},
                       {QStringLiteral("answered"), true},
                       {QStringLiteral("answer"), QStringLiteral("нет")},
                       {QStringLiteral("countdown"), QStringLiteral("осталось 14:59")}}));

    QCOMPARE(card.text("promptHeader"), QStringLiteral("вопрос агента"));
    QVERIFY(!card.visibleOf("promptOptionsFlow"));
    QVERIFY(!card.visibleOf("promptInputRow"));
    QVERIFY(card.visibleOf("promptAnswerLabel"));
    QCOMPARE(card.text("promptAnswerLabel"), QStringLiteral("→ нет"));

    // Пропуск без ответа так и подписан: карточка не врёт о решении.
    Card skipped;
    QVERIFY(skipped.open({{QStringLiteral("answered"), true}}));
    QCOMPARE(skipped.text("promptAnswerLabel"), QStringLiteral("→ без ответа"));
}

// Решение уходит сигналами: пустое поле не отправляется, вариант и «Ответить»
// дают chosen, «Пропустить» — skipped. Сама карточка ничего не знает о модели.
void TestPromptCard::answerAndSkipGoBySignals()
{
    Card card;
    QVERIFY(card.open(
        {{QStringLiteral("question"), QStringLiteral("Править?")},
         {QStringLiteral("options"), QStringList{QStringLiteral("да"), QStringLiteral("нет")}}}));
    QSignalSpy chosen(card.object.get(), SIGNAL(chosen(QString)));
    QSignalSpy skipped(card.object.get(), SIGNAL(skipped()));
    QVERIFY(chosen.isValid());
    QVERIFY(skipped.isValid());

    // Пустое поле — не ответ: для него есть «Пропустить».
    QMetaObject::invokeMethod(card.object.get(), "submit");
    QCOMPARE(chosen.count(), 0);

    card.child("promptAnswer")->setProperty("text", QStringLiteral("  свой ответ \n"));
    QMetaObject::invokeMethod(card.object.get(), "submit");
    QCOMPARE(chosen.count(), 1);
    QCOMPARE(chosen.at(0).at(0).toString(), QStringLiteral("свой ответ"));
    // Поле очищено: тот же текст не отправится дважды.
    QCOMPARE(card.child("promptAnswer")->property("text").toString(), QString());

    // Клик по варианту — тоже ответ, и уходит текстом варианта.
    QObject *second = card.optionAt(1);
    QVERIFY(second);
    QMetaObject::invokeMethod(second, "clicked");
    QCOMPARE(chosen.count(), 2);
    QCOMPARE(chosen.at(1).at(0).toString(), QStringLiteral("нет"));

    QMetaObject::invokeMethod(card.object.get(), "skip");
    QCOMPARE(skipped.count(), 1);
    QCOMPARE(chosen.count(), 2); // пропуск — не ответ
}

// ── пилюля композера: подпись, placeholder и доступность выбора ──────────────
// Пилюля — единственный контрол, который показывает состояние и раскрывает
// меню вариантов. Проверяем то, чего не видно на снимке: подпись
// «подпись: значение», placeholder вместо значения, когда выбирать нечего,
// и то, что без вариантов (или при selectable = false) меню не открывается.
class TestPill : public QObject
{
    Q_OBJECT

private slots:
    void labelShowsCaptionAndValue();
    void noChoiceStaysLabel();
    void iconComesFromOption();
    void labelCanBeHidden();
};

namespace {
struct Pill
{
    QQmlEngine engine;
    std::unique_ptr<QObject> object;
    QQuickItem *item = nullptr;

    bool open(const QVariantMap &props = QVariantMap())
    {
        // Тип берётся из модуля ChuiIde — того же, что в приложении: копии файла нет.
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral("import ChuiIde\nPill {}"), QUrl());
        object.reset(component.create());
        if (!object) {
            qWarning("Pill: %s", qUtf8Printable(component.errorString()));
            return false;
        }
        item = qobject_cast<QQuickItem *>(object.get());
        if (!item) {
            qWarning("Pill: корень не Item (QQuickItem)");
            return false;
        }
        for (auto it = props.cbegin(); it != props.cend(); ++it)
            object->setProperty(it.key().toUtf8().constData(), it.value());
        return true;
    }

    QString stringOf(const char *name) const
    {
        return object ? object->property(name).toString() : QString();
    }

    bool boolOf(const char *name) const { return object && object->property(name).toBool(); }

    QColor colorOf(const char *name) const
    {
        return object ? object->property(name).value<QColor>() : QColor();
    }
};
} // namespace

// Подпись пилюли — «подпись: значение», а не голый ключ: в композере четыре
// пилюли подряд, и по одному «Авто» не понять, о чём оно.
void TestPill::labelShowsCaptionAndValue()
{
    Pill pill;
    QVERIFY(pill.open(
        {// подпись и варианты — как в композере
         {QStringLiteral("caption"), QStringLiteral("Размышления")},
         {QStringLiteral("currentKey"), QStringLiteral("high")},
         {QStringLiteral("options"),
          QVariantList{QVariantMap{{QStringLiteral("key"), QStringLiteral("auto")},
                                   {QStringLiteral("title"), QStringLiteral("Авто")}},
                       QVariantMap{{QStringLiteral("key"), QStringLiteral("high")},
                                   {QStringLiteral("title"), QStringLiteral("Высокая")}}}}}));
    QCOMPARE(pill.stringOf("label"), QStringLiteral("Размышления: Высокая"));
    QVERIFY(pill.boolOf("clickable"));

    // Ключа нет среди вариантов (модель пропала из /models) — показываем сам
    // ключ, а не прочерк: человек должен видеть, что именно выбрано.
    Pill unknown;
    QVERIFY(unknown.open({{QStringLiteral("currentKey"), QStringLiteral("test-model")}}));
    QCOMPARE(unknown.stringOf("label"), QStringLiteral("test-model"));
    QVERIFY(!unknown.boolOf("clickable"));
}

// У провайдера нет думающей модели — выбирать нечего: пилюля остаётся
// подписью с placeholder, а меню не открывается.
void TestPill::noChoiceStaysLabel()
{
    Pill pill;
    QVERIFY(pill.open({{QStringLiteral("caption"), QStringLiteral("Размышления")},
                       {QStringLiteral("currentKey"), QStringLiteral("auto")},
                       {QStringLiteral("selectable"), false},
                       {QStringLiteral("placeholder"), QStringLiteral("нет модели")}}));
    QCOMPARE(pill.stringOf("label"), QStringLiteral("Размышления: нет модели"));
    QVERIFY(!pill.boolOf("clickable"));
}

// Значок берётся из выбранного варианта: у «Размышлений» лампочка одна, а цвет
// по уровню разный, поэтому рисунок и краска живут в options, а не в пилюле.
void TestPill::iconComesFromOption()
{
    auto option = [](const QString &key, const QString &title, const QString &tint) {
        return QVariantMap{{QStringLiteral("key"), key},
                           {QStringLiteral("title"), title},
                           {QStringLiteral("icon"), QStringLiteral("bulb")},
                           {QStringLiteral("tint"), tint}};
    };
    Pill pill;
    QVERIFY(pill.open({{QStringLiteral("caption"), QStringLiteral("Размышления")},
                       {QStringLiteral("currentKey"), QStringLiteral("high")},
                       {QStringLiteral("options"),
                        QVariantList{option(QStringLiteral("auto"), QStringLiteral("Авто"),
                                            QStringLiteral("#8a8a8a")),
                                     option(QStringLiteral("high"), QStringLiteral("Высокая"),
                                            QStringLiteral("#db34f2"))}}}));
    QCOMPARE(pill.stringOf("iconKind"), QStringLiteral("bulb"));
    QCOMPARE(pill.colorOf("iconColor"), QColor(QStringLiteral("#db34f2")));

    // Выбора нет — остаётся значок самой пилюли, но тусклый: подпись
    // «нет модели» без картинки выпадала бы из ряда соседних пилюль.
    Pill dead;
    QVERIFY(dead.open({{QStringLiteral("icon"), QStringLiteral("bulb")},
                       {QStringLiteral("selectable"), false},
                       {QStringLiteral("currentKey"), QStringLiteral("auto")}}));
    QCOMPARE(dead.stringOf("iconKind"), QStringLiteral("bulb"));
    QVERIFY(dead.colorOf("iconColor").alpha() > 0);
    QVERIFY(dead.colorOf("iconColor").alpha() < 255);
}

// Пилюля доступа живёт без подписи — только замок: «Спрашивать» и «Полный
// доступ» длиной с три соседние пилюли, а состояние читается по дужке.
// Значок и меню вариантов при этом никуда не деваются, а если значка нет,
// подпись остаётся: пустое пятно вместо пилюли ничего не сказало бы.
void TestPill::labelCanBeHidden()
{
    const QVariantList locks{QVariantMap{{QStringLiteral("key"), QStringLiteral("ask")},
                                         {QStringLiteral("title"), QStringLiteral("Спрашивать")},
                                         {QStringLiteral("icon"), QStringLiteral("lock")}},
                             QVariantMap{{QStringLiteral("key"), QStringLiteral("full")},
                                         {QStringLiteral("title"), QStringLiteral("Полный доступ")},
                                         {QStringLiteral("icon"), QStringLiteral("lockOpen")}}};

    Pill pill;
    QVERIFY(pill.open({{QStringLiteral("currentKey"), QStringLiteral("full")},
                       {QStringLiteral("options"), locks}}));
    QVERIFY(pill.boolOf("labelVisible"));

    Pill iconOnly;
    QVERIFY(iconOnly.open({{QStringLiteral("currentKey"), QStringLiteral("full")},
                           {QStringLiteral("options"), locks},
                           {QStringLiteral("showLabel"), false}}));
    QVERIFY(!iconOnly.boolOf("labelVisible"));
    QCOMPARE(iconOnly.stringOf("iconKind"), QStringLiteral("lockOpen"));
    QVERIFY(iconOnly.boolOf("clickable")); // меню вариантов остаётся

    // Значка нет — прятать нечего: подпись остаётся, пилюля не пустеет.
    Pill bare;
    QVERIFY(bare.open({{QStringLiteral("currentKey"), QStringLiteral("full")},
                       {QStringLiteral("showLabel"), false}}));
    QVERIFY(bare.boolOf("labelVisible"));
    QCOMPARE(bare.stringOf("label"), QStringLiteral("full"));
}

// ---------------------------------------------------------------------------
// Терминал: разбор потока байт и сетка экрана
// ---------------------------------------------------------------------------

namespace {

QString screenLine(const VtScreen &screen, int row)
{
    QString text;
    for (int column = 0; column < screen.columns(); ++column) {
        const VtScreen::Cell cell = screen.cellAt(row, column);
        if (cell.wide == 2)
            continue;
        const char32_t codepoint = cell.ch;
        text += QString::fromUcs4(&codepoint, 1);
    }
    while (text.endsWith(QLatin1Char(' ')))
        text.chop(1);
    return text;
}

bool screenContains(const VtScreen &screen, const QString &needle)
{
    for (int row = 0; row < screen.rows(); ++row) {
        if (screenLine(screen, row).contains(needle))
            return true;
    }
    return false;
}

} // namespace

class TestVtScreen : public QObject
{
    Q_OBJECT

private slots:
    void plainTextAndWrap();
    void utf8SplitAcrossChunks();
    void sgrAttributesAndColors();
    void truecolorAndExtendedColors();
    void cursorMovementAndErase();
    void scrollbackKeepsHistory();
    void alternateScreenRestoresMain();
    void decGraphicsForBoxDrawing();
    void deviceStatusReportReplies();
    void oscSetsTitle();
    void wideCharsOccupyTwoCells();
    void eraseAndInsertShiftText();
    void resizeKeepsScrollbackWidth();
    void tabStopsMoveCursor();
    void writeAfterLastColumnWaitsForWrap();
};

// Обычный текст переносится по границе последней колонки: на конце строки
// курсор остаётся с флагом «перенос отложен», иначе перенос срабатывал бы
// раньше времени и последняя колонка простаивала.
void TestVtScreen::writeAfterLastColumnWaitsForWrap()
{
    VtScreen screen(3, 2);
    screen.feedText(QStringLiteral("abc"));
    QCOMPARE(screen.cursorRow(), 0);
    QCOMPARE(screen.cursorColumn(), 2);

    screen.feedText(QStringLiteral("d"));
    QCOMPARE(screen.cursorRow(), 1);
    QCOMPARE(screen.cursorColumn(), 1);
    QCOMPARE(screenLine(screen, 0), QStringLiteral("abc"));
    QCOMPARE(screenLine(screen, 1), QStringLiteral("d"));
}

void TestVtScreen::plainTextAndWrap()
{
    VtScreen screen(5, 2);
    screen.feedText(QStringLiteral("abcdefg"));
    QCOMPARE(screenLine(screen, 0), QStringLiteral("abcde"));
    QCOMPARE(screenLine(screen, 1), QStringLiteral("fg"));
}

// UTF-8 может разрезаться между двумя read(): парсер обязан помнить
// недописанный кодпоинт, иначе кириллица в выводе превратится в мусор.
void TestVtScreen::utf8SplitAcrossChunks()
{
    VtScreen screen(10, 2);
    const QByteArray encoded = QStringLiteral("ж").toUtf8();
    QCOMPARE(encoded.size(), 2);
    screen.feed(encoded.left(1));
    QCOMPARE(screenLine(screen, 0), QString());
    screen.feed(encoded.mid(1));
    QCOMPARE(screenLine(screen, 0), QStringLiteral("ж"));

    // А ещё ESC внутри недописанной последовательности не должен ломать парсер.
    screen.feed(QByteArray::fromHex("d0"));
    screen.feedText(QStringLiteral("ok"));
    QCOMPARE(screenLine(screen, 0), QStringLiteral("жok"));
}

void TestVtScreen::sgrAttributesAndColors()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("\x1b[1;31mX\x1b[0mY"));

    const VtScreen::Cell bold = screen.cellAt(0, 0);
    QVERIFY(bold.ch == U'X');
    QVERIFY(bold.attrs & VtScreen::AttrBold);
    QCOMPARE(int(bold.fg.kind), int(VtScreen::Color::Indexed));
    QCOMPARE(int(bold.fg.index), 1);

    const VtScreen::Cell plain = screen.cellAt(0, 1);
    QVERIFY(plain.ch == U'Y');
    QCOMPARE(int(plain.attrs), 0);
    QCOMPARE(int(plain.fg.kind), int(VtScreen::Color::Default));
}

void TestVtScreen::truecolorAndExtendedColors()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("\x1b[38;2;10;20;30mA\x1b[48;5;200mB"));

    const VtScreen::Cell a = screen.cellAt(0, 0);
    QCOMPARE(int(a.fg.kind), int(VtScreen::Color::Rgb));
    QCOMPARE(int(a.fg.red), 10);
    QCOMPARE(int(a.fg.green), 20);
    QCOMPARE(int(a.fg.blue), 30);

    const VtScreen::Cell b = screen.cellAt(0, 1);
    QCOMPARE(int(b.bg.kind), int(VtScreen::Color::Indexed));
    QCOMPARE(int(b.bg.index), 200);
}

void TestVtScreen::cursorMovementAndErase()
{
    VtScreen screen(10, 3);
    screen.feedText(QStringLiteral("hello"));
    screen.feedText(QStringLiteral("\x1b[2;3H")); // CUP: строка 2, колонка 3
    QCOMPARE(screen.cursorRow(), 1);
    QCOMPARE(screen.cursorColumn(), 2);

    screen.feedText(QStringLiteral("\x1b[H\x1b[2J")); // домой + весь экран
    QCOMPARE(screen.cursorRow(), 0);
    QCOMPARE(screen.cursorColumn(), 0);
    QCOMPARE(screenLine(screen, 0), QString());
}

void TestVtScreen::scrollbackKeepsHistory()
{
    VtScreen screen(5, 2);
    screen.feedText(QStringLiteral("a\r\nb\r\nc"));
    QCOMPARE(screen.scrollbackCount(), 1);
    QCOMPARE(screenLine(screen, -1), QStringLiteral("a"));
    QCOMPARE(screenLine(screen, 0), QStringLiteral("b"));
    QCOMPARE(screenLine(screen, 1), QStringLiteral("c"));

    screen.scrollBy(1);
    QCOMPARE(screen.scrollOffset(), 1);
    screen.scrollToBottom();
    QCOMPARE(screen.scrollOffset(), 0);
}

void TestVtScreen::alternateScreenRestoresMain()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("main"));
    screen.feedText(QStringLiteral("\x1b[?1049h"));
    QVERIFY(screen.alternateScreen());
    QCOMPARE(screenLine(screen, 0), QString());

    // Курсор при входе в альтернативный экран сохраняется (как в xterm):
    // приложения сами делают clear+home, здесь повторяем этот шаг.
    screen.feedText(QStringLiteral("\x1b[Halt"));
    QCOMPARE(screenLine(screen, 0), QStringLiteral("alt"));

    screen.feedText(QStringLiteral("\x1b[?1049l"));
    QVERIFY(!screen.alternateScreen());
    QCOMPARE(screenLine(screen, 0), QStringLiteral("main"));
    QCOMPARE(screen.cursorColumn(), 4);
}

// htop/ncurses рисуют рамки через DEC special graphics — без этой таблицы
// на экране получаются буквы q, x, l вместо линий.
void TestVtScreen::decGraphicsForBoxDrawing()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("\x1b(0q\x1b(Bq"));
    QVERIFY(screen.cellAt(0, 0).ch == 0x2500); // ─
    QVERIFY(screen.cellAt(0, 1).ch == U'q');
}

void TestVtScreen::deviceStatusReportReplies()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("ab"));
    screen.feedText(QStringLiteral("\x1b[6n"));
    QCOMPARE(screen.takeReply(), QByteArrayLiteral("\x1b[1;3R"));
    QCOMPARE(screen.takeReply(), QByteArray());

    screen.feedText(QStringLiteral("\x1b[5n"));
    QCOMPARE(screen.takeReply(), QByteArrayLiteral("\x1b[0n"));
}

void TestVtScreen::oscSetsTitle()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("\x1b]0;hello\x07"));
    QCOMPARE(screen.title(), QStringLiteral("hello"));

    screen.feedText(QStringLiteral("\x1b]2;мир\x1b\\"));
    QCOMPARE(screen.title(), QStringLiteral("мир"));
}

void TestVtScreen::wideCharsOccupyTwoCells()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("中a"));
    QCOMPARE(int(screen.cellAt(0, 0).wide), 1);
    QCOMPARE(int(screen.cellAt(0, 1).wide), 2);
    QVERIFY(screen.cellAt(0, 0).ch == 0x4E2D);
    QVERIFY(screen.cellAt(0, 2).ch == U'a');
    QCOMPARE(screen.cursorColumn(), 3);
}

void TestVtScreen::eraseAndInsertShiftText()
{
    VtScreen screen(6, 2);
    screen.feedText(QStringLiteral("abcdef\x1b[H"));
    screen.feedText(QStringLiteral("\x1b[2@")); // вставить две пустые ячейки
    QCOMPARE(screenLine(screen, 0), QStringLiteral("  abcd"));
    screen.feedText(QStringLiteral("\x1b[2P")); // удалить две ячейки
    QCOMPARE(screenLine(screen, 0), QStringLiteral("abcd"));
}

void TestVtScreen::resizeKeepsScrollbackWidth()
{
    VtScreen screen(5, 2);
    screen.feedText(QStringLiteral("a\r\nb\r\nc"));
    QCOMPARE(screen.scrollbackCount(), 1);

    screen.resize(8, 3);
    QCOMPARE(screen.columns(), 8);
    QCOMPARE(screen.rows(), 3);
    QVERIFY(screen.cellAt(-1, 7).ch == U' ');

    screen.resize(3, 2);
    QCOMPARE(screen.columns(), 3);
    QVERIFY(screen.cellAt(-1, 2).ch == U' ');
    QVERIFY(screen.cellAt(-1, 3).ch == U' ');
}

void TestVtScreen::tabStopsMoveCursor()
{
    VtScreen screen(20, 1);
    screen.feedText(QStringLiteral("\tX"));
    QCOMPARE(screen.cursorColumn(), 9);
    QVERIFY(screen.cellAt(0, 8).ch == U'X');
}

// ---------------------------------------------------------------------------
// История команд терминала: накопитель строки ввода (байты — без PTY),
// список по проектам (файл — во временном каталоге) и вкладки панели.
// ---------------------------------------------------------------------------

class TestTerminalHistory : public QObject
{
    Q_OBJECT

private slots:
    void trackerCollectsTypedLine();
    void trackerBackspaceKeepsUtf8();
    void trackerForgetsEditedLine();
    void trackerAcceptsBracketedPaste();
    void trackerCtrlCClearsLine();
    void historyDedupesAndCaps();
    void historyIsPerProject();
    void historyRoundTripsThroughFile();
    void historyForgetsAndClears();
};

void TestTerminalHistory::trackerCollectsTypedLine()
{
    CommandLineTracker tracker;
    QCOMPARE(tracker.feed(QByteArrayLiteral("cmake --build build\r")),
             QStringList{QStringLiteral("cmake --build build")});
    QCOMPARE(tracker.buffer(), QString());
    // Пустой Enter (и вторая половина CRLF) команду не рождает.
    QVERIFY(tracker.feed(QByteArrayLiteral("\r\n")).isEmpty());
}

void TestTerminalHistory::trackerBackspaceKeepsUtf8()
{
    CommandLineTracker tracker;
    // Две кириллические буквы подряд: Backspace должен снять их целиком,
    // а не по байту, иначе в истории окажется обрывок UTF-8.
    tracker.feed(QStringLiteral("сборка").toUtf8());
    const QStringList commands = tracker.feed(QByteArrayLiteral("\x7f\x7f\r"));
    QCOMPARE(commands, QStringList{QStringLiteral("сбор")});
}

void TestTerminalHistory::trackerForgetsEditedLine()
{
    CommandLineTracker tracker;
    tracker.feed(QByteArrayLiteral("git st"));
    // Стрелка вверх подменила строку историей оболочки: что в ней было,
    // накопитель не знает, поэтому команда не записывается вовсе.
    QCOMPARE(tracker.feed(QByteArrayLiteral("\x1b[A\r")), QStringList());
    QVERIFY(tracker.feed(QByteArrayLiteral("\r")).isEmpty());

    // Следующая набранная строка снова попадает в историю: порча относится
    // только к одной строке.
    QCOMPARE(tracker.feed(QByteArrayLiteral("ls\r")), QStringList{QStringLiteral("ls")});
}

void TestTerminalHistory::trackerAcceptsBracketedPaste()
{
    CommandLineTracker tracker;
    // Вставка двух команд: маркеры bracketed paste строку не портят.
    const QStringList commands =
        tracker.feed(QByteArrayLiteral("\x1b[200~ls -la\rgit status\r\x1b[201~"));
    QCOMPARE(commands, QStringList({QStringLiteral("ls -la"), QStringLiteral("git status")}));
    // После вставки набор продолжается с чистой строки.
    QCOMPARE(tracker.feed(QByteArrayLiteral("make\r")), QStringList{QStringLiteral("make")});
}

void TestTerminalHistory::trackerCtrlCClearsLine()
{
    CommandLineTracker tracker;
    QCOMPARE(tracker.feed(QByteArrayLiteral("rm -rf \x03ls\r")), QStringList{QStringLiteral("ls")});
}

void TestTerminalHistory::historyDedupesAndCaps()
{
    TerminalHistory history;
    QVERIFY(history.add(QStringLiteral("/p"), QStringLiteral("ls")));
    QVERIFY(history.add(QStringLiteral("/p"), QStringLiteral("make")));
    // Повтор последней команды историю не меняет.
    QVERIFY(!history.add(QStringLiteral("/p"), QStringLiteral("make")));
    // А повтор не последней — переезжает в конец, как в оболочке.
    QVERIFY(history.add(QStringLiteral("/p"), QStringLiteral("ls")));
    QCOMPARE(history.commands(QStringLiteral("/p")),
             QStringList({QStringLiteral("make"), QStringLiteral("ls")}));
    // recent() — новые сначала: так список показывается в панели.
    QCOMPARE(history.recent(QStringLiteral("/p")),
             QStringList({QStringLiteral("ls"), QStringLiteral("make")}));

    for (int i = 0; i < TerminalHistory::kMaxCommands + 5; ++i)
        history.add(QStringLiteral("/p"), QStringLiteral("cmd%1").arg(i));
    QCOMPARE(history.commands(QStringLiteral("/p")).size(), TerminalHistory::kMaxCommands);
    QCOMPARE(history.commands(QStringLiteral("/p")).last(),
             QStringLiteral("cmd%1").arg(TerminalHistory::kMaxCommands + 4));
}

void TestTerminalHistory::historyIsPerProject()
{
    TerminalHistory history;
    history.add(QStringLiteral("/one"), QStringLiteral("make"));
    history.add(QStringLiteral("/two"), QStringLiteral("ctest"));
    QCOMPARE(history.commands(QStringLiteral("/one")), QStringList{QStringLiteral("make")});
    QCOMPARE(history.commands(QStringLiteral("/two")), QStringList{QStringLiteral("ctest")});
    QVERIFY(history.commands(QStringLiteral("/three")).isEmpty());
}

void TestTerminalHistory::historyRoundTripsThroughFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    qputenv("CHUI_TERMINAL_INI", QFile::encodeName(dir.filePath(QStringLiteral("terminal.ini"))));

    // Ключ проекта — путь с пробелом и кириллицей: в ini он живёт hex-ом,
    // иначе QSettings заведёт группы по «/».
    const QString project = dir.filePath(QStringLiteral("проект с пробелом"));
    {
        TerminalHistory history;
        QVERIFY(history.add(project, QStringLiteral("cmake --build build")));
        QVERIFY(history.add(project, QStringLiteral("echo \"a, b\"")));
        QString error;
        QVERIFY2(history.save(&error), qPrintable(error));
    }

    QVERIFY(QFile::exists(TerminalHistory::filePath()));
    TerminalHistory loaded;
    QString error;
    QVERIFY2(loaded.load(&error), qPrintable(error));
    // Запятая и кавычки в команде переживают ini: значения — JSON-массив.
    QCOMPARE(loaded.commands(project),
             QStringList({QStringLiteral("cmake --build build"), QStringLiteral("echo \"a, b\"")}));

    qunsetenv("CHUI_TERMINAL_INI");
}

void TestTerminalHistory::historyForgetsAndClears()
{
    TerminalHistory history;
    history.add(QStringLiteral("/p"), QStringLiteral("ls"));
    history.add(QStringLiteral("/p"), QStringLiteral("make"));
    QVERIFY(history.remove(QStringLiteral("/p"), QStringLiteral("ls")));
    QVERIFY(!history.remove(QStringLiteral("/p"), QStringLiteral("ls")));
    QCOMPARE(history.commands(QStringLiteral("/p")), QStringList{QStringLiteral("make")});
    history.clear(QStringLiteral("/p"));
    QVERIFY(history.commands(QStringLiteral("/p")).isEmpty());
}

// Вкладки панели: сессии создаются без запуска оболочки, история команд
// складывается в файл (CHUI_TERMINAL_INI — во временном каталоге).
class TestTerminalTabs : public QObject
{
    Q_OBJECT

private slots:
    void addAndSwitch();
    void closeKeepsCurrentValid();
    void workingDirectoryReachesNewSessions();
    void sessionIgnoresFullScreenApps();
    void sessionCommandsReachHistory();
    void inputReturnsToLiveBottom();
};

void TestTerminalTabs::addAndSwitch()
{
    TerminalTabs tabs;
    QCOMPARE(tabs.count(), 0);
    QVERIFY(tabs.current() == nullptr);

    QCOMPARE(tabs.addTab(), 0);
    QCOMPARE(tabs.addTab(), 1);
    QCOMPARE(tabs.count(), 2);
    QCOMPARE(tabs.currentIndex(), 1);
    QVERIFY(tabs.current() == tabs.sessionAt(1));
    // Заголовок без OSC-титула — имя оболочки с номером вкладки.
    QCOMPARE(tabs.titles().size(), 2);
    QVERIFY(tabs.titles().at(0) != tabs.titles().at(1));

    tabs.setCurrentIndex(0);
    QCOMPARE(tabs.currentIndex(), 0);
    tabs.setCurrentIndex(99);
    QCOMPARE(tabs.currentIndex(), 1);
}

void TestTerminalTabs::closeKeepsCurrentValid()
{
    TerminalTabs tabs;
    tabs.addTab();
    tabs.addTab();
    tabs.addTab();
    tabs.setCurrentIndex(1);
    tabs.closeTab(1);
    QCOMPARE(tabs.count(), 2);
    // Текущей стала вкладка, вставшая на место закрытой.
    QCOMPARE(tabs.currentIndex(), 1);
    tabs.closeTab(0);
    QCOMPARE(tabs.count(), 1);
    QCOMPARE(tabs.currentIndex(), 0);
    tabs.closeTab(0);
    QCOMPARE(tabs.count(), 0);
    QCOMPARE(tabs.currentIndex(), -1);
    QVERIFY(tabs.current() == nullptr);
}

void TestTerminalTabs::workingDirectoryReachesNewSessions()
{
    TerminalTabs tabs;
    tabs.setWorkingDirectory(QStringLiteral("/tmp/project"));
    tabs.addTab();
    QCOMPARE(tabs.current()->workingDirectory(), QStringLiteral("/tmp/project"));
    // Уже запущенную сессию каталог не меняем, у незапущенной — меняем.
    tabs.setWorkingDirectory(QStringLiteral("/tmp/other"));
    QCOMPARE(tabs.current()->workingDirectory(), QStringLiteral("/tmp/other"));
    tabs.addTab();
    QCOMPARE(tabs.current()->workingDirectory(), QStringLiteral("/tmp/other"));
}

void TestTerminalTabs::sessionIgnoresFullScreenApps()
{
    // На альтернативном экране (vim, htop, less) клавиши — команды приложения,
    // а не оболочки: в историю они не попадают.
    TerminalSession session;
    session.screen()->feedText(QStringLiteral("\x1b[?1049h"));
    QVERIFY(session.screen()->alternateScreen());
    QSignalSpy spy(&session, &TerminalSession::commandSubmitted);
    session.write(QByteArrayLiteral("ihello\x1b:wq\r"));
    QCOMPARE(spy.count(), 0);

    session.screen()->feedText(QStringLiteral("\x1b[?1049l"));
    QVERIFY(!session.screen()->alternateScreen());
    session.write(QByteArrayLiteral("ls\r"));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("ls"));
}

void TestTerminalTabs::sessionCommandsReachHistory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    qputenv("CHUI_TERMINAL_INI", QFile::encodeName(dir.filePath(QStringLiteral("terminal.ini"))));

    const QString project = dir.filePath(QStringLiteral("project"));
    {
        TerminalTabs tabs;
        tabs.setWorkingDirectory(project);
        tabs.addTab();
        QSignalSpy historySpy(&tabs, &TerminalTabs::historyChanged);
        tabs.current()->write(QByteArrayLiteral("cmake --build build\r"));
        QCOMPARE(historySpy.count(), 1);
        QCOMPARE(tabs.history(), QStringList{QStringLiteral("cmake --build build")});

        // Забыть команду можно из панели — история и файл обновляются.
        tabs.forgetCommand(QStringLiteral("cmake --build build"));
        QVERIFY(tabs.history().isEmpty());
        tabs.current()->write(QByteArrayLiteral("ctest\r"));
    }

    // История пережила закрытие панели: следующий TerminalTabs читает файл.
    TerminalTabs reopened;
    reopened.setWorkingDirectory(project);
    QCOMPARE(reopened.history(), QStringList{QStringLiteral("ctest")});

    qunsetenv("CHUI_TERMINAL_INI");
}

void TestTerminalTabs::inputReturnsToLiveBottom()
{
    TerminalSession session;
    VtScreen *screen = session.screen();
    // Экран в две строки, а вывод — в четыре: лишнее уходит в историю.
    screen->resize(10, 2);
    screen->feedText(QStringLiteral("one\r\ntwo\r\nthree\r\nfour\r\n"));
    screen->scrollBy(5);
    QVERIFY(screen->scrollOffset() > 0);

    // Ввод с клавиатуры возвращает экран к живому низу: без этого набранное
    // уходит оболочке, а видно по-прежнему прошлое.
    session.write(QByteArrayLiteral("a"));
    QCOMPARE(screen->scrollOffset(), 0);

    // Само колесо экран назад не возвращает: читать историю можно, пока
    // не начал печатать.
    screen->scrollBy(5);
    QVERIFY(screen->scrollOffset() > 0);
}

// Поиск по экрану и истории терминала: чистые функции над VtScreen, без PTY.
// Проверяется то, что иначе видно только глазами: попадания в истории, а не
// только на экране, длина в ячейках и широкий символ.
class TestTerminalSearch : public QObject
{
    Q_OBJECT

private slots:
    void findsInHistoryAndScreen();
    void countsWideCells();
    void emptyNeedleFindsNothing();
};

void TestTerminalSearch::findsInHistoryAndScreen()
{
    // Экран в четыре строки, а выведено пять: первая строка уже история.
    VtScreen screen(20, 4);
    screen.feedText(QStringLiteral("alpha\r\nbeta alpha\r\ngamma\r\ndelta\r\nepsilon alpha"));
    QCOMPARE(screen.scrollbackCount(), 1);
    QCOMPARE(TerminalSearch::rowText(screen, -1), QStringLiteral("alpha"));
    QCOMPARE(TerminalSearch::rowText(screen, 0), QStringLiteral("beta alpha"));
    // Хвост из пробелов не входит: в сетке он есть, а в строке его нет.
    QCOMPARE(TerminalSearch::rowText(screen, 1), QStringLiteral("gamma"));

    const QVector<TerminalSearch::Hit> hits = TerminalSearch::findAll(screen, "alpha");
    QCOMPARE(hits.size(), 3);
    // Сверху вниз: сначала история (-1), потом экран.
    QCOMPARE(hits.at(0).row, -1);
    QCOMPARE(hits.at(0).column, 0);
    QCOMPARE(hits.at(0).length, 5);
    QCOMPARE(hits.at(1).row, 0);
    QCOMPARE(hits.at(1).column, 5);
    QCOMPARE(hits.at(2).row, 3);
    QCOMPARE(hits.at(2).column, 8);

    // Регистр: по умолчанию не важен, с true — только точное совпадение.
    QCOMPARE(TerminalSearch::findAll(screen, QStringLiteral("ALPHA")).size(), 3);
    QCOMPARE(TerminalSearch::findAll(screen, QStringLiteral("ALPHA"), true).size(), 0);

    // Перекрывающиеся вхождения не считаются дважды («aa» в «aaaa» — два):
    // так же считает поиск в редакторе, и подсветка не наезжает сама на себя.
    VtScreen overlapping(10, 2);
    overlapping.feedText(QStringLiteral("aaaa"));
    QCOMPARE(TerminalSearch::findAll(overlapping, QStringLiteral("aa")).size(), 2);
}

void TestTerminalSearch::countsWideCells()
{
    // Широкий символ занимает две ячейки сетки: колонка и длина — в ячейках,
    // иначе подсветка уезжала бы влево на каждом таком символе.
    VtScreen screen(10, 2);
    screen.feedText(QString::fromUtf8("\xe4\xb8\xadx\xe4\xb8\xad"));
    QCOMPARE(TerminalSearch::rowText(screen, 0), QString::fromUtf8("\xe4\xb8\xadx\xe4\xb8\xad"));

    const QVector<TerminalSearch::Hit> x = TerminalSearch::findAll(screen, QStringLiteral("x"));
    QCOMPARE(x.size(), 1);
    QCOMPARE(x.at(0).column, 2);
    QCOMPARE(x.at(0).length, 1);

    const QVector<TerminalSearch::Hit> wide =
        TerminalSearch::findAll(screen, QString::fromUtf8("\xe4\xb8\xad"));
    QCOMPARE(wide.size(), 2);
    QCOMPARE(wide.at(0).column, 0);
    QCOMPARE(wide.at(0).length, 2);
    QCOMPARE(wide.at(1).column, 3);
    QCOMPARE(wide.at(1).length, 2);
}

void TestTerminalSearch::emptyNeedleFindsNothing()
{
    // Пустая игла — не «всё»: иначе панель подсветила бы всю сетку.
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("text\r\nmore"));
    QVERIFY(TerminalSearch::findAll(screen, QString()).isEmpty());
}

#if defined(Q_OS_UNIX)

// ---------------------------------------------------------------------------
// Псевдотерминал: проверка, что оболочка заводится в PTY и отдаёт вывод
// ---------------------------------------------------------------------------

class TestTerminalPty : public QObject
{
    Q_OBJECT

private slots:
    void processStreamsOutput();
    void sessionEchoesTypedCommand();
    void sessionReportsTypedCommand();
};

void TestTerminalPty::processStreamsOutput()
{
    QVERIFY(TerminalProcess::supported());

    TerminalProcess process;
    QSignalSpy output(&process, &TerminalProcess::output);
    QSignalSpy finished(&process, &TerminalProcess::finished);

    QString error;
    QVERIFY2(process.start(QStringLiteral("/bin/sh"),
                           {QStringLiteral("-c"), QStringLiteral("printf chui-pty")},
                           QDir::tempPath(), QProcessEnvironment::systemEnvironment(), 80, 24,
                           &error),
             qPrintable(error));
    QVERIFY(process.isRunning());

    QTRY_VERIFY_WITH_TIMEOUT(finished.count() > 0, 10000);
    QByteArray collected;
    for (const QList<QVariant> &args : output)
        collected += args.at(0).toByteArray();
    QVERIFY2(collected.contains("chui-pty"), collected.constData());
    QCOMPARE(finished.at(0).at(0).toInt(), 0);
}

// Живая сессия: печатаем команду и ждём её эха и результата на экране.
void TestTerminalPty::sessionEchoesTypedCommand()
{
    TerminalSession session;
    session.setShell(QStringLiteral("/bin/sh"));
    session.setWorkingDirectory(QDir::tempPath());
    session.start();
    QVERIFY2(session.running(), qPrintable(session.statusText()));

    session.sendText(QStringLiteral("printf chui-echo\\n\n"));
    QTRY_VERIFY_WITH_TIMEOUT(screenContains(*session.screen(), QStringLiteral("chui-echo")), 10000);

    session.sendText(QStringLiteral("exit\n"));
    QTRY_VERIFY_WITH_TIMEOUT(!session.running(), 10000);
    QCOMPARE(session.exitCode(), 0);
}

// Та же живая сессия, но проверяется накопитель: строка, ушедшая в PTY,
// возвращается командой для истории панели.
void TestTerminalPty::sessionReportsTypedCommand()
{
    TerminalSession session;
    session.setShell(QStringLiteral("/bin/sh"));
    session.setWorkingDirectory(QDir::tempPath());
    QSignalSpy spy(&session, &TerminalSession::commandSubmitted);
    session.start();
    QVERIFY2(session.running(), qPrintable(session.statusText()));

    session.sendText(QStringLiteral("printf chui-hist\\n\n"));
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() > 0, 10000);
    QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("printf chui-hist\\n"));

    session.sendText(QStringLiteral("exit\n"));
    QTRY_VERIFY_WITH_TIMEOUT(!session.running(), 10000);
}

#endif // Q_OS_UNIX

// Панель поиска по проекту: модель — тонкая обёртка над ProjectIndex, поэтому
// проверяется то, чего у индекса нет: роли строк и абсолютный путь для перехода
// к совпадению, победа последнего запроса и сброс строк.
class TestProjectSearchModel : public QObject
{
    Q_OBJECT

private slots:
    void reportsRolesAndAbsolutePath();
    void latestQueryWins();
    void clearDropsRowsAndInFlight();
};

void TestProjectSearchModel::reportsRolesAndAbsolutePath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("sub")));
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int alpha;\nint beta;\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("sub/b.cpp"), QByteArrayLiteral("// alpha here\n"))
                 .isEmpty());

    ProjectIndex::invalidate();
    ProjectSearchModel model;
    model.setRootPath(dir.path());
    model.setQuery(QStringLiteral("alpha"));
    model.search();
    QTRY_VERIFY_WITH_TIMEOUT(!model.searching(), 10000);
    QCOMPARE(model.count(), 2);

    // Порядок — как список путей индекса: сначала файл в корне, потом подкаталог.
    const QModelIndex first = model.index(0, 0);
    QCOMPARE(model.data(first, ProjectSearchModel::FileRole).toString(), QStringLiteral("a.cpp"));
    QCOMPARE(model.data(first, ProjectSearchModel::LineRole).toInt(), 1);
    QCOMPARE(model.data(first, ProjectSearchModel::TextRole).toString(),
             QStringLiteral("int alpha;"));
    // Переход к строке идёт от абсолютного пути: относительный openPath() не
    // поймёт — он считает его от рабочего каталога процесса.
    QCOMPARE(model.data(first, ProjectSearchModel::PathRole).toString(),
             QFileInfo(dir.filePath(QStringLiteral("a.cpp"))).absoluteFilePath());

    // rowInfo — та же строка одним словарём (им пользуются клавиши в панели).
    const QVariantMap info = model.rowInfo(1);
    QCOMPARE(info.value(QStringLiteral("file")).toString(), QStringLiteral("sub/b.cpp"));
    QCOMPARE(info.value(QStringLiteral("line")).toInt(), 1);
    QCOMPARE(info.value(QStringLiteral("path")).toString(),
             QFileInfo(dir.filePath(QStringLiteral("sub/b.cpp"))).absoluteFilePath());
    QVERIFY(info.value(QStringLiteral("text")).toString().contains(QStringLiteral("alpha")));

    // Индекс у строки вне диапазона — пусто, а не падение: QML может спросить
    // строку, которую только что срезал лимит.
    QVERIFY(model.rowInfo(99).isEmpty());
    ProjectIndex::invalidate();
}

// Запрос, набранный поверх идущего поиска, должен победить: старый ответ
// приходит с другим поколением и в модель не попадает.
void TestProjectSearchModel::latestQueryWins()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int alpha;\nint beta;\n"))
                 .isEmpty());

    ProjectIndex::invalidate();
    ProjectSearchModel model;
    model.setRootPath(dir.path());
    model.setQuery(QStringLiteral("alpha"));
    model.search();
    model.setQuery(QStringLiteral("beta"));
    model.search();

    QTRY_COMPARE_WITH_TIMEOUT(model.count(), 1, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!model.searching(), 10000);
    QCOMPARE(model.data(model.index(0, 0), ProjectSearchModel::TextRole).toString(),
             QStringLiteral("int beta;"));
    ProjectIndex::invalidate();
}

void TestProjectSearchModel::clearDropsRowsAndInFlight()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int alpha;\n")).isEmpty());

    ProjectIndex::invalidate();
    ProjectSearchModel model;
    model.setRootPath(dir.path());
    model.setQuery(QStringLiteral("alpha"));
    model.search();
    // Сброс до ответа: строки не должны вернуться вместе с ответом.
    model.clear();
    QCOMPARE(model.count(), 0);
    QTRY_VERIFY_WITH_TIMEOUT(!model.searching(), 10000);
    QCOMPARE(model.count(), 0);
    QVERIFY(!model.more());
    QVERIFY(!model.listTruncated());

    // Смена корня — тоже сброс: результаты принадлежат прежнему проекту.
    model.setQuery(QStringLiteral("alpha"));
    model.search();
    QTRY_COMPARE_WITH_TIMEOUT(model.count(), 1, 10000);
    model.setRootPath(QString());
    QCOMPARE(model.count(), 0);
    ProjectIndex::invalidate();
}

namespace {

// Заглушка языкового сервера. Тест перезапускает сам себя с CHUI_LSP_STUB=1, и
// этот процесс говорит с LspClient теми же рамками Content-Length, что и
// clangd/qmlls. Так проверяется протокол без внешнего сервера и без сети.
//
// Поведение намеренно с перчинкой: на didOpen заглушка сначала сама спрашивает
// клиента про workspace/configuration и шлёт диагностику только после ответа —
// так видно, что клиент отвечает на запросы сервера (иначе тот ждёт и молчит).
int runStubLspServer()
{
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
        return 1;
    QFile output;
    if (!output.open(stdout, QIODevice::WriteOnly))
        return 1;

    // Режим «битая рамка» — для проверки потолка: Content-Length, который не
    // влезает ни в какой буфер и переполняет int при сложении с длиной
    // заголовка. Никакого тела за ним не будет: клиент обязан отказаться
    // сразу, а не крутиться в вечном цикле и не копить байты.
    if (qEnvironmentVariable("CHUI_LSP_STUB") == QLatin1String("huge")) {
        output.write("Content-Length: 2147483647\r\n\r\n");
        output.flush();
        // Дальше только читаем: после отказа клиент всё равно прощается по
        // протоколу (shutdown/exit). На exit заглушка выходит сама — иначе
        // QProcess пришлось бы убивать, а он пишет об этом в лог.
        while (true) {
            QByteArray header;
            while (!header.endsWith("\r\n\r\n")) {
                const QByteArray line = input.readLine();
                if (line.isEmpty())
                    return 0;
                header += line;
            }
            const int marker = header.toLower().indexOf("content-length:");
            if (marker < 0)
                return 0;
            const int length = header.mid(marker + 15).trimmed().split('\r').first().toInt();
            if (length <= 0)
                return 0;
            if (input.read(length).contains("\"exit\""))
                return 0;
        }
    }

    auto send = [&output](const QJsonObject &message) {
        const QByteArray body = QJsonDocument(message).toJson(QJsonDocument::Compact);
        output.write("Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n");
        output.write(body);
        output.flush();
    };

    // Диагностика с произвольным текстом: тесты по ней видят, что долетело до
    // сервера (эхо didChange), не залезая внутрь клиента.
    auto publish = [&send](const QString &uri, const QString &text) {
        QJsonObject start;
        start.insert(QStringLiteral("line"), 0);
        start.insert(QStringLiteral("character"), 0);
        QJsonObject end;
        end.insert(QStringLiteral("line"), 0);
        end.insert(QStringLiteral("character"), 3);
        QJsonObject range;
        range.insert(QStringLiteral("start"), start);
        range.insert(QStringLiteral("end"), end);
        QJsonObject diagnostic;
        diagnostic.insert(QStringLiteral("range"), range);
        diagnostic.insert(QStringLiteral("severity"), 1);
        diagnostic.insert(QStringLiteral("message"), text);
        diagnostic.insert(QStringLiteral("source"), QStringLiteral("stub"));
        QJsonObject params;
        params.insert(QStringLiteral("uri"), uri);
        params.insert(QStringLiteral("diagnostics"), QJsonArray{diagnostic});
        QJsonObject notification;
        notification.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
        notification.insert(QStringLiteral("method"),
                            QStringLiteral("textDocument/publishDiagnostics"));
        notification.insert(QStringLiteral("params"), params);
        send(notification);
    };

    // Диагностика по запросу: клиент спрашивает её сам после didOpen/didChange,
    // и полный отчёт перебил бы push-эхо, которое проверяют тесты правок.
    // Поэтому без CHUI_LSP_PULL заглушка честно отвечает «unchanged».
    const bool pullEnabled = qEnvironmentVariableIsSet("CHUI_LSP_PULL");
    int pullCount = 0;

    QString pendingUri;
    while (true) {
        QByteArray header;
        while (!header.endsWith("\r\n\r\n")) {
            const QByteArray line = input.readLine();
            if (line.isEmpty())
                return 0;
            header += line;
        }
        const int marker = header.toLower().indexOf("content-length:");
        if (marker < 0)
            return 1;
        const int length = header.mid(marker + 15).trimmed().split('\r').first().toInt();
        QByteArray body;
        while (body.size() < length) {
            const QByteArray chunk = input.read(length - body.size());
            if (chunk.isEmpty())
                return 0;
            body += chunk;
        }

        const QJsonObject message = QJsonDocument::fromJson(body).object();
        const QString method = message.value(QStringLiteral("method")).toString();
        const QJsonValue id = message.value(QStringLiteral("id"));

        if (method == QLatin1String("initialize")) {
            QJsonObject legend;
            legend.insert(QStringLiteral("tokenTypes"),
                          QJsonArray{QStringLiteral("keyword"), QStringLiteral("variable")});
            legend.insert(QStringLiteral("tokenModifiers"), QJsonArray{});
            QJsonObject full;
            full.insert(QStringLiteral("delta"), true);
            QJsonObject semantic;
            semantic.insert(QStringLiteral("legend"), legend);
            semantic.insert(QStringLiteral("full"), full);
            QJsonObject capabilities;
            // Инкрементальная синхронизация и delta-токены: заглушка ведёт себя
            // как сервер, который всё это умеет.
            capabilities.insert(
                QStringLiteral("textDocumentSync"),
                QJsonObject{{QStringLiteral("openClose"), true}, {QStringLiteral("change"), 2}});
            capabilities.insert(QStringLiteral("semanticTokensProvider"), semantic);
            capabilities.insert(QStringLiteral("positionEncoding"), QStringLiteral("utf-16"));
            // Возможности, на которые агент опирается при выборе инструмента:
            // часть объявлена bool, часть — объектом с опциями, как у настоящих
            // серверов (clangd, pylsp); для клиента обе формы — «умеет».
            capabilities.insert(QStringLiteral("referencesProvider"), true);
            // Поиск по имени: отдельно от references — ни позиции, ни открытого
            // документа не нужно, только имя запроса.
            capabilities.insert(QStringLiteral("workspaceSymbolProvider"), true);
            // Карта файла: объявлена объектом, как у части серверов; клиенту
            // довольно самого признака. CHUI_LSP_STUB_NO_DOCSYMBOL — сервер, который
            // карту не умеет: тогда file_skeleton берёт свою (Skeleton).
            capabilities.insert(QStringLiteral("documentSymbolProvider"),
                                QJsonObject{{QStringLiteral("label"), QStringLiteral("chui")}});
            capabilities.insert(QStringLiteral("diagnosticProvider"),
                                QJsonObject{{QStringLiteral("interFileDependencies"), true},
                                            {QStringLiteral("workspaceDiagnostics"), false}});
            capabilities.insert(
                QStringLiteral("signatureHelpProvider"),
                QJsonObject{{QStringLiteral("triggerCharacters"),
                             QJsonArray{QStringLiteral("("), QStringLiteral(",")}}});
            capabilities.insert(QStringLiteral("inlayHintProvider"), true);
            capabilities.insert(QStringLiteral("renameProvider"),
                                QJsonObject{{QStringLiteral("prepareProvider"), true}});
            capabilities.insert(QStringLiteral("documentRangeFormattingProvider"), true);
            // Форматирование всего файла — отдельный признак от диапазонного:
            // клиент обязан читать их по отдельности.
            capabilities.insert(QStringLiteral("documentFormattingProvider"), true);
            // Без codeActionProvider агент даже не спросил бы быстрых правок.
            capabilities.insert(QStringLiteral("codeActionProvider"), true);
            // Иерархия вызовов — объектом, как у clangd: клиент обязан понять
            // и такую форму, а без incomingCalls/outgoingCalls направление не
            // спросит. CHUI_LSP_STUB_NO_OUT — сервер, который умеет только «кто
            // зовёт»: на этом проверяется честный отказ второго направления.
            const bool noOutgoing = qEnvironmentVariableIsSet("CHUI_LSP_STUB_NO_OUT");
            capabilities.insert(QStringLiteral("callHierarchyProvider"),
                                QJsonObject{{QStringLiteral("incomingCalls"), true},
                                            {QStringLiteral("outgoingCalls"), !noOutgoing}});
            QJsonObject result;
            result.insert(QStringLiteral("capabilities"), capabilities);
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("textDocument/didOpen")) {
            pendingUri = message.value(QStringLiteral("params"))
                             .toObject()
                             .value(QStringLiteral("textDocument"))
                             .toObject()
                             .value(QStringLiteral("uri"))
                             .toString();
            QJsonObject item;
            item.insert(QStringLiteral("section"), QStringLiteral("chui"));
            QJsonObject params;
            params.insert(QStringLiteral("items"), QJsonArray{item});
            QJsonObject request;
            request.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            request.insert(QStringLiteral("id"), 900);
            request.insert(QStringLiteral("method"), QStringLiteral("workspace/configuration"));
            request.insert(QStringLiteral("params"), params);
            send(request);
        } else if (method == QLatin1String("textDocument/didChange")) {
            // Эхо правок: диапазоны (range:...) или полный текст (full).
            const QJsonArray changes = message.value(QStringLiteral("params"))
                                           .toObject()
                                           .value(QStringLiteral("contentChanges"))
                                           .toArray();
            QStringList parts;
            for (const QJsonValue &value : changes) {
                const QJsonObject change = value.toObject();
                const QJsonObject range = change.value(QStringLiteral("range")).toObject();
                if (range.isEmpty()) {
                    parts.append(QStringLiteral("full"));
                    continue;
                }
                const QJsonObject start = range.value(QStringLiteral("start")).toObject();
                const QJsonObject end = range.value(QStringLiteral("end")).toObject();
                parts.append(QStringLiteral("range:%1:%2-%3:%4=%5")
                                 .arg(start.value(QStringLiteral("line")).toInt())
                                 .arg(start.value(QStringLiteral("character")).toInt())
                                 .arg(end.value(QStringLiteral("line")).toInt())
                                 .arg(end.value(QStringLiteral("character")).toInt())
                                 .arg(change.value(QStringLiteral("text")).toString()));
            }
            publish(pendingUri, parts.join(QLatin1Char('|')));
        } else if (method == QLatin1String("workspace/didChangeWatchedFiles")) {
            // Эхо событий файловой системы: тест видит по диагностике и то, что
            // уведомление дошло, и с каким типом. Отвечаем на URI первого
            // изменения — как сервер, который перечитал этот файл.
            const QJsonArray changes = message.value(QStringLiteral("params"))
                                           .toObject()
                                           .value(QStringLiteral("changes"))
                                           .toArray();
            if (!changes.isEmpty()) {
                const QJsonObject first = changes.at(0).toObject();
                QStringList parts;
                for (const QJsonValue &value : changes) {
                    const QJsonObject change = value.toObject();
                    const QString name =
                        QFileInfo(
                            QUrl(change.value(QStringLiteral("uri")).toString()).toLocalFile())
                            .fileName();
                    parts.append(QStringLiteral("%1=%2").arg(name).arg(
                        change.value(QStringLiteral("type")).toInt()));
                }
                publish(first.value(QStringLiteral("uri")).toString(),
                        QStringLiteral("watched %1").arg(parts.join(QLatin1Char(','))));
            }
        } else if (method == QLatin1String("textDocument/semanticTokens/full")) {
            // Один токен: строка 0, колонка 0, длина 3, тип 0 (keyword).
            QJsonObject result;
            result.insert(QStringLiteral("data"), QJsonArray{0, 0, 3, 0, 0});
            result.insert(QStringLiteral("resultId"), QStringLiteral("v1"));
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("textDocument/semanticTokens/full/delta")) {
            // Дельта к прошлому набору: в data добавляется второй токен
            // (строка 1, колонка 0, длина 4, тип 1 — variable).
            QJsonObject edit;
            edit.insert(QStringLiteral("start"), 5);
            edit.insert(QStringLiteral("deleteCount"), 0);
            edit.insert(QStringLiteral("data"), QJsonArray{1, 0, 4, 1, 0});
            QJsonObject result;
            result.insert(QStringLiteral("resultId"), QStringLiteral("v2"));
            result.insert(QStringLiteral("edits"), QJsonArray{edit});
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("textDocument/hover")) {
            // MarkedString-массив: клиент должен склеить value в обычный текст.
            QJsonObject contents;
            contents.insert(QStringLiteral("language"), QStringLiteral("cpp"));
            contents.insert(QStringLiteral("value"), QStringLiteral("int foo()"));
            QJsonObject result;
            result.insert(QStringLiteral("contents"), QJsonArray{contents});
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("textDocument/definition")) {
            // Массив Location: путь тот же, что у открытого документа.
            QJsonObject start;
            start.insert(QStringLiteral("line"), 2);
            start.insert(QStringLiteral("character"), 4);
            QJsonObject end;
            end.insert(QStringLiteral("line"), 2);
            end.insert(QStringLiteral("character"), 7);
            QJsonObject range;
            range.insert(QStringLiteral("start"), start);
            range.insert(QStringLiteral("end"), end);
            QJsonObject location;
            location.insert(QStringLiteral("uri"), pendingUri);
            location.insert(QStringLiteral("range"), range);
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{location});
            send(response);
        } else if (method == QLatin1String("textDocument/completion")) {
            // CompletionList из трёх вариантов: сниппет с textEdit (клиент должен
            // взять текст из textEdit и снять метки), обычный insertText и
            // вариант с дополнительной правкой. sortText задан нарочно не по
            // алфавиту — проверяем, что порядок держится по нему.
            QJsonObject start;
            start.insert(QStringLiteral("line"), 0);
            start.insert(QStringLiteral("character"), 0);
            QJsonObject end;
            end.insert(QStringLiteral("line"), 0);
            end.insert(QStringLiteral("character"), 2);
            QJsonObject range;
            range.insert(QStringLiteral("start"), start);
            range.insert(QStringLiteral("end"), end);

            QJsonObject barEdit;
            barEdit.insert(QStringLiteral("range"), range);
            barEdit.insert(QStringLiteral("newText"), QStringLiteral("bar(${1:value})"));
            QJsonObject bar;
            bar.insert(QStringLiteral("label"), QStringLiteral("bar"));
            bar.insert(QStringLiteral("kind"), 3);
            bar.insert(QStringLiteral("detail"), QStringLiteral("int bar(int)"));
            bar.insert(QStringLiteral("sortText"), QStringLiteral("1"));
            bar.insert(QStringLiteral("insertTextFormat"), 2);
            bar.insert(QStringLiteral("insertText"), QStringLiteral("bar(${1:value})"));
            bar.insert(QStringLiteral("textEdit"), barEdit);

            QJsonObject foo;
            foo.insert(QStringLiteral("label"), QStringLiteral("foo"));
            foo.insert(QStringLiteral("kind"), 6);
            foo.insert(QStringLiteral("sortText"), QStringLiteral("0"));
            foo.insert(QStringLiteral("insertText"), QStringLiteral("foo"));

            QJsonObject includeRange;
            includeRange.insert(QStringLiteral("start"), start);
            includeRange.insert(QStringLiteral("end"), start);
            QJsonObject includeEdit;
            includeEdit.insert(QStringLiteral("range"), includeRange);
            includeEdit.insert(QStringLiteral("newText"), QStringLiteral("#include <cstdio>\n"));
            QJsonObject printfItem;
            printfItem.insert(QStringLiteral("label"), QStringLiteral("printf"));
            printfItem.insert(QStringLiteral("kind"), 3);
            printfItem.insert(QStringLiteral("additionalTextEdits"), QJsonArray{includeEdit});

            QJsonObject list;
            list.insert(QStringLiteral("isIncomplete"), false);
            list.insert(QStringLiteral("items"), QJsonArray{bar, foo, printfItem});
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), list);
            send(response);
        } else if (method == QLatin1String("textDocument/references")) {
            // Два места в двух файлах: второе — файл, которого сервер не
            // открывал (агент обязан показать путь из ответа, а не только
            // открытый документ). includeDeclaration в params проверяется тут
            // же: без него сервер не считается спрошенным правильно.
            const QJsonObject params = message.value(QStringLiteral("params")).toObject();
            const bool includeDeclaration = params.value(QStringLiteral("context"))
                                                .toObject()
                                                .value(QStringLiteral("includeDeclaration"))
                                                .toBool();
            auto location = [](const QString &target, int line, int character) {
                QJsonObject start;
                start.insert(QStringLiteral("line"), line);
                start.insert(QStringLiteral("character"), character);
                QJsonObject end;
                end.insert(QStringLiteral("line"), line);
                end.insert(QStringLiteral("character"), character + 3);
                QJsonObject range;
                range.insert(QStringLiteral("start"), start);
                range.insert(QStringLiteral("end"), end);
                QJsonObject value;
                value.insert(QStringLiteral("uri"), target);
                value.insert(QStringLiteral("range"), range);
                return value;
            };
            const QString other = QUrl::fromLocalFile(QFileInfo(QUrl(pendingUri).toLocalFile())
                                                          .dir()
                                                          .filePath(QStringLiteral("other.qml")))
                                      .toString();
            // Место в открытом файле — та самая позиция, о которой спросили:
            // так отвечает и настоящий сервер, если в позиции стоит использование.
            const QJsonObject position = params.value(QStringLiteral("position")).toObject();
            QJsonArray locations{location(pendingUri,
                                          position.value(QStringLiteral("line")).toInt(),
                                          position.value(QStringLiteral("character")).toInt())};
            if (includeDeclaration)
                locations.append(location(other, 0, 1));
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), locations);
            send(response);
        } else if (method == QLatin1String("workspace/symbol")) {
            // Два объявления на одно имя: с диапазоном и контейнером (как у
            // clangd для method) и без диапазона вообще (так приходит macro и
            // namespace). Второе должно остаться с одним путём, а не пропасть.
            const QString query = message.value(QStringLiteral("params"))
                                      .toObject()
                                      .value(QStringLiteral("query"))
                                      .toString();
            QJsonObject range;
            range.insert(QStringLiteral("start"), QJsonObject{{QStringLiteral("line"), 2},
                                                              {QStringLiteral("character"), 4}});
            range.insert(QStringLiteral("end"),
                         QJsonObject{{QStringLiteral("line"), 2},
                                     {QStringLiteral("character"), 4 + query.size()}});
            QJsonObject withRange;
            withRange.insert(QStringLiteral("name"), query);
            withRange.insert(QStringLiteral("kind"), 6);
            withRange.insert(QStringLiteral("containerName"), QStringLiteral("Chat"));
            withRange.insert(
                QStringLiteral("location"),
                QJsonObject{{QStringLiteral("uri"), pendingUri}, {QStringLiteral("range"), range}});
            QJsonObject uriOnly;
            uriOnly.insert(QStringLiteral("name"), query + QStringLiteral("Impl"));
            uriOnly.insert(QStringLiteral("kind"), 12);
            uriOnly.insert(QStringLiteral("location"),
                           QJsonObject{{QStringLiteral("uri"), pendingUri}});
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{withRange, uriOnly});
            send(response);
        } else if (method == QLatin1String("textDocument/documentSymbol")) {
            // Дерево, как у настоящего сервера: класс с методами и свойством,
            // у методов — detail. Плоское объявление (SymbolInformation)
            // проверяется в том же ответе: оно должно попасть в карту.
            QJsonObject document;
            document.insert(QStringLiteral("uri"), pendingUri);
            const QJsonObject noParams = message.value(QStringLiteral("params")).toObject();
            const QJsonObject docs = noParams.value(QStringLiteral("textDocument")).toObject();
            // Запрос без textDocument бессмыслен — отвечаем пустой картой,
            // чтобы тест заметил ошибку вызывающего.
            if (docs.value(QStringLiteral("uri")).toString().isEmpty()) {
                QJsonObject empty;
                empty.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
                empty.insert(QStringLiteral("id"), id);
                empty.insert(QStringLiteral("result"), QJsonArray{});
                send(empty);
                continue;
            }
            auto rangeOf = [](int line, int character, int endCharacter) {
                QJsonObject range;
                range.insert(QStringLiteral("start"),
                             QJsonObject{{QStringLiteral("line"), line},
                                         {QStringLiteral("character"), character}});
                range.insert(QStringLiteral("end"),
                             QJsonObject{{QStringLiteral("line"), line},
                                         {QStringLiteral("character"), endCharacter}});
                return range;
            };
            QJsonObject sendSymbol;
            sendSymbol.insert(QStringLiteral("name"), QStringLiteral("send"));
            sendSymbol.insert(QStringLiteral("kind"), 6);
            sendSymbol.insert(QStringLiteral("detail"),
                              QStringLiteral("void send(const QString &)"));
            sendSymbol.insert(QStringLiteral("range"), rangeOf(1, 0, 20));
            sendSymbol.insert(QStringLiteral("selectionRange"), rangeOf(1, 4, 8));

            QJsonObject countSymbol;
            countSymbol.insert(QStringLiteral("name"), QStringLiteral("count"));
            countSymbol.insert(QStringLiteral("kind"), 7);
            countSymbol.insert(QStringLiteral("detail"), QStringLiteral("int"));
            countSymbol.insert(QStringLiteral("range"), rangeOf(3, 0, 10));
            countSymbol.insert(QStringLiteral("selectionRange"), rangeOf(3, 4, 9));

            QJsonObject chatSymbol;
            chatSymbol.insert(QStringLiteral("name"), QStringLiteral("Chat"));
            chatSymbol.insert(QStringLiteral("kind"), 5);
            chatSymbol.insert(QStringLiteral("range"), rangeOf(0, 0, 40));
            chatSymbol.insert(QStringLiteral("selectionRange"), rangeOf(0, 6, 10));
            chatSymbol.insert(QStringLiteral("children"), QJsonArray{sendSymbol, countSymbol});

            QJsonObject flat;
            flat.insert(QStringLiteral("name"), QStringLiteral("kLimit"));
            flat.insert(QStringLiteral("kind"), 14);
            flat.insert(QStringLiteral("containerName"), QStringLiteral("Chat"));
            flat.insert(QStringLiteral("location"),
                        QJsonObject{{QStringLiteral("uri"), pendingUri},
                                    {QStringLiteral("range"), rangeOf(8, 0, 20)}});

            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{chatSymbol, flat});
            send(response);
        } else if (method == QLatin1String("textDocument/signatureHelp")) {
            // Две перегрузки: активная — первая, активный параметр — второй,
            // причём его label приходит офсетами в label подписи (так шлёт
            // clangd). Клиент обязан превратить их в текст.
            QJsonObject firstParameter;
            firstParameter.insert(QStringLiteral("label"), QJsonArray{8, 13});
            firstParameter.insert(QStringLiteral("documentation"), QStringLiteral("первый"));
            QJsonObject secondParameter;
            secondParameter.insert(QStringLiteral("label"), QStringLiteral("const char *b"));
            QJsonObject first;
            first.insert(QStringLiteral("label"), QStringLiteral("int foo(int a, const char *b)"));
            first.insert(QStringLiteral("documentation"), QStringLiteral("делает foo"));
            first.insert(QStringLiteral("parameters"), QJsonArray{firstParameter, secondParameter});
            QJsonObject second;
            second.insert(QStringLiteral("label"), QStringLiteral("int foo(double a)"));
            QJsonObject result;
            result.insert(QStringLiteral("signatures"), QJsonArray{first, second});
            result.insert(QStringLiteral("activeSignature"), 0);
            result.insert(QStringLiteral("activeParameter"), 1);
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("textDocument/inlayHint")) {
            // Две подсказки: тип строкой и параметр из частей label. range в
            // params проверяется тут же — запрос без диапазона бессмыслен.
            const QJsonObject params = message.value(QStringLiteral("params")).toObject();
            const QJsonObject range = params.value(QStringLiteral("range")).toObject();
            if (range.isEmpty()) {
                QJsonObject response;
                response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
                response.insert(QStringLiteral("id"), id);
                response.insert(QStringLiteral("result"), QJsonArray{});
                send(response);
                continue;
            }
            QJsonObject typePosition;
            typePosition.insert(QStringLiteral("line"), 1);
            typePosition.insert(QStringLiteral("character"), 4);
            QJsonObject typeHint;
            typeHint.insert(QStringLiteral("position"), typePosition);
            typeHint.insert(QStringLiteral("label"), QStringLiteral(": int"));
            typeHint.insert(QStringLiteral("kind"), 1);
            typeHint.insert(QStringLiteral("paddingRight"), true);

            QJsonObject parameterPosition;
            parameterPosition.insert(QStringLiteral("line"), 2);
            parameterPosition.insert(QStringLiteral("character"), 2);
            QJsonObject parameterPart;
            parameterPart.insert(QStringLiteral("value"), QStringLiteral("a: "));
            QJsonObject parameterHint;
            parameterHint.insert(QStringLiteral("position"), parameterPosition);
            parameterHint.insert(QStringLiteral("label"), QJsonArray{parameterPart});
            parameterHint.insert(QStringLiteral("kind"), 2);

            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{typeHint, parameterHint});
            send(response);
        } else if (method == QLatin1String("textDocument/prepareCallHierarchy")) {
            // Символ в позиции — функция foo. range и selectionRange разные, как
            // у настоящих серверов: агент должен взять позицию ИМЕНИ.
            auto rangeAt = [](int line, int from, int to) {
                QJsonObject start;
                start.insert(QStringLiteral("line"), line);
                start.insert(QStringLiteral("character"), from);
                QJsonObject end;
                end.insert(QStringLiteral("line"), line);
                end.insert(QStringLiteral("character"), to);
                QJsonObject range;
                range.insert(QStringLiteral("start"), start);
                range.insert(QStringLiteral("end"), end);
                return range;
            };
            const QJsonObject position = message.value(QStringLiteral("params"))
                                             .toObject()
                                             .value(QStringLiteral("position"))
                                             .toObject();
            QJsonObject item;
            item.insert(QStringLiteral("name"), QStringLiteral("foo"));
            item.insert(QStringLiteral("kind"), 12); // function
            item.insert(QStringLiteral("uri"), pendingUri);
            item.insert(QStringLiteral("range"), rangeAt(0, 0, 40));
            item.insert(QStringLiteral("selectionRange"),
                        rangeAt(position.value(QStringLiteral("line")).toInt(),
                                position.value(QStringLiteral("character")).toInt(),
                                position.value(QStringLiteral("character")).toInt() + 3));
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{item});
            send(response);
        } else if (method == QLatin1String("callHierarchy/outgoingCalls")) {
            // Обратный ход: foo зовёт baz, объявленный на строке 4 (с 1), а
            // места вызова — из fromRanges (строки 7 и 12 — с 1).
            auto rangeAt = [](int line, int from, int to) {
                QJsonObject start;
                start.insert(QStringLiteral("line"), line);
                start.insert(QStringLiteral("character"), from);
                QJsonObject end;
                end.insert(QStringLiteral("line"), line);
                end.insert(QStringLiteral("character"), to);
                QJsonObject range;
                range.insert(QStringLiteral("start"), start);
                range.insert(QStringLiteral("end"), end);
                return range;
            };
            const QJsonObject item = message.value(QStringLiteral("params"))
                                         .toObject()
                                         .value(QStringLiteral("item"))
                                         .toObject();
            QJsonArray calls;
            if (item.value(QStringLiteral("name")).toString() == QLatin1String("foo")) {
                QJsonObject to;
                to.insert(QStringLiteral("name"), QStringLiteral("baz"));
                to.insert(QStringLiteral("kind"), 12);
                to.insert(QStringLiteral("uri"), pendingUri);
                to.insert(QStringLiteral("range"), rangeAt(3, 0, 20));
                to.insert(QStringLiteral("selectionRange"), rangeAt(3, 4, 7));
                QJsonObject call;
                call.insert(QStringLiteral("to"), to);
                call.insert(QStringLiteral("fromRanges"), QJsonArray{rangeAt(6, 2, 5)});
                calls.append(call);
            }
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), calls);
            send(response);
        } else if (method == QLatin1String("callHierarchy/incomingCalls")) {
            // Символ обязан вернуться тем же: иначе сервер его не узнает.
            const QJsonObject item = message.value(QStringLiteral("params"))
                                         .toObject()
                                         .value(QStringLiteral("item"))
                                         .toObject();
            QJsonArray calls;
            if (item.value(QStringLiteral("name")).toString() == QLatin1String("foo")) {
                auto rangeAt = [](int line, int from, int to) {
                    QJsonObject start;
                    start.insert(QStringLiteral("line"), line);
                    start.insert(QStringLiteral("character"), from);
                    QJsonObject end;
                    end.insert(QStringLiteral("line"), line);
                    end.insert(QStringLiteral("character"), to);
                    QJsonObject range;
                    range.insert(QStringLiteral("start"), start);
                    range.insert(QStringLiteral("end"), end);
                    return range;
                };
                // Вызывающий символ объявлен на строке 2, а зовёт foo дважды:
                // строки вызова — из fromRanges, а не из позиции символа.
                QJsonObject from;
                from.insert(QStringLiteral("name"), QStringLiteral("bar"));
                from.insert(QStringLiteral("kind"), 12);
                from.insert(QStringLiteral("uri"), pendingUri);
                from.insert(QStringLiteral("range"), rangeAt(1, 0, 30));
                from.insert(QStringLiteral("selectionRange"), rangeAt(1, 4, 7));
                QJsonObject call;
                call.insert(QStringLiteral("from"), from);
                call.insert(QStringLiteral("fromRanges"),
                            QJsonArray{rangeAt(5, 4, 7), rangeAt(9, 2, 5)});
                calls.append(call);
            }
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), calls);
            send(response);
        } else if (method == QLatin1String("textDocument/prepareRename")) {
            // Колонка 99 — «здесь переименовать нельзя»: ровно так (result:
            // null) отвечает clangd на пробел или литерал.
            const int column = message.value(QStringLiteral("params"))
                                   .toObject()
                                   .value(QStringLiteral("position"))
                                   .toObject()
                                   .value(QStringLiteral("character"))
                                   .toInt();
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            if (column == 99) {
                response.insert(QStringLiteral("result"), QJsonValue::Null);
                send(response);
            } else {
                // Позиция годная: имя — три символа с четвёртой колонки, сервер
                // сам предлагает подсказку placeholder.
                QJsonObject start;
                start.insert(QStringLiteral("line"), 0);
                start.insert(QStringLiteral("character"), 4);
                QJsonObject end;
                end.insert(QStringLiteral("line"), 0);
                end.insert(QStringLiteral("character"), 7);
                QJsonObject range;
                range.insert(QStringLiteral("start"), start);
                range.insert(QStringLiteral("end"), end);
                QJsonObject result;
                result.insert(QStringLiteral("range"), range);
                result.insert(QStringLiteral("placeholder"), QStringLiteral("foo"));
                response.insert(QStringLiteral("result"), result);
                send(response);
            }
        } else if (method == QLatin1String("textDocument/rename")) {
            // Тот же файл через documentChanges: клиент обязан понять обе
            // формы WorkspaceEdit, а не только changes.
            const QJsonObject params = message.value(QStringLiteral("params")).toObject();
            const QString uri = params.value(QStringLiteral("textDocument"))
                                    .toObject()
                                    .value(QStringLiteral("uri"))
                                    .toString();
            const QString newName = params.value(QStringLiteral("newName")).toString();
            QJsonObject start;
            start.insert(QStringLiteral("line"), 0);
            start.insert(QStringLiteral("character"), 4);
            QJsonObject end;
            end.insert(QStringLiteral("line"), 0);
            end.insert(QStringLiteral("character"), 7);
            QJsonObject range;
            range.insert(QStringLiteral("start"), start);
            range.insert(QStringLiteral("end"), end);
            QJsonObject edit;
            edit.insert(QStringLiteral("range"), range);
            edit.insert(QStringLiteral("newText"), newName);
            QJsonObject textDocument;
            textDocument.insert(QStringLiteral("uri"), uri);
            QJsonObject documentEdit;
            documentEdit.insert(QStringLiteral("textDocument"), textDocument);
            documentEdit.insert(QStringLiteral("edits"), QJsonArray{edit});
            QJsonObject result;
            result.insert(QStringLiteral("documentChanges"), QJsonArray{documentEdit});
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("textDocument/codeAction")) {
            const QJsonObject params = message.value(QStringLiteral("params")).toObject();
            const QJsonObject requestRange = params.value(QStringLiteral("range")).toObject();
            const QJsonArray given = params.value(QStringLiteral("context"))
                                         .toObject()
                                         .value(QStringLiteral("diagnostics"))
                                         .toArray();
            // Как clangd 18.1.3: правки ищутся по диапазону, а не по точке —
            // на точку с диагностикой в контексте настоящий сервер отвечает
            // пустым списком (проверено живьём). Пустой контекст — другое дело:
            // так спрашивает агент про место без диагностики, и заглушка, как и
            // clangd без контекста, отвечает списком.
            const bool pointRange = requestRange.value(QStringLiteral("start")) ==
                                    requestRange.value(QStringLiteral("end"));
            QJsonArray actions;
            if (given.isEmpty() || !pointRange) {
                // Два действия: первое с готовым edit (вставка строки в начало
                // файла), второе сервер пометил недоступным — агент обязан
                // показать причину и не пытаться его применить.
                const QString uri = params.value(QStringLiteral("textDocument"))
                                        .toObject()
                                        .value(QStringLiteral("uri"))
                                        .toString();
                QJsonObject start;
                start.insert(QStringLiteral("line"), 0);
                start.insert(QStringLiteral("character"), 0);
                QJsonObject insertRange;
                insertRange.insert(QStringLiteral("start"), start);
                insertRange.insert(QStringLiteral("end"), start);
                QJsonObject insert;
                insert.insert(QStringLiteral("range"), insertRange);
                insert.insert(QStringLiteral("newText"), QStringLiteral("#include <cstdio>\n"));
                QJsonObject changes;
                changes.insert(uri, QJsonArray{insert});
                QJsonObject edit;
                edit.insert(QStringLiteral("changes"), changes);
                QJsonObject include;
                include.insert(QStringLiteral("title"),
                               QStringLiteral("Добавить #include <cstdio>"));
                include.insert(QStringLiteral("kind"), QStringLiteral("quickfix"));
                include.insert(QStringLiteral("isPreferred"), true);
                include.insert(QStringLiteral("edit"), edit);
                QJsonObject reason;
                reason.insert(QStringLiteral("reason"), QStringLiteral("нужен C++20"));
                QJsonObject constAction;
                constAction.insert(QStringLiteral("title"), QStringLiteral("Сделать const"));
                constAction.insert(QStringLiteral("kind"), QStringLiteral("refactor"));
                constAction.insert(QStringLiteral("disabled"), reason);
                // Третье — простая Command, а не CodeAction: так clangd отдаёт
                // твики ({title, command-строка, arguments}), и клиент обязан
                // понимать обе формы.
                QJsonObject tweak;
                tweak.insert(QStringLiteral("title"), QStringLiteral("Заглушка-твик"));
                tweak.insert(QStringLiteral("command"), QStringLiteral("stub.applyTweak"));
                tweak.insert(QStringLiteral("arguments"), QJsonArray{});
                actions = QJsonArray{include, constAction, tweak};
            }
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), actions);
            send(response);
        } else if (method == QLatin1String("textDocument/rangeFormatting")) {
            // Одна правка: отступ в начале файла. Проверяется и то, что
            // options.tabSize доехал до сервера.
            const QJsonObject params = message.value(QStringLiteral("params")).toObject();
            const int tabSize = params.value(QStringLiteral("options"))
                                    .toObject()
                                    .value(QStringLiteral("tabSize"))
                                    .toInt();
            QJsonObject start;
            start.insert(QStringLiteral("line"), 0);
            start.insert(QStringLiteral("character"), 0);
            QJsonObject end;
            end.insert(QStringLiteral("line"), 0);
            end.insert(QStringLiteral("character"), 0);
            QJsonObject range;
            range.insert(QStringLiteral("start"), start);
            range.insert(QStringLiteral("end"), end);
            QJsonObject edit;
            edit.insert(QStringLiteral("range"), range);
            edit.insert(QStringLiteral("newText"), QString(tabSize, QLatin1Char(' ')));
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{edit});
            send(response);
        } else if (method == QLatin1String("textDocument/formatting")) {
            // Форматирование всего файла: две правки в разных строках — видно,
            // что клиент разобрал список целиком, а не только первую. Длина
            // отступа — из options, как у диапазонного запроса.
            const QJsonObject params = message.value(QStringLiteral("params")).toObject();
            const int tabSize = params.value(QStringLiteral("options"))
                                    .toObject()
                                    .value(QStringLiteral("tabSize"))
                                    .toInt();
            const QJsonObject origin{{QStringLiteral("line"), 0}, {QStringLiteral("character"), 0}};
            QJsonObject indent;
            indent.insert(QStringLiteral("range"), QJsonObject{{QStringLiteral("start"), origin},
                                                               {QStringLiteral("end"), origin}});
            indent.insert(QStringLiteral("newText"), QString(tabSize, QLatin1Char(' ')));
            const QJsonObject secondLine{{QStringLiteral("line"), 1},
                                         {QStringLiteral("character"), 0}};
            QJsonObject tail;
            tail.insert(QStringLiteral("range"), QJsonObject{{QStringLiteral("start"), secondLine},
                                                             {QStringLiteral("end"), secondLine}});
            tail.insert(QStringLiteral("newText"), QStringLiteral("-- formatted\n"));
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonArray{indent, tail});
            send(response);
        } else if (method == QLatin1String("textDocument/diagnostic")) {
            // Текст ошибки — свой на каждый ответ: «pull:<previousResultId>».
            // По нему видно, что клиент прислал previousResultId прошлого ответа.
            const QString previous = message.value(QStringLiteral("params"))
                                         .toObject()
                                         .value(QStringLiteral("previousResultId"))
                                         .toString();
            QJsonObject result;
            if (!pullEnabled) {
                result.insert(QStringLiteral("kind"), QStringLiteral("unchanged"));
                result.insert(QStringLiteral("resultId"), QStringLiteral("pull-none"));
            } else {
                QJsonObject start;
                start.insert(QStringLiteral("line"), 1);
                start.insert(QStringLiteral("character"), 2);
                QJsonObject end;
                end.insert(QStringLiteral("line"), 1);
                end.insert(QStringLiteral("character"), 5);
                QJsonObject range;
                range.insert(QStringLiteral("start"), start);
                range.insert(QStringLiteral("end"), end);
                QJsonObject diagnostic;
                diagnostic.insert(QStringLiteral("range"), range);
                diagnostic.insert(QStringLiteral("severity"), 1);
                diagnostic.insert(QStringLiteral("message"),
                                  QStringLiteral("pull:%1").arg(previous));
                diagnostic.insert(QStringLiteral("source"), QStringLiteral("stub-pull"));
                result.insert(QStringLiteral("kind"), QStringLiteral("full"));
                result.insert(QStringLiteral("resultId"),
                              QStringLiteral("pull-%1").arg(++pullCount));
                result.insert(QStringLiteral("items"), QJsonArray{diagnostic});
            }
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), result);
            send(response);
        } else if (method == QLatin1String("shutdown")) {
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), id);
            response.insert(QStringLiteral("result"), QJsonValue::Null);
            send(response);
        } else if (method == QLatin1String("exit")) {
            return 0;
        } else if (method.isEmpty() && id.toInt() == 900) {
            // Клиент ответил на наш запрос — теперь диагностика.
            publish(pendingUri, QStringLiteral("заглушка: ошибка"));
        }
    }
}

// Настройки серверов — во временном файле: боевой lsp.ini машины (если он
// есть) не должен решать, поднимается ли сервер в тесте.
void useTempLspSettings(const QTemporaryDir &dir)
{
    qputenv("CHUI_LSP_INI", QFile::encodeName(dir.filePath(QStringLiteral("lsp.ini"))));
}

// Настройки с одним изменённым языком: остальные — как в реестре.
LspSettings settingsWith(const QString &language, const QString &program,
                         const QStringList &arguments, bool enabled)
{
    LspSettings settings = LspSettings::load();
    for (LspServerSettings &server : settings.servers) {
        if (server.language != language)
            continue;
        server.program = program;
        server.arguments = arguments;
        server.enabled = enabled;
    }
    return settings;
}

// Живой прогон на настоящем сервере. Без `CHUI_LSP_LIVE=1` этих проверок нет:
// обычный прогон тестов не должен зависеть от того, что стоит на машине.
QString liveSkipReason()
{
    if (!qEnvironmentVariableIsSet("CHUI_LSP_LIVE"))
        return QStringLiteral("живой прогон выключен: нужен CHUI_LSP_LIVE=1");
    if (QStandardPaths::findExecutable(QStringLiteral("clangd")).isEmpty())
        return QStringLiteral("clangd не найден в PATH");
    return QString();
}

// То же для форматирования всего файла: единственный сервер, который есть в
// этой среде, — qmlls (он же единственный, кто форматирует QML). Требовать
// clangd здесь незачем: у него своего живого прогона хватает.
QString liveQmllsSkipReason()
{
    if (!qEnvironmentVariableIsSet("CHUI_LSP_LIVE"))
        return QStringLiteral("живой прогон выключен: нужен CHUI_LSP_LIVE=1");
    if (QStandardPaths::findExecutable(QStringLiteral("qmlls6")).isEmpty() &&
        QStandardPaths::findExecutable(QStringLiteral("qmlls")).isEmpty()) {
        return QStringLiteral("qmlls не найден в PATH");
    }
    return QString();
}

// То же для pylsp: диагностику даёт только pyflakes, причём в том же
// интерпретаторе, которым запущен сервер. В системном питоне его может не быть
// (PEP 668 закрывает install без root), поэтому интерпретатор задаётся явно:
// какой питон проекта выбран — знает человек, а не PATH. Строка — программа
// с аргументами, LspManager разбирает её как командную (ProgramOverride).
QString livePylspSkipReason()
{
    if (!qEnvironmentVariableIsSet("CHUI_LSP_LIVE"))
        return QStringLiteral("живой прогон выключен: нужен CHUI_LSP_LIVE=1");
    if (qEnvironmentVariable("CHUI_LSP_PYTHON").trimmed().isEmpty()) {
        return QStringLiteral("нет CHUI_LSP_PYTHON: нужен интерпретатор с pylsp и pyflakes "
                              "(python3 -m venv --system-site-packages build/lsp-venv; "
                              "build/lsp-venv/bin/python -m pip install pyflakes), затем "
                              "CHUI_LSP_PYTHON=\"build/lsp-venv/bin/python -m pylsp\"");
    }
    return QString();
}

// Заголовок с объявлениями и исходник с вызовами: кросс-файловый случай — то,
// ради чего живой прогон и делается (на одном файле references и rename ничего
// не доказывают). Строки и колонки — как в редакторе, с 1.
struct ClangdLiveFixture
{
    QTemporaryDir project;
    QTemporaryDir config;
    LspManager manager;
    QString header;
    QString source;
    QString messy;
    // Файл с ошибкой для быстрых правок: auto-import clangd предлагает только
    // на настоящей диагностике («printf» без <cstdio>).
    QString broken;

    // `value()` в строке 5 исходника: колонка 12 (4 пробела + «return »).
    static constexpr int kValueLine = 5;
    static constexpr int kValueColumn = 12;
    // `sum(1, 2)` в строке 10: колонка внутри аргументов.
    static constexpr int kSumLine = 10;
    static constexpr int kSumColumn = 16;

    ClangdLiveFixture()
    {
        useTempLspSettings(config);
        // Заглушку соседних тестов не тащим: она подменяет программу сервера.
        qunsetenv("CHUI_LSP_STUB");
        qputenv("CHUI_LSP_CPP", QByteArrayLiteral("clangd"));

        header = writeFile(project, QStringLiteral("a.h"),
                           QByteArrayLiteral("int value();\n"
                                             "int sum(int left, int right);\n"));
        source = writeFile(project, QStringLiteral("a.cpp"),
                           QByteArrayLiteral("#include \"a.h\"\n"
                                             "\n"
                                             "int twice()\n"
                                             "{\n"
                                             "    return value() + value();\n"
                                             "}\n"
                                             "\n"
                                             "int call()\n"
                                             "{\n"
                                             "    return sum(1, 2);\n"
                                             "}\n"));
        // Кривой файл для форматирования: выравнивать должен сервер, а не мы.
        messy = writeFile(project, QStringLiteral("b.cpp"),
                          QByteArrayLiteral("int   badly( int  x ) {return x;}\n"));
        // `printf` без <cstdio>: на этой диагностике clangd даёт auto-import.
        broken = writeFile(project, QStringLiteral("c.cpp"),
                           QByteArrayLiteral("int main()\n"
                                             "{\n"
                                             "    return printf(\"x\");\n"
                                             "}\n"));
        // Флаги сборки: с ними clangd знает язык и версию, а не угадывает.
        writeFile(project, QStringLiteral("compile_commands.json"),
                  QStringLiteral(R"([{"directory": "%1", "file": "%1/a.cpp", )"
                                 R"("command": "clang++ -std=c++17 -c a.cpp"}, )"
                                 R"({"directory": "%1", "file": "%1/c.cpp", )"
                                 R"("command": "clang++ -std=c++17 -c c.cpp"}])")
                      .arg(project.path())
                      .toUtf8());

        manager.setProjectRoot(project.path());
    }

    ~ClangdLiveFixture()
    {
        manager.stopAll();
        qunsetenv("CHUI_LSP_CPP");
        qunsetenv("CHUI_LSP_INI");
    }
};

// Живой JS/TS-сервер из node_modules дерева. Программа ищется вверх от
// каталога сборки, поэтому путь не зависит от того, куда положен build/:
// глобальная установка в этой среде не нужна (npm-пакет в PATH не попадает,
// его запускают через npx).
QString typescriptLiveProgram()
{
    QDir dir(QCoreApplication::applicationDirPath());
    for (int depth = 0; depth < 4; ++depth) {
        const QString candidate =
            dir.absoluteFilePath(QStringLiteral("node_modules/.bin/typescript-language-server"));
        if (QFileInfo(candidate).isExecutable())
            return candidate;
        if (!dir.cdUp())
            break;
    }
    return QString();
}

QString liveTypescriptSkipReason()
{
    if (!qEnvironmentVariableIsSet("CHUI_LSP_LIVE"))
        return QStringLiteral("живой прогон выключен: нужен CHUI_LSP_LIVE=1");
    if (typescriptLiveProgram().isEmpty()) {
        return QStringLiteral("typescript-language-server не установлен: "
                              "npm i -D typescript@5 typescript-language-server");
    }
    return QString();
}

// Семейство vscode-*-language-server (json, css, html из пакета
// vscode-langservers-extracted) — единственные живые серверы этой среды,
// объявляющие diagnosticProvider. Оговорка, снятая зондом: обработчик
// textDocument/diagnostic у них включается только у клиента, объявившего
// textDocument.diagnostic в clientCapabilities; без согласия провайдер в
// initialize объявлен, а на запрос приходит -32601 «Unhandled method». Наш
// клиент его объявляет (sendInitialize), иначе ответа не было бы вовсе.
// Программа сервера лежит в node_modules дерева и в PATH не попадает,
// поэтому ищется от каталога сборки вверх (так же — CHUI_LSP_CPP="clangd" —
// подставляют программу другие тесты).
QString lspLiveProgram(const QString &program)
{
    QDir dir(QCoreApplication::applicationDirPath());
    for (int depth = 0; depth < 4; ++depth) {
        const QString candidate =
            dir.absoluteFilePath(QStringLiteral("node_modules/.bin/%1").arg(program));
        if (QFileInfo(candidate).isExecutable())
            return candidate;
        if (!dir.cdUp())
            break;
    }
    return QString();
}

QString liveLangServerSkipReason(const QString &program)
{
    if (!qEnvironmentVariableIsSet("CHUI_LSP_LIVE"))
        return QStringLiteral("живой прогон выключен: нужен CHUI_LSP_LIVE=1");
    if (lspLiveProgram(program).isEmpty()) {
        return QStringLiteral("%1 не установлен: npm i -D vscode-langservers-extracted")
            .arg(program);
    }
    return QString();
}

QString jsonLiveProgram()
{
    return lspLiveProgram(QStringLiteral("vscode-json-language-server"));
}

QString liveJsonSkipReason()
{
    return liveLangServerSkipReason(QStringLiteral("vscode-json-language-server"));
}

// Файл и строки — те же, что у clangd-фикстуры: два направления
// call_hierarchy сравниваются на одном и том же коде двух языков.
struct TypescriptLiveFixture
{
    QTemporaryDir project;
    QTemporaryDir config;
    LspManager manager;
    QString source;

    // Строки и колонки — как в редакторе, с 1.
    static constexpr int kTwiceLine = 1;
    static constexpr int kTwiceColumn = 10;

    TypescriptLiveFixture()
    {
        useTempLspSettings(config);
        // Заглушку соседних тестов не тащим: она подменяет программу сервера.
        qunsetenv("CHUI_LSP_STUB");
        const QString program = typescriptLiveProgram();
        qputenv("CHUI_LSP_TYPESCRIPT", (program + QStringLiteral(" --stdio")).toUtf8());
        // preferences — то, без чего сервер молчит про inlayHint (проверено
        // зондом: без них пустой список, с ними две подсказки).
        LspSettings settings = LspSettings::load();
        for (LspServerSettings &server : settings.servers) {
            if (server.language == QLatin1String("typescript"))
                server.initializationOptions = lspInitializationHint(server.language);
        }
        settings.save();
        // Менеджер читает настройки в конструкторе, а фикстура пишет файл
        // позже — поэтому отдаём ему готовые явно, как это делает лист
        // «Языковые серверы» (без этого initializationOptions не доедут).
        manager.setSettings(LspSettings::load());

        source = writeFile(project, QStringLiteral("a.ts"),
                           QByteArrayLiteral("function twice(x: number): number {\n"
                                             "    return value(x) * 2;\n"
                                             "}\n"
                                             "\n"
                                             "function value(x: number): number {\n"
                                             "    return x + 1;\n"
                                             "}\n"
                                             "\n"
                                             "const result = twice(21);\n"));
        manager.setProjectRoot(project.path());
    }

    ~TypescriptLiveFixture()
    {
        manager.stopAll();
        qunsetenv("CHUI_LSP_TYPESCRIPT");
        qunsetenv("CHUI_LSP_INI");
    }
};

} // namespace

// Языковой сервер: рамки, рукопожатие, ответы на запросы сервера, разбор
// диагностики и семантических токенов — на заглушке, без внешних зависимостей.
class TestLsp : public QObject
{
    Q_OBJECT

private slots:
    void handshakeAnswersServerRequests();
    void capabilitiesReadFromServer();
    void semanticTokensDecodedByLegend();
    void hoverAndDefinitionRoundTrip();
    void referencesRoundTrip();
    void signatureHelpRoundTrip();
    void inlayHintsRoundTrip();
    void renameRoundTrip();
    void rangeFormattingRoundTrip();
    void formattingRoundTrip();
    void managerFormatsWholeFile();
    void codeActionsSendDiagnosticRange();
    void pullDiagnosticsRoundTrip();
    void pullDiagnosticsRestartForgetsResultId();
    void completionParsedFromList();
    void incrementalChangeSentAsRanges();
    void semanticTokensDeltaApplied();
    void managerBatchesIncrementalChanges();
    void managerRoutesByExtension();
    void managerPreparesUnopenedDocument();
    void watchedFilesNotifiedToServer();
    void oversizedFrameIsRefused();
    void managerAppliesSettings();
    void liveClangdReferences();
    void liveClangdRename();
    void liveClangdRangeFormatting();
    void liveClangdSignatureHelp();
    void liveClangdCallHierarchy();
    void liveClangdCodeAction();
    void liveQmllsFormatting();
    void liveQmllsDiagnosticsWithoutFixes();
    void livePylspDiagnostics();
    void liveQmllsWatchedFiles();
    void liveTypescriptCapabilities();
    void liveTypescriptInlayHints();
    void liveTypescriptCallHierarchy();
    void liveTypescriptDiagnostics();
    void liveTypescriptCodeActions();
    void liveJsonPullDiagnostics();
    void liveCssPullDiagnostics();
    void liveHtmlPullDiagnostics();
    void liveCssReferences();
    void liveCssCodeAction();
    void liveHtmlReferences();
    void liveJsonIncrementalChanges();
};

void TestLsp::handshakeAnswersServerRequests()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.qml"), QByteArrayLiteral("BAD text\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy diagnosticsSpy(&client, &LspClient::diagnostics);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    QVERIFY(client.isReady());
    QCOMPARE(client.tokenTypes(),
             QStringList({QStringLiteral("keyword"), QStringLiteral("variable")}));

    // Диагностика приходит только после того, как клиент ответил на запрос
    // сервера: молчащий клиент оставил бы заглушку ждать.
    client.openDocument(path, QStringLiteral("BAD text\n"));
    QTRY_COMPARE_WITH_TIMEOUT(diagnosticsSpy.count(), 1, 10000);
    QCOMPARE(diagnosticsSpy.at(0).at(0).toString(), path);
    const QVariantList items = diagnosticsSpy.at(0).at(1).toList();
    QCOMPARE(items.size(), 1);
    const QVariantMap item = items.at(0).toMap();
    QCOMPARE(item.value(QStringLiteral("severity")).toInt(), 1);
    QCOMPARE(item.value(QStringLiteral("line")).toInt(), 0);
    QCOMPARE(item.value(QStringLiteral("message")).toString(), QStringLiteral("заглушка: ошибка"));
    QVERIFY(client.receivedCount() >= 3);
    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

// Content-Length — данные от чужого процесса, а не от нас. «2147483647»
// складывалось с длиной заголовка и переполняло int: проверка «тело ещё не
// пришло» становилась ложной, remove() с отрицательным смещением ничего не
// удалял, и цикл в потоке UI крутился вечно. Тест падал бы по таймауту, если
// вернуть прежний разбор (а не по QTRY — зависанием всего прогона).
void TestLsp::oversizedFrameIsRefused()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("huge"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy failedSpy(&client, &LspClient::failed);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(failedSpy.count(), 1, 10000);
    // Отказ говорит, в чём дело: «слишком большое сообщение», а не «сервер упал».
    QVERIFY(failedSpy.at(0).at(0).toString().contains(QStringLiteral("большое")));
    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

// Возможности сервера из initialize: без них агент не отличит «сервер не
// умеет» от «сервер ничего не нашёл», а запрос ушёл бы в пустоту.
void TestLsp::capabilitiesReadFromServer()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);

    // bool и объект с опциями дают одно «умеет»: заглушка объявляет
    // references/documentRangeFormatting честным true, остальное — объектом
    // с настройками, как clangd и pylsp.
    QVERIFY(client.supportsReferences());
    QVERIFY(client.supportsPullDiagnostics());
    QVERIFY(client.supportsSignatureHelp());
    QVERIFY(client.supportsInlayHints());
    QVERIFY(client.supportsRename());
    QVERIFY(client.supportsRangeFormatting());
    // Форматирование всего файла — отдельный признак: диапазон и файл целиком
    // сервер объявляет по-разному.
    QVERIFY(client.supportsFormatting());
    // Старое чтение настроек не сломалось: легенда токенов на месте.
    QVERIFY(client.supportsSemanticTokens());

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

void TestLsp::hoverAndDefinitionRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("a.qml"), QByteArrayLiteral("int foo = 1;\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy hoverSpy(&client, &LspClient::hoverResult);
    QSignalSpy definitionSpy(&client, &LspClient::definitionResult);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    client.openDocument(path, QStringLiteral("int foo = 1;\n"));

    // Наведение: содержимое склеено в обычный текст, позиция вернулась та же,
    // о которой спрашивали (по ней интерфейс решает, показывать ли подсказку).
    client.requestHover(path, 3, 1);
    QTRY_COMPARE_WITH_TIMEOUT(hoverSpy.count(), 1, 10000);
    QCOMPARE(hoverSpy.at(0).at(0).toString(), path);
    QCOMPARE(hoverSpy.at(0).at(1).toInt(), 3);
    QCOMPARE(hoverSpy.at(0).at(2).toInt(), 1);
    QCOMPARE(hoverSpy.at(0).at(3).toString(), QStringLiteral("int foo()"));

    // Определение: Location разобран в {path, line, character}.
    client.requestDefinition(path, 3, 1);
    QTRY_COMPARE_WITH_TIMEOUT(definitionSpy.count(), 1, 10000);
    const QVariantList locations = definitionSpy.at(0).at(3).toList();
    QCOMPARE(locations.size(), 1);
    const QVariantMap target = locations.first().toMap();
    QCOMPARE(target.value(QStringLiteral("path")).toString(), path);
    QCOMPARE(target.value(QStringLiteral("line")).toInt(), 2);
    QCOMPARE(target.value(QStringLiteral("character")).toInt(), 4);
    // Конец диапазона: по нему references и rename видят, что именно выделено,
    // а не только куда перейти.
    QCOMPARE(target.value(QStringLiteral("endLine")).toInt(), 2);
    QCOMPARE(target.value(QStringLiteral("endCharacter")).toInt(), 7);

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

// Ссылки: массив Location, часть — в файлах, которых сервер не открывал.
// Путь берётся из ответа, а не из открытого документа: иначе агент
// показывал бы только текущий файл.
void TestLsp::referencesRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("r.qml"),
                                   QByteArrayLiteral("int foo = 1;\nint bar = foo;\n"));
    QVERIFY(!path.isEmpty());
    const QString other = dir.filePath(QStringLiteral("other.qml"));

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy referencesSpy(&client, &LspClient::referencesResult);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    client.openDocument(path, QStringLiteral("int foo = 1;\nint bar = foo;\n"));

    client.requestReferences(path, 1, 4);
    QTRY_COMPARE_WITH_TIMEOUT(referencesSpy.count(), 1, 10000);
    // Позиция возвращается та, о которой спрашивали: по ней агент отличает
    // свой ответ от запроса редактора.
    QCOMPARE(referencesSpy.at(0).at(0).toString(), path);
    QCOMPARE(referencesSpy.at(0).at(1).toInt(), 1);
    QCOMPARE(referencesSpy.at(0).at(2).toInt(), 4);

    const QVariantList locations = referencesSpy.at(0).at(3).toList();
    QCOMPARE(locations.size(), 2);
    QCOMPARE(locations.at(0).toMap().value(QStringLiteral("path")).toString(), path);
    // Заглушка возвращает спрошенную позицию: 1:4 — это и есть использование
    // `foo` во второй строке, а не выдуманная строка за концом файла.
    QCOMPARE(locations.at(0).toMap().value(QStringLiteral("line")).toInt(), 1);
    // Второе место — из файла, которого сервер не открывал.
    const QVariantMap second = locations.at(1).toMap();
    QCOMPARE(second.value(QStringLiteral("path")).toString(), other);
    QCOMPARE(second.value(QStringLiteral("line")).toInt(), 0);
    QCOMPARE(second.value(QStringLiteral("character")).toInt(), 1);

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

// Подсказка параметров: активная подпись и номер параметра берутся из ответа,
// а label параметра, пришедший офсетами в label подписи, разрешается в текст —
// иначе в попапе было бы «параметр 2/2: [8,13]».
void TestLsp::signatureHelpRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("s.qml"), QByteArrayLiteral("foo(1, 2)\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy helpSpy(&client, &LspClient::signatureHelpResult);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    client.openDocument(path, QStringLiteral("foo(1, 2)\n"));

    client.requestSignatureHelp(path, 0, 7);
    QTRY_COMPARE_WITH_TIMEOUT(helpSpy.count(), 1, 10000);
    // Позиция — та, о которой спрашивали: по ней попап понимает, жив ли он.
    QCOMPARE(helpSpy.at(0).at(0).toString(), path);
    QCOMPARE(helpSpy.at(0).at(1).toInt(), 0);
    QCOMPARE(helpSpy.at(0).at(2).toInt(), 7);

    const QVariantMap help = helpSpy.at(0).at(3).toMap();
    const QVariantList signatures = help.value(QStringLiteral("signatures")).toList();
    QCOMPARE(signatures.size(), 2);
    QCOMPARE(help.value(QStringLiteral("activeSignature")).toInt(), 0);
    QCOMPARE(help.value(QStringLiteral("activeParameter")).toInt(), 1);

    const QVariantMap first = signatures.at(0).toMap();
    QCOMPARE(first.value(QStringLiteral("label")).toString(),
             QStringLiteral("int foo(int a, const char *b)"));
    QCOMPARE(first.value(QStringLiteral("documentation")).toString(), QStringLiteral("делает foo"));
    const QVariantList parameters = first.value(QStringLiteral("parameters")).toList();
    QCOMPARE(parameters.size(), 2);
    // Офсеты [8,13] — это «int a» в label подписи.
    QCOMPARE(parameters.at(0).toMap().value(QStringLiteral("label")).toString(),
             QStringLiteral("int a"));
    QCOMPARE(parameters.at(1).toMap().value(QStringLiteral("label")).toString(),
             QStringLiteral("const char *b"));

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

// Подсказки в коде: две формы label (строка и массив частей), вид подсказки
// и её координаты — всё, что нужно плашке в редакторе.
void TestLsp::inlayHintsRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("i.qml"), QByteArrayLiteral("const a = 1;\nfoo(a);\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy hintsSpy(&client, &LspClient::inlayHintsResult);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    client.openDocument(path, QStringLiteral("const a = 1;\nfoo(a);\n"));

    client.requestInlayHints(path, 1, 1);
    QTRY_COMPARE_WITH_TIMEOUT(hintsSpy.count(), 1, 10000);
    QCOMPARE(hintsSpy.at(0).at(0).toString(), path);
    const QVariantList hints = hintsSpy.at(0).at(1).toList();
    QCOMPARE(hints.size(), 2);

    const QVariantMap first = hints.at(0).toMap();
    QCOMPARE(first.value(QStringLiteral("line")).toInt(), 1);
    QCOMPARE(first.value(QStringLiteral("character")).toInt(), 4);
    QCOMPARE(first.value(QStringLiteral("label")).toString(), QStringLiteral(": int"));
    QCOMPARE(first.value(QStringLiteral("kindName")).toString(), QStringLiteral("type"));
    QVERIFY(first.value(QStringLiteral("paddingRight")).toBool());

    // Части label склеены: QML рисует одну строку.
    const QVariantMap second = hints.at(1).toMap();
    QCOMPARE(second.value(QStringLiteral("label")).toString(), QStringLiteral("a: "));
    QCOMPARE(second.value(QStringLiteral("kindName")).toString(), QStringLiteral("parameter"));

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

// Переименование — два запроса подряд: подготовка (диапазон имени и
// placeholder) и сами правки. WorkspaceEdit разбирается из documentChanges:
// clangd шлёт именно её, а не changes.
void TestLsp::renameRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("r.qml"), QByteArrayLiteral("int foo = 1;\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy prepareSpy(&client, &LspClient::prepareRenameResult);
    QSignalSpy renameSpy(&client, &LspClient::renameResult);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    client.openDocument(path, QStringLiteral("int foo = 1;\n"));

    client.requestPrepareRename(path, 0, 4);
    QTRY_COMPARE_WITH_TIMEOUT(prepareSpy.count(), 1, 10000);
    QCOMPARE(prepareSpy.at(0).at(0).toString(), path);
    QCOMPARE(prepareSpy.at(0).at(1).toInt(), 0);
    QCOMPARE(prepareSpy.at(0).at(2).toInt(), 4);
    const QVariantMap info = prepareSpy.at(0).at(3).toMap();
    QVERIFY(info.value(QStringLiteral("available")).toBool());
    QCOMPARE(info.value(QStringLiteral("placeholder")).toString(), QStringLiteral("foo"));
    QCOMPARE(info.value(QStringLiteral("line")).toInt(), 0);
    QCOMPARE(info.value(QStringLiteral("character")).toInt(), 4);
    QCOMPARE(info.value(QStringLiteral("endLine")).toInt(), 0);
    QCOMPARE(info.value(QStringLiteral("endCharacter")).toInt(), 7);

    client.requestRename(path, 0, 4, QStringLiteral("bar"));
    QTRY_COMPARE_WITH_TIMEOUT(renameSpy.count(), 1, 10000);
    const QVariantMap edit = renameSpy.at(0).at(3).toMap();
    QVERIFY(edit.value(QStringLiteral("available")).toBool());
    const QVariantList files = edit.value(QStringLiteral("files")).toList();
    QCOMPARE(files.size(), 1);
    QCOMPARE(files.at(0).toMap().value(QStringLiteral("path")).toString(), path);
    const QVariantList edits = files.at(0).toMap().value(QStringLiteral("edits")).toList();
    QCOMPARE(edits.size(), 1);
    QCOMPARE(edits.at(0).toMap().value(QStringLiteral("newText")).toString(),
             QStringLiteral("bar"));
    QCOMPARE(edits.at(0).toMap().value(QStringLiteral("line")).toInt(), 0);
    QCOMPARE(edits.at(0).toMap().value(QStringLiteral("character")).toInt(), 4);

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

// Диагностика по запросу: полный отчёт приходит тем же сигналом, что и push,
// а повторный запрос несёт previousResultId — иначе сервер не смог бы ответить
// «unchanged» и каждый запрос стоил бы полного разбора файла.
void TestLsp::pullDiagnosticsRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("d.qml"), QByteArrayLiteral("int a;\nint b;\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_PULL", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy diagSpy(&client, &LspClient::diagnostics);
    // Отдельный сигнал ответа: по нему агент отличает свой ответ от push.
    QSignalSpy pullSpy(&client, &LspClient::pullDiagnostics);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    // Заглушка объявляет diagnosticProvider объектом — для клиента это «умеет».
    QVERIFY(client.supportsPullDiagnostics());
    client.openDocument(path, QStringLiteral("int a;\nint b;\n"));

    // Кроме ответа на запрос тем же сигналом diagnostics идёт push от заглушки
    // (она публикует ошибку сразу после didOpen) — ищем именно свой ответ,
    // а pullDiagnostics проверяем отдельно ниже.
    auto pullItem = [&diagSpy](const QString &message) {
        for (int i = 0; i < diagSpy.count(); ++i) {
            const QVariantList got = diagSpy.at(i).at(1).toList();
            for (const QVariant &value : got) {
                const QVariantMap candidate = value.toMap();
                if (candidate.value(QStringLiteral("source")).toString() ==
                        QLatin1String("stub-pull") &&
                    candidate.value(QStringLiteral("message")).toString() == message)
                    return candidate;
            }
        }
        return QVariantMap();
    };

    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(!pullItem(QStringLiteral("pull:")).isEmpty(), 10000);
    const QVariantMap item = pullItem(QStringLiteral("pull:"));
    QCOMPARE(item.value(QStringLiteral("line")).toInt(), 1);
    QCOMPARE(item.value(QStringLiteral("character")).toInt(), 2);
    QCOMPARE(item.value(QStringLiteral("endLine")).toInt(), 1);
    QCOMPARE(item.value(QStringLiteral("endCharacter")).toInt(), 5);
    QCOMPARE(item.value(QStringLiteral("severity")).toInt(), 1);
    QCOMPARE(item.value(QStringLiteral("source")).toString(), QStringLiteral("stub-pull"));
    // Текст ошибки — эхо previousResultId: первый запрос ушёл без него.
    QCOMPARE(item.value(QStringLiteral("message")).toString(), QStringLiteral("pull:"));
    // В pullDiagnostics push не попадает: всё, что там есть, — ответ на запрос
    // (у заглушки он помечен source=stub-pull, у push — stub). Иначе вызов
    // агента завершался бы на push, не дождавшись своего ответа.
    QVERIFY(pullSpy.count() >= 1);
    for (int i = 0; i < pullSpy.count(); ++i) {
        const QVariantList got = pullSpy.at(i).at(1).toList();
        for (const QVariant &value : got)
            QCOMPARE(value.toMap().value(QStringLiteral("source")).toString(),
                     QStringLiteral("stub-pull"));
    }

    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(!pullItem(QStringLiteral("pull:pull-1")).isEmpty(), 10000);

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_PULL");
}

// Перезапуск сервера не должен наследовать resultId прошлого процесса: новый
// сервер считает их заново, и запрос с чужим id вернул бы отказ или «unchanged»
// — панель «Проблемы» осталась бы с диагностикой старого сервера.
void TestLsp::pullDiagnosticsRestartForgetsResultId()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("restart.qml"), QByteArrayLiteral("int a;\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_PULL", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy diagSpy(&client, &LspClient::diagnostics);

    // Заглушка кладёт previousResultId в текст ошибки: «pull:<id>». Собираем
    // только её ответы (push от заглушки приходит с source=stub), по порядку —
    // так видно и первый ответ, и ответ после перезапуска.
    auto pullMessages = [&diagSpy]() {
        QStringList messages;
        for (int i = 0; i < diagSpy.count(); ++i) {
            const QVariantList items = diagSpy.at(i).at(1).toList();
            for (const QVariant &value : items) {
                const QVariantMap item = value.toMap();
                if (item.value(QStringLiteral("source")).toString() == QLatin1String("stub-pull"))
                    messages.append(item.value(QStringLiteral("message")).toString());
            }
        }
        return messages;
    };

    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    client.openDocument(path, QStringLiteral("int a;\n"));
    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(pullMessages().size() >= 1, 10000);
    QCOMPARE(pullMessages().value(0), QStringLiteral("pull:"));

    // Остановка и подъём на том же объекте клиента: так видно, что состояние
    // прошлого процесса не переехало в новый.
    client.stop();
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 2, 10000);
    client.openDocument(path, QStringLiteral("int a;\n"));
    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(pullMessages().size() >= 2, 10000);
    // Второй процесс начинает счёт заново. Прислали бы ему «pull-1» прошлого —
    // здесь оказалось бы «pull:pull-1».
    QCOMPARE(pullMessages().value(1), QStringLiteral("pull:"));

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_PULL");
}

// Форматирование диапазона: клиент обязан передать options (tabSize), а ответ
// разобрать в те же правки, что у переименования: путь применения один.
void TestLsp::rangeFormattingRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("f.qml"), QByteArrayLiteral("int a = 1;\nint b = 2;\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy formatSpy(&client, &LspClient::rangeFormattingResult);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    client.openDocument(path, QStringLiteral("int a = 1;\nint b = 2;\n"));

    client.requestRangeFormatting(path, 0, 0, 1, 0);
    QTRY_COMPARE_WITH_TIMEOUT(formatSpy.count(), 1, 10000);
    QCOMPARE(formatSpy.at(0).at(0).toString(), path);
    const QVariantList edits = formatSpy.at(0).at(1).toList();
    QCOMPARE(edits.size(), 1);
    // Заглушка отдаёт столько пробелов, сколько пришло в options.tabSize.
    QCOMPARE(edits.at(0).toMap().value(QStringLiteral("newText")).toString(),
             QStringLiteral("    "));

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

// Форматирование всего файла: отдельный запрос от диапазонного, а ответ — тем
// же видом правок. Заглушка отдаёт две правки в разных строках: видно и то,
// что options доехали, и то, что разобран весь список, а не первая правка.
void TestLsp::formattingRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("w.qml"), QByteArrayLiteral("One\nTwo\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy formatSpy(&client, &LspClient::formattingResult);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    QVERIFY(client.supportsFormatting());
    client.openDocument(path, QStringLiteral("One\nTwo\n"));

    client.requestFormatting(path);
    QTRY_COMPARE_WITH_TIMEOUT(formatSpy.count(), 1, 10000);
    QCOMPARE(formatSpy.at(0).at(0).toString(), path);
    const QVariantList edits = formatSpy.at(0).at(1).toList();
    QCOMPARE(edits.size(), 2);
    // Отступ — из options.tabSize, как у диапазонного запроса.
    QCOMPARE(edits.at(0).toMap().value(QStringLiteral("newText")).toString(),
             QStringLiteral("    "));
    QCOMPARE(edits.at(1).toMap().value(QStringLiteral("line")).toInt(), 1);
    QCOMPARE(edits.at(1).toMap().value(QStringLiteral("newText")).toString(),
             QStringLiteral("-- formatted\n"));

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

// Быстрые правки спрашиваются диапазоном диагностики, а не точкой: clangd
// 18.1.3 на пустой диапазон отвечает пустым списком даже с диагностикой в
// контексте (проверено живьём), и меню панели осталось бы пустым. Заглушка
// повторяет это поведение и без контекста, как clangd, отвечает списком — по
// этой разнице видно, что дело именно в диапазоне.
void TestLsp::codeActionsSendDiagnosticRange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("act.qml"), QByteArrayLiteral("int foo = 1;\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy actionsSpy(&client, &LspClient::codeActionsResult);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    client.openDocument(path, QStringLiteral("int foo = 1;\n"));

    // Контекст как у DiagnosticsModel::codeActionContext: строка 1 (с 0).
    const QVariantList diagnostics{QVariantMap{
        {QStringLiteral("range"),
         QVariantMap{{QStringLiteral("start"),
                      QVariantMap{{QStringLiteral("line"), 0}, {QStringLiteral("character"), 4}}},
                     {QStringLiteral("end"),
                      QVariantMap{{QStringLiteral("line"), 0}, {QStringLiteral("character"), 7}}}}},
        {QStringLiteral("severity"), 1},
        {QStringLiteral("message"), QStringLiteral("заглушка: ошибка")}}};
    client.requestCodeActions(path, 0, 5, diagnostics);
    QTRY_COMPARE_WITH_TIMEOUT(actionsSpy.count(), 1, 10000);
    const QVariantList listed = actionsSpy.at(0).at(3).toList();
    QCOMPARE(listed.size(), 3);
    // Третье действие — не CodeAction, а простая Command (так clangd отдаёт
    // твики): имя команды обязано доехать до списка, иначе правку не применить.
    QCOMPARE(listed.at(2).toMap().value(QStringLiteral("command")).toString(),
             QStringLiteral("stub.applyTweak"));

    // Без контекста (так спрашивает агент) — списком, как настоящий сервер.
    actionsSpy.clear();
    client.requestCodeActions(path, 0, 5);
    QTRY_COMPARE_WITH_TIMEOUT(actionsSpy.count(), 1, 10000);
    QVERIFY(!actionsSpy.at(0).at(3).toList().isEmpty());

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

void TestLsp::completionParsedFromList()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("c.qml"), QByteArrayLiteral("ba\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy completionSpy(&client, &LspClient::completionResult);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    client.openDocument(path, QStringLiteral("ba\n"));

    client.requestCompletion(path, 0, 2);
    QTRY_COMPARE_WITH_TIMEOUT(completionSpy.count(), 1, 10000);
    QCOMPARE(completionSpy.at(0).at(0).toString(), path);
    // Позиция возвращается та, о которой спрашивали: по ней попап считает
    // набранный префикс.
    QCOMPARE(completionSpy.at(0).at(1).toInt(), 0);
    QCOMPARE(completionSpy.at(0).at(2).toInt(), 2);

    const QVariantList items = completionSpy.at(0).at(3).toList();
    QCOMPARE(items.size(), 3);
    // CompletionList развёрнут в список, порядок — по sortText: без него
    // вариант уезжает в конец, а не встаёт по алфавиту.
    QCOMPARE(items.at(0).toMap().value(QStringLiteral("label")).toString(), QStringLiteral("foo"));
    QCOMPARE(items.at(1).toMap().value(QStringLiteral("label")).toString(), QStringLiteral("bar"));
    QCOMPARE(items.at(2).toMap().value(QStringLiteral("label")).toString(),
             QStringLiteral("printf"));

    const QVariantMap foo = items.at(0).toMap();
    QCOMPARE(foo.value(QStringLiteral("kindName")).toString(), QStringLiteral("variable"));
    QCOMPARE(foo.value(QStringLiteral("newText")).toString(), QStringLiteral("foo"));
    QVERIFY(foo.value(QStringLiteral("edit")).toMap().isEmpty());

    // Сниппет снят, а диапазон замены взят из textEdit — он главнее insertText.
    const QVariantMap bar = items.at(1).toMap();
    QCOMPARE(bar.value(QStringLiteral("kindName")).toString(), QStringLiteral("function"));
    QCOMPARE(bar.value(QStringLiteral("newText")).toString(), QStringLiteral("bar(value)"));
    const QVariantMap edit = bar.value(QStringLiteral("edit")).toMap();
    QCOMPARE(edit.value(QStringLiteral("newText")).toString(), QStringLiteral("bar(value)"));
    QCOMPARE(edit.value(QStringLiteral("line")).toInt(), 0);
    QCOMPARE(edit.value(QStringLiteral("endCharacter")).toInt(), 2);

    const QVariantList extra =
        items.at(2).toMap().value(QStringLiteral("additionalEdits")).toList();
    QCOMPARE(extra.size(), 1);
    QCOMPARE(extra.at(0).toMap().value(QStringLiteral("newText")).toString(),
             QStringLiteral("#include <cstdio>\n"));

    // Пока сервер думал, документ изменился — ответ уже про другое место.
    client.requestCompletion(path, 0, 2);
    client.changeDocument(path, QStringLiteral("bar\n"));
    QTest::qWait(300);
    QCOMPARE(completionSpy.count(), 1);

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

void TestLsp::semanticTokensDecodedByLegend()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("b.qml"), QByteArrayLiteral("Item {}\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");
    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy tokensSpy(&client, &LspClient::semanticTokens);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);

    client.openDocument(path, QStringLiteral("Item {}\n"));
    client.requestSemanticTokens(path);
    QTRY_COMPARE_WITH_TIMEOUT(tokensSpy.count(), 1, 10000);
    QCOMPARE(tokensSpy.at(0).at(0).toString(), path);
    const QVariantList tokens = tokensSpy.at(0).at(1).toList();
    QCOMPARE(tokens.size(), 1);
    const QVariantMap token = tokens.at(0).toMap();
    // Индексы легенды разворачиваются в имена: наружу отдаётся не число.
    QCOMPARE(token.value(QStringLiteral("type")).toString(), QStringLiteral("keyword"));
    QCOMPARE(token.value(QStringLiteral("line")).toInt(), 0);
    QCOMPARE(token.value(QStringLiteral("character")).toInt(), 0);
    QCOMPARE(token.value(QStringLiteral("length")).toInt(), 3);
    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

// Инкрементальная синхронизация: сервер объявил TextDocumentSyncKind.Incremental,
// и в didChange должны уйти диапазоны правок, а не весь текст.
void TestLsp::incrementalChangeSentAsRanges()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("d.qml"), QByteArrayLiteral("One\nTwo\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");
    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy diagnosticsSpy(&client, &LspClient::diagnostics);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);

    client.openDocument(path, QStringLiteral("One\nTwo\n"));

    // Диагностика прилетает и на didOpen (ответ на запрос сервера), поэтому
    // ищем эхо правки среди всех сообщений, а не у последнего.
    auto echoes = [&diagnosticsSpy]() {
        QStringList out;
        for (int i = 0; i < diagnosticsSpy.count(); ++i) {
            const QVariantList items = diagnosticsSpy.at(i).at(1).toList();
            if (!items.isEmpty())
                out.append(items.first().toMap().value(QStringLiteral("message")).toString());
        }
        return out;
    };

    // Вставили строку после «Two»: смещение 4 — это начало второй строки.
    QVector<LspClient::TextChange> changes;
    changes.append(LspClient::TextChange{4, 0, QStringLiteral("\nThree")});
    client.changeDocument(path, changes);
    QTRY_VERIFY_WITH_TIMEOUT(echoes().contains(QStringLiteral("range:1:0-1:0=\nThree")), 10000);

    // Полная замена по-прежнему уходит текстом без диапазона — сервер поймёт
    // это как замену документа целиком.
    client.changeDocument(path, QStringLiteral("Only\n"));
    QTRY_VERIFY_WITH_TIMEOUT(echoes().contains(QStringLiteral("full")), 10000);

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

// Delta-токены: второй запрос уходит как full/delta, и клиент сам применяет
// правку к прошлому набору — наружу отдаётся полный список.
void TestLsp::semanticTokensDeltaApplied()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("e.qml"), QByteArrayLiteral("Item {}\nMore\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");
    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy tokensSpy(&client, &LspClient::semanticTokens);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);

    client.openDocument(path, QStringLiteral("Item {}\nMore\n"));
    client.requestSemanticTokens(path);
    QTRY_COMPARE_WITH_TIMEOUT(tokensSpy.count(), 1, 10000);
    QCOMPARE(tokensSpy.at(0).at(1).toList().size(), 1);

    // Второй запрос — уже дельта: к прошлому набору добавляется второй токен.
    client.requestSemanticTokens(path);
    QTRY_COMPARE_WITH_TIMEOUT(tokensSpy.count(), 2, 10000);
    const QVariantList tokens = tokensSpy.at(1).at(1).toList();
    QCOMPARE(tokens.size(), 2);
    QCOMPARE(tokens.at(0).toMap().value(QStringLiteral("type")).toString(),
             QStringLiteral("keyword"));
    const QVariantMap added = tokens.at(1).toMap();
    QCOMPARE(added.value(QStringLiteral("line")).toInt(), 1);
    QCOMPARE(added.value(QStringLiteral("character")).toInt(), 0);
    QCOMPARE(added.value(QStringLiteral("length")).toInt(), 4);
    QCOMPARE(added.value(QStringLiteral("type")).toString(), QStringLiteral("variable"));

    client.stop();
    qunsetenv("CHUI_LSP_STUB");
}

// Пауза 120 мс: правки, накопленные за неё, уходят одним didChange, и
// диапазоны в нём считаются последовательно — от текста до правки.
void TestLsp::managerBatchesIncrementalChanges()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("n.qml"), QByteArrayLiteral("One\n"));
    QVERIFY(!path.isEmpty());
    useTempLspSettings(dir);

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());
    LspManager manager;
    manager.setProjectRoot(dir.path());
    QSignalSpy diagnosticsSpy(&manager, &LspManager::diagnostics);
    manager.openDocument(path, QStringLiteral("One\n"));
    QTRY_VERIFY_WITH_TIMEOUT(diagnosticsSpy.count() >= 1, 10000);

    // Два дописывания подряд, без паузы между ними: обе в одну пачку.
    // Текст сперва «One\n»: вставка в позицию 3 даёт «One\nTwo\n», а к нему
    // уже дописывается третья строка (позиция 8 — конец документа).
    manager.updateDocument(path, 3, 0, QStringLiteral("\nTwo"));
    manager.updateDocument(path, 8, 0, QStringLiteral("\nThree"));

    auto lastEcho = [&diagnosticsSpy]() {
        const QVariantList items = diagnosticsSpy.last().at(1).toList();
        return items.isEmpty() ? QString()
                               : items.first().toMap().value(QStringLiteral("message")).toString();
    };
    QTRY_VERIFY_WITH_TIMEOUT(lastEcho().contains(QStringLiteral("range:")), 10000);
    // Первая — конец первой строки, вторая — уже от текста после первой
    // правки («One\nTwo\n»), и обе в одном уведомлении.
    QCOMPARE(lastEcho(), QStringLiteral("range:0:3-0:3=\nTwo|range:2:0-2:0=\nThree"));

    manager.stopAll();
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

void TestLsp::managerRoutesByExtension()
{
    // Без сервера: путь по расширению решается без процессов.
    QCOMPARE(LspManager::languageForPath(QStringLiteral("a.cpp")), QStringLiteral("cpp"));
    QCOMPARE(LspManager::languageForPath(QStringLiteral("Main.qml")), QStringLiteral("qml"));
    QCOMPARE(LspManager::languageForPath(QStringLiteral("README.md")), QString());

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("c.qml"), QByteArrayLiteral("BAD text\n"));
    QVERIFY(!path.isEmpty());
    useTempLspSettings(dir);

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());
    LspManager manager;
    manager.setProjectRoot(dir.path());
    QSignalSpy diagnosticsSpy(&manager, &LspManager::diagnostics);
    manager.openDocument(path, QStringLiteral("BAD text\n"));
    QTRY_COMPARE_WITH_TIMEOUT(diagnosticsSpy.count(), 1, 10000);
    QCOMPARE(diagnosticsSpy.at(0).at(0).toString(), path);
    QCOMPARE(manager.runningCount(), 1);

    // Файл без сервера ничего не запускает и никого не трогает.
    const QString markdown =
        writeFile(dir, QStringLiteral("notes.md"), QByteArrayLiteral("# text\n"));
    manager.openDocument(markdown, QStringLiteral("# text\n"));
    QCOMPARE(manager.runningCount(), 1);
    manager.stopAll();
    QCOMPARE(manager.runningCount(), 0);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// Файл, которого редактор не открывал: менеджер читает его с диска и шлёт
// didOpen, иначе позиционные запросы по нему молча не уходят.
void TestLsp::managerPreparesUnopenedDocument()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("p.qml"), QByteArrayLiteral("One\n"));
    QVERIFY(!path.isEmpty());
    useTempLspSettings(dir);

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());
    LspManager manager;
    manager.setProjectRoot(dir.path());
    QSignalSpy diagnosticsSpy(&manager, &LspManager::diagnostics);

    // Документ никто не открывал — сервер узнаёт о нём именно отсюда.
    QVERIFY(manager.prepareDocument(path));
    QTRY_COMPARE_WITH_TIMEOUT(diagnosticsSpy.count(), 1, 10000);
    QCOMPARE(diagnosticsSpy.at(0).at(0).toString(), path);
    // После initialize признаки известны: агент спрашивает их прежде запроса.
    QVERIFY(manager.supportsReferences(path));
    QVERIFY(manager.supportsPullDiagnostics(path));
    // Повторный вызов не шлёт второй didOpen: документ уже у сервера.
    QVERIFY(manager.prepareDocument(path));
    QTest::qWait(300);
    QCOMPARE(diagnosticsSpy.count(), 1);

    // Язык без сервера — честное «нет», без запуска процессов.
    const QString markdown =
        writeFile(dir, QStringLiteral("notes.md"), QByteArrayLiteral("# text\n"));
    QVERIFY(!manager.prepareDocument(markdown));
    QVERIFY(!manager.supportsReferences(markdown));

    // Нечитаемый файл тоже не выдаётся за открытый.
    QVERIFY(!manager.prepareDocument(dir.filePath(QStringLiteral("missing.qml"))));

    manager.stopAll();
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// Форматирование всего файла так, как его зовёт команда «Форматировать файл»:
// менеджер → клиент → ответ сигналом → запись тем же applyServerEdits, что у
// агента и у быстрых правок. Заодно проверяется, что координаты правок
// заглушки легли именно в её файл.
void TestLsp::managerFormatsWholeFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("p.qml"), QByteArrayLiteral("One\nTwo\n"));
    QVERIFY(!path.isEmpty());
    useTempLspSettings(dir);

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());
    LspManager manager;
    manager.setProjectRoot(dir.path());
    QSignalSpy diagnosticsSpy(&manager, &LspManager::diagnostics);
    QSignalSpy formatSpy(&manager, &LspManager::formatting);

    QVERIFY(manager.prepareDocument(path));
    QTRY_COMPARE_WITH_TIMEOUT(diagnosticsSpy.count(), 1, 10000);
    QVERIFY(manager.supportsFormatting(path));
    manager.requestFormatting(path);
    QTRY_COMPARE_WITH_TIMEOUT(formatSpy.count(), 1, 10000);
    QCOMPARE(formatSpy.at(0).at(0).toString(), path);
    const QVariantList edits = formatSpy.at(0).at(1).toList();
    QCOMPARE(edits.size(), 2);

    FileTools::Context context{dir.path(), QStringLiteral("full"), {}};
    const FileTools::Result result = FileTools::applyServerEdits(
        context, QVariantList{QVariantMap{{QStringLiteral("path"), QStringLiteral("p.qml")},
                                          {QStringLiteral("edits"), edits}}});
    QVERIFY2(result.ok, qPrintable(result.output));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()), QStringLiteral("    One\n-- formatted\nTwo\n"));
    file.close();

    manager.stopAll();
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// Правка агента идёт мимо редактора: сервер обязан узнать о новом тексте, иначе
// диагностика в панели остаётся от старого содержимого. Открытый у нас документ
// получает didChange (полную замену), неоткрытый — didChangeWatchedFiles.
void TestLsp::watchedFilesNotifiedToServer()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString opened = writeFile(dir, QStringLiteral("p.qml"), QByteArrayLiteral("One\n"));
    const QString edited = writeFile(dir, QStringLiteral("q.qml"), QByteArrayLiteral("old\n"));
    QVERIFY(!opened.isEmpty() && !edited.isEmpty());
    useTempLspSettings(dir);

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());
    LspManager manager;
    manager.setProjectRoot(dir.path());
    QSignalSpy diagnosticsSpy(&manager, &LspManager::diagnostics);

    QVERIFY(manager.prepareDocument(opened));
    QTRY_COMPARE_WITH_TIMEOUT(diagnosticsSpy.count(), 1, 10000);
    QCOMPARE(diagnosticsSpy.at(0).at(0).toString(), opened);

    // Неоткрытый у нас файл: сервер узнаёт его событием, тип 2 (Changed).
    manager.notifyFilesChanged({edited});
    QTRY_COMPARE_WITH_TIMEOUT(diagnosticsSpy.count(), 2, 10000);
    QCOMPARE(diagnosticsSpy.at(1).at(0).toString(), edited);
    const QString watched = diagnosticsSpy.at(1)
                                .at(1)
                                .toList()
                                .at(0)
                                .toMap()
                                .value(QStringLiteral("message"))
                                .toString();
    QVERIFY2(watched == QLatin1String("watched q.qml=2"), qPrintable(watched));

    // Открытый: событие файловой системы его не обновит — нужен didChange.
    {
        QFile file(opened);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QByteArrayLiteral("Two\n"));
    }
    manager.notifyFilesChanged({opened});
    QTRY_COMPARE_WITH_TIMEOUT(diagnosticsSpy.count(), 3, 10000);
    QCOMPARE(diagnosticsSpy.at(2).at(0).toString(), opened);
    const QString echo = diagnosticsSpy.at(2)
                             .at(1)
                             .toList()
                             .at(0)
                             .toMap()
                             .value(QStringLiteral("message"))
                             .toString();
    QVERIFY2(echo == QLatin1String("full"), qPrintable(echo));

    manager.stopAll();
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

void TestLsp::managerAppliesSettings()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    useTempLspSettings(dir);
    const QString path = writeFile(dir, QStringLiteral("s.qml"), QByteArrayLiteral("One\n"));
    QVERIFY(!path.isEmpty());

    // Программу задаёт файл настроек, а не окружение: проверяется именно он.
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qunsetenv("CHUI_LSP_QML");
    const QString self = QCoreApplication::applicationFilePath();

    {
        // Выключен в настройках: сервер не поднимается и «не найден» не пишет.
        LspSettings off = settingsWith(QStringLiteral("qml"), self, {}, false);
        QString error;
        QVERIFY2(off.save(&error), qPrintable(error));

        LspManager manager;
        QSignalSpy statusSpy(&manager, &LspManager::statusChanged);
        manager.setProjectRoot(dir.path());
        manager.openDocument(path, QStringLiteral("One\n"));
        QCOMPARE(manager.runningCount(), 0);
        bool disabled = false;
        for (const QList<QVariant> &args : std::as_const(statusSpy))
            disabled = disabled || args.at(0).toString().contains(QStringLiteral("выключен"));
        QVERIFY(disabled);
    }

    {
        // Включили и задали программу файлом — сервер поднимается.
        LspSettings on =
            settingsWith(QStringLiteral("qml"), self, {QStringLiteral("--first")}, true);
        QString error;
        QVERIFY2(on.save(&error), qPrintable(error));

        LspManager manager;
        manager.setProjectRoot(dir.path());
        QSignalSpy diagnosticsSpy(&manager, &LspManager::diagnostics);
        manager.openDocument(path, QStringLiteral("One\n"));
        QTRY_COMPARE_WITH_TIMEOUT(diagnosticsSpy.count(), 1, 10000);

        // Смена аргументов на ходу — перезапуск: новый процесс заново шлёт
        // didOpen, и диагностика по тому же файлу приходит второй раз.
        manager.setSettings(
            settingsWith(QStringLiteral("qml"), self, {QStringLiteral("--second")}, true));
        QTRY_COMPARE_WITH_TIMEOUT(diagnosticsSpy.count(), 2, 10000);
        manager.stopAll();
    }

    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_INI");
}

// Живая проверка этапа 1 (clangd из PATH): «кто это использует» через границу
// файлов. Заглушка такой случай умеет, а настоящий сервер отвечает, только
// когда проект собран (`compile_commands.json`) и документ открыт у него.
void TestLsp::liveClangdReferences()
{
    const QString reason = liveSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    ClangdLiveFixture f;
    QVERIFY(!f.source.isEmpty());
    QVERIFY(f.manager.prepareDocument(f.source));
    QTRY_VERIFY_WITH_TIMEOUT(f.manager.supportsReferences(f.source), 60000);

    QSignalSpy spy(&f.manager, &LspManager::references);
    f.manager.requestReferences(f.source, ClangdLiveFixture::kValueLine - 1,
                                ClangdLiveFixture::kValueColumn - 1);
    QVERIFY2(spy.wait(60000), "clangd не ответил на references за минуту");

    const QVariantList locations = spy.last().at(3).toList();
    QStringList places;
    for (const QVariant &value : locations) {
        const QVariantMap location = value.toMap();
        places << QStringLiteral("%1:%2").arg(
            QFileInfo(location.value(QStringLiteral("path")).toString()).fileName(),
            QString::number(location.value(QStringLiteral("line")).toInt() + 1));
    }
    const QString seen = places.join(QLatin1Char(','));
    // Объявление в заголовке и вызов в исходнике — кросс-файловый случай.
    QVERIFY2(places.contains(QStringLiteral("a.h:1")), qPrintable(seen));
    QVERIFY2(places.contains(QStringLiteral("a.cpp:5")), qPrintable(seen));
}

// Живая проверка этапа 4 (clangd из PATH): один запрос rename правит и
// объявление в заголовке, и вызовы в исходнике — список правок берётся из
// ответа сервера, а не из нашего поиска по тексту.
void TestLsp::liveClangdRename()
{
    const QString reason = liveSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    ClangdLiveFixture f;
    QVERIFY(!f.source.isEmpty());
    QVERIFY(f.manager.prepareDocument(f.source));
    QTRY_VERIFY_WITH_TIMEOUT(f.manager.supportsRename(f.source), 60000);

    QSignalSpy spy(&f.manager, &LspManager::rename);
    f.manager.requestRename(f.source, ClangdLiveFixture::kValueLine - 1,
                            ClangdLiveFixture::kValueColumn - 1, QStringLiteral("amount"));
    QVERIFY2(spy.wait(60000), "clangd не ответил на rename за минуту");

    const QVariantMap edit = spy.last().at(3).toMap();
    QStringList files;
    bool renamed = false;
    for (const QVariant &value : edit.value(QStringLiteral("files")).toList()) {
        const QVariantMap file = value.toMap();
        files << QFileInfo(file.value(QStringLiteral("path")).toString()).fileName();
        for (const QVariant &textEdit : file.value(QStringLiteral("edits")).toList())
            renamed = renamed || textEdit.toMap().value(QStringLiteral("newText")).toString() ==
                                     QLatin1String("amount");
    }
    const QString seen = files.join(QLatin1Char(','));
    QVERIFY2(edit.value(QStringLiteral("available")).toBool(), qPrintable(seen));
    QVERIFY2(files.contains(QStringLiteral("a.h")), qPrintable(seen));
    QVERIFY2(files.contains(QStringLiteral("a.cpp")), qPrintable(seen));
    QVERIFY2(renamed, qPrintable(seen));
}

// Живая проверка форматирования (clangd из PATH): правки приходят от сервера,
// а не от своего выравнивателя; запрос идёт по диапазону, как после правки
// агента.
void TestLsp::liveClangdRangeFormatting()
{
    const QString reason = liveSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    ClangdLiveFixture f;
    QVERIFY(!f.messy.isEmpty());
    QVERIFY(f.manager.prepareDocument(f.messy));
    QTRY_VERIFY_WITH_TIMEOUT(f.manager.supportsRangeFormatting(f.messy), 60000);

    QSignalSpy spy(&f.manager, &LspManager::rangeFormatting);
    f.manager.requestRangeFormatting(f.messy, 0, 0, 0, 40);
    QVERIFY2(spy.wait(60000), "clangd не ответил на rangeFormatting за минуту");

    const QVariantList edits = spy.last().at(1).toList();
    QVERIFY(!edits.isEmpty());

    // Форматирование проверяется по результату, а не по отдельным правкам:
    // clangd режет выравнивание на куски (убрать пробел, вставить пробел), и
    // «правка содержит нужный текст» тут ничего не значит. Файл однострочный,
    // поэтому диапазоны — смещения в единственной строке.
    const QString line = QStringLiteral("int   badly( int  x ) {return x;}");
    QVector<QVariantMap> ordered;
    for (const QVariant &value : edits) {
        const QVariantMap edit = value.toMap();
        // Строки не переезжают: сервер правит ту же строку, что и мы, иначе
        // смещения ниже считались бы не от того текста.
        QCOMPARE(edit.value(QStringLiteral("line")).toInt(), 0);
        QCOMPARE(edit.value(QStringLiteral("endLine")).toInt(), 0);
        ordered.append(edit);
    }
    // От конца к началу: правки не перекрываются, но смещения считаны от
    // исходного текста, и после первой замены они бы уехали.
    std::sort(ordered.begin(), ordered.end(),
              [](const QVariantMap &left, const QVariantMap &right) {
                  return left.value(QStringLiteral("character")).toInt() >
                         right.value(QStringLiteral("character")).toInt();
              });
    QString formatted = line;
    for (const QVariantMap &edit : std::as_const(ordered)) {
        const int from = edit.value(QStringLiteral("character")).toInt();
        const int to = edit.value(QStringLiteral("endCharacter")).toInt();
        QVERIFY(from >= 0 && to >= from && to <= formatted.size());
        formatted.replace(from, to - from, edit.value(QStringLiteral("newText")).toString());
    }
    QCOMPARE(formatted, QStringLiteral("int badly(int x) { return x; }"));
}

// Живая проверка этапа 3 (clangd из PATH): подсказка параметров по позиции
// внутри аргументов. У qmlls 6.12 этого провайдера нет вовсе, поэтому
// единственный сервер, на котором ветку видно, — clangd.
void TestLsp::liveClangdSignatureHelp()
{
    const QString reason = liveSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    ClangdLiveFixture f;
    QVERIFY(!f.source.isEmpty());
    QVERIFY(f.manager.prepareDocument(f.source));
    QTRY_VERIFY_WITH_TIMEOUT(f.manager.supportsSignatureHelp(f.source), 60000);

    QSignalSpy spy(&f.manager, &LspManager::signatureHelp);
    f.manager.requestSignatureHelp(f.source, ClangdLiveFixture::kSumLine - 1,
                                   ClangdLiveFixture::kSumColumn - 1);
    QVERIFY2(spy.wait(60000), "clangd не ответил на signatureHelp за минуту");

    const QVariantMap help = spy.last().at(3).toMap();
    const QVariantList signatures = help.value(QStringLiteral("signatures")).toList();
    QVERIFY(!signatures.isEmpty());
    const QVariantMap active = signatures.first().toMap();
    const QString label = active.value(QStringLiteral("label")).toString();
    QVERIFY2(label.contains(QStringLiteral("sum")), qPrintable(label));
    QCOMPARE(active.value(QStringLiteral("parameters")).toList().size(), 2);
}

// Живой прогон «кто это зовёт»: clangd объявляет callHierarchyProvider булевым
// `true`, клиент читает это как «умеет оба направления». Здесь видно, что
// направления действительно работают, а не только объявлены: `value()` зовут
// дважды из `twice()`, а `twice()` зовёт `value()`.
void TestLsp::liveClangdCallHierarchy()
{
    const QString reason = liveSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    ClangdLiveFixture f;
    QVERIFY(!f.source.isEmpty());
    QVERIFY(f.manager.prepareDocument(f.source));
    QTRY_VERIFY_WITH_TIMEOUT(f.manager.supportsReferences(f.source), 60000);

    QSignalSpy spy(&f.manager, &LspManager::callHierarchy);
    // Кто зовёт value(): andvем в объявление вызова в строке 5.
    f.manager.requestCallHierarchy(f.source, ClangdLiveFixture::kValueLine - 1,
                                   ClangdLiveFixture::kValueColumn - 1);
    QVERIFY2(spy.wait(60000), "clangd не ответил на callHierarchy за минуту");
    const QVariantMap incoming = spy.last().at(3).toMap();
    QVERIFY(incoming.value(QStringLiteral("available")).toBool());
    QCOMPARE(incoming.value(QStringLiteral("direction")).toString(), QStringLiteral("incoming"));
    QStringList callers;
    for (const QVariant &value : incoming.value(QStringLiteral("calls")).toList())
        callers << value.toMap().value(QStringLiteral("name")).toString();
    QVERIFY2(callers.contains(QStringLiteral("twice")), qPrintable(callers.join(',')));

    // Кого зовёт twice(): имя функции — в строке 3, колонка 5 («int »).
    // Тут важен именно исход от реального сервера: clangd 18.1.3 объявляет
    // провайдера (объектом без полей, и клиент читает это как «умеет оба
    // направления»), а на `callHierarchy/outgoingCalls` отвечает ошибкой
    // «method not found». Правильный ответ на это — не тишина и не пустой
    // список, а честное «не умеет» с причиной; если когда-нибудь сервер
    // начнёт отвечать списком, проверка его примет.
    spy.clear();
    f.manager.requestCallHierarchy(f.source, 2, 4, /*outgoing=*/true);
    QVERIFY2(spy.wait(60000), "clangd не ответил на outgoingCalls за минуту");
    const QVariantMap outgoing = spy.last().at(3).toMap();
    QCOMPARE(outgoing.value(QStringLiteral("direction")).toString(), QStringLiteral("outgoing"));
    if (outgoing.value(QStringLiteral("available")).toBool()) {
        QStringList callees;
        for (const QVariant &value : outgoing.value(QStringLiteral("calls")).toList())
            callees << value.toMap().value(QStringLiteral("name")).toString();
        QVERIFY2(callees.contains(QStringLiteral("value")), qPrintable(callees.join(',')));
    } else {
        const QString message = outgoing.value(QStringLiteral("message")).toString();
        QVERIFY2(message.contains(QStringLiteral("outgoingCalls")), qPrintable(message));
    }
}

// Живые быстрые правки: на «printf без include» clangd отвечает списком правок —
// то самое, что панель «Проблемы» показывает строкой меню и применяет через
// applyCodeAction. Здесь видно и главное требование протокола: диагностику надо
// прислать в context.diagnostics — на пустой контекст clangd честно отвечает
// пустым списком (проверено вручную), и меню панели было бы вечно пустым.
void TestLsp::liveClangdCodeAction()
{
    const QString reason = liveSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    ClangdLiveFixture f;
    QVERIFY(!f.broken.isEmpty());
    // Диагностику собираем до запроса: у панели её роль играет DiagnosticsModel.
    QVariantList brokenDiagnostics;
    connect(&f.manager, &LspManager::diagnostics, &f.manager,
            [&brokenDiagnostics, &f](const QString &path, const QVariantList &items) {
                if (path == f.broken)
                    brokenDiagnostics = items;
            });
    QVERIFY(f.manager.prepareDocument(f.broken));
    QTRY_VERIFY_WITH_TIMEOUT(f.manager.supportsCodeActions(f.broken), 60000);
    QTRY_VERIFY_WITH_TIMEOUT(!brokenDiagnostics.isEmpty(), 60000);

    // Тот же контекст, что строит DiagnosticsModel::codeActionContext.
    QVariantList context;
    for (const QVariant &value : std::as_const(brokenDiagnostics)) {
        const QVariantMap item = value.toMap();
        if (item.value(QStringLiteral("line")).toInt() != 2)
            continue;
        context.append(QVariantMap{
            {QStringLiteral("range"),
             QVariantMap{
                 {QStringLiteral("start"), QVariantMap{{QStringLiteral("line"), 2},
                                                       {QStringLiteral("character"),
                                                        item.value(QStringLiteral("character"))}}},
                 {QStringLiteral("end"),
                  QVariantMap{
                      {QStringLiteral("line"), item.value(QStringLiteral("endLine"))},
                      {QStringLiteral("character"), item.value(QStringLiteral("endCharacter"))}}}}},
            {QStringLiteral("severity"), item.value(QStringLiteral("severity"))},
            {QStringLiteral("message"), item.value(QStringLiteral("message"))},
        });
    }
    QVERIFY(!context.isEmpty());

    QSignalSpy spy(&f.manager, &LspManager::codeActions);
    // Позиция — под именем «printf» (строка 3 с 1, колонка 12).
    f.manager.requestCodeActions(f.broken, 2, 11, context);
    QVERIFY2(spy.wait(60000), "clangd не ответил на codeAction за минуту");
    const QVariantList actions = spy.last().at(3).toList();
    QStringList seen;
    bool applicable = false;
    for (const QVariant &value : actions) {
        const QVariantMap action = value.toMap();
        seen << QStringLiteral("%1 [%2] edit=%3 cmd=%4")
                    .arg(action.value(QStringLiteral("title")).toString(),
                         action.value(QStringLiteral("kind")).toString(),
                         action.value(QStringLiteral("hasEdit")).toBool() ? QStringLiteral("да")
                                                                          : QStringLiteral("нет"),
                         action.value(QStringLiteral("command")).toString());
        // Применимо — значит есть что записывать: готовый edit (автодобавление
        // include) или команда сервера (у clangd твики приходят командой).
        if (action.value(QStringLiteral("hasEdit")).toBool() ||
            !action.value(QStringLiteral("command")).toString().isEmpty()) {
            applicable = true;
        }
    }
    QVERIFY2(!actions.isEmpty(), "clangd не предложил правок");
    QVERIFY2(applicable, qPrintable(seen.join(QStringLiteral(" | "))));
}

// Живое форматирование всего файла (`textDocument/formatting` на настоящем
// сервере). Заглушка доказывает только рамки и разбор ответа; здесь видно, что
// правки сервера действительно пишутся в файл и дают тот текст, который
// обещает команда «Форматировать файл». Прогон — под тем же флагом, что у
// clangd.
void TestLsp::liveQmllsFormatting()
{
    const QString reason = liveQmllsSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Кривой отступ: qmlls выравнивает файл целиком одной правкой, поэтому
    // проверяется результат, а не отдельные диапазоны.
    const QString path = writeFile(
        dir, QStringLiteral("messy.qml"),
        QByteArrayLiteral("import QtQuick\n\nItem {\n        id: root\n    width: 10\n}\n"));
    QVERIFY(!path.isEmpty());
    useTempLspSettings(dir);
    // Заглушку соседних тестов не тащим: она подменяет программу сервера.
    qunsetenv("CHUI_LSP_STUB");
    QString program = QStandardPaths::findExecutable(QStringLiteral("qmlls6"));
    if (program.isEmpty())
        program = QStandardPaths::findExecutable(QStringLiteral("qmlls"));
    qputenv("CHUI_LSP_QML", QFile::encodeName(program));

    LspManager manager;
    manager.setProjectRoot(dir.path());
    QVERIFY(manager.prepareDocument(path));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsFormatting(path), 60000);

    QSignalSpy spy(&manager, &LspManager::formatting);
    manager.requestFormatting(path);
    QVERIFY2(spy.wait(60000), "qmlls не ответил на formatting за минуту");
    const QVariantList edits = spy.last().at(1).toList();
    QVERIFY(!edits.isEmpty());

    // Тот же путь записи, что у команды «Форматировать файл».
    FileTools::Context context{dir.path(), QStringLiteral("full"), {}};
    const FileTools::Result result = FileTools::applyServerEdits(
        context, QVariantList{QVariantMap{{QStringLiteral("path"), QStringLiteral("messy.qml")},
                                          {QStringLiteral("edits"), edits}}});
    QVERIFY2(result.ok, qPrintable(result.output));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()),
             QStringLiteral("import QtQuick\n\nItem {\n    id: root\n    width: 10\n}\n"));
    file.close();

    manager.stopAll();
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// qmlls 6.12: диагностику он шлёт сам, без qmllintfmt в PATH (прежняя запись
// в TASKS.md это опровергала), а быстрых правок не предлагает ни на одну
// категорию — провайдер codeAction объявлен, ответ пустой. Проверено живьём
// на [unqualified], [unused-imports], [syntax], [incompatible-type],
// [missing-property] и [syntax.duplicate-ids]: на всех шести приходит пустой
// список и по диапазону диагностики, и по точке. Значит пустое меню в панели
// «Проблемы» на QML — ответ сервера, а не промах клиента, и ждать здесь
// исправления от qmlls нечего: qmllint --fix правит файл, но правок
// в протоколе сервер не отдаёт.
void TestLsp::liveQmllsDiagnosticsWithoutFixes()
{
    const QString reason = liveQmllsSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Необъявленное имя: категория [unqualified].
    const QString path =
        writeFile(dir, QStringLiteral("Bad.qml"),
                  QByteArrayLiteral("import QtQuick\n\nItem {\n    width: undefinedName\n}\n"));
    QVERIFY(!path.isEmpty());
    useTempLspSettings(dir);
    // Заглушку соседних тестов не тащим: она подменяет программу сервера.
    qunsetenv("CHUI_LSP_STUB");
    QString program = QStandardPaths::findExecutable(QStringLiteral("qmlls6"));
    if (program.isEmpty())
        program = QStandardPaths::findExecutable(QStringLiteral("qmlls"));
    qputenv("CHUI_LSP_QML", QFile::encodeName(program));

    LspManager manager;
    manager.setProjectRoot(dir.path());
    QVariantList broken;
    connect(&manager, &LspManager::diagnostics, &manager,
            [&broken, &path](const QString &changed, const QVariantList &items) {
                if (changed == path)
                    broken = items;
            });
    QVERIFY(manager.prepareDocument(path));
    QTRY_VERIFY_WITH_TIMEOUT(!broken.isEmpty(), 60000);

    const QVariantMap item = broken.first().toMap();
    QCOMPARE(item.value(QStringLiteral("source")).toString(), QStringLiteral("qmllint"));
    QVERIFY2(
        item.value(QStringLiteral("message")).toString().contains(QStringLiteral("Unqualified")),
        qPrintable(item.value(QStringLiteral("message")).toString()));
    // Провайдер объявлен: иначе панель «Проблемы» не показывала бы пункт меню
    // «Быстрые правки» вовсе, и пустой ответ ни о чём бы не говорил.
    QVERIFY(manager.supportsCodeActions(path));

    // Тот же контекст, что строит DiagnosticsModel::codeActionContext.
    const QVariantList context{QVariantMap{
        {QStringLiteral("range"),
         QVariantMap{
             {QStringLiteral("start"),
              QVariantMap{{QStringLiteral("line"), item.value(QStringLiteral("line"))},
                          {QStringLiteral("character"), item.value(QStringLiteral("character"))}}},
             {QStringLiteral("end"),
              QVariantMap{
                  {QStringLiteral("line"), item.value(QStringLiteral("endLine"))},
                  {QStringLiteral("character"), item.value(QStringLiteral("endCharacter"))}}}}},
        {QStringLiteral("severity"), item.value(QStringLiteral("severity"))},
        {QStringLiteral("message"), item.value(QStringLiteral("message"))}}};

    QSignalSpy spy(&manager, &LspManager::codeActions);
    manager.requestCodeActions(path, item.value(QStringLiteral("line")).toInt(),
                               item.value(QStringLiteral("character")).toInt(), context);
    QVERIFY2(spy.wait(60000), "qmlls не ответил на codeAction за минуту");
    QVERIFY2(spy.last().at(3).toList().isEmpty(),
             "qmlls начал предлагать правки: пересмотреть пункт в TASKS.md и снять проверку");

    manager.stopAll();
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// pylsp: диагностику присылает pyflakes, и только для открытого документа.
// Уведомление workspace/didChangeWatchedFiles (его шлёт
// LspManager::notifyFilesChanged после правок агента) сервер игнорирует: файл,
// о котором не было didOpen, остаётся без диагностики. Правка в памяти,
// наоборот, снимает ошибку сразу — цикла didChange → publishDiagnostics хватает,
// перечитывать файл с диска не нужно.
void TestLsp::livePylspDiagnostics()
{
    const QString reason = livePylspSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("a.py"), QByteArrayLiteral("print(undefined_name)\n"));
    // Второй файл существует на диске, но серверу о нём скажут только
    // уведомлением, без didOpen.
    const QString never =
        writeFile(dir, QStringLiteral("b.py"), QByteArrayLiteral("print(also_undefined)\n"));
    QVERIFY(!path.isEmpty() && !never.isEmpty());
    useTempLspSettings(dir);
    qunsetenv("CHUI_LSP_STUB");
    // CHUI_LSP_PYTHON уже задан окружением — LspManager берёт его как программу.

    LspManager manager;
    manager.setProjectRoot(dir.path());
    QHash<QString, QVariantList> byPath;
    connect(&manager, &LspManager::diagnostics, &manager,
            [&byPath](const QString &changed, const QVariantList &items) {
                byPath.insert(changed, items);
            });

    manager.openDocument(path, QStringLiteral("print(undefined_name)\n"));
    QTRY_VERIFY_WITH_TIMEOUT(!byPath.value(path).isEmpty(), 60000);
    const QVariantMap item = byPath.value(path).first().toMap();
    QCOMPARE(item.value(QStringLiteral("source")).toString(), QStringLiteral("pyflakes"));
    QVERIFY2(
        item.value(QStringLiteral("message")).toString().contains(QStringLiteral("undefined name")),
        qPrintable(item.value(QStringLiteral("message")).toString()));

    // Правка в памяти снимает ошибку: пустой список — тоже ответ сервера.
    manager.updateDocument(path, QStringLiteral("print(1)\n"));
    QTRY_VERIFY_WITH_TIMEOUT(byPath.value(path).isEmpty(), 60000);

    // Уведомление о файле: диагностики по неоткрытому документу нет. Три
    // секунды — не ожидание ответа, а окно, в котором он бы уже пришёл.
    manager.notifyFilesChanged(QStringList{never});
    QTest::qWait(3000);
    QVERIFY2(byPath.value(never).isEmpty(),
             "pylsp начал линтовать неоткрытые файлы: пункт в TASKS.md пора снять");

    manager.stopAll();
    qunsetenv("CHUI_LSP_INI");
}

// qmlls 6.12 на workspace/didChangeWatchedFiles не реагирует вовсе: файл,
// о котором не было didOpen, остаётся без диагностики — как и у pylsp. Правка
// агента до сервера доходит другим путём: открытый документ получает didChange
// (полная замена, текст перечитан с диска) и didSave за ним, и диагностика
// снимается. Проверено живьём на одном прогоне — обоими концами.
void TestLsp::liveQmllsWatchedFiles()
{
    const QString reason = liveQmllsSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // A открыт и с ошибкой, B лежит на диске с ошибкой, но серверу о нём
    // скажут только уведомлением, без didOpen.
    const QByteArray broken =
        QByteArrayLiteral("import QtQuick\n\nItem {\n    width: undefinedName\n}\n");
    const QString open = writeFile(dir, QStringLiteral("A.qml"), broken);
    const QString never =
        writeFile(dir, QStringLiteral("B.qml"),
                  QByteArrayLiteral("import QtQuick\n\nItem {\n    height: otherName\n}\n"));
    QVERIFY(!open.isEmpty() && !never.isEmpty());
    useTempLspSettings(dir);
    // Заглушку соседних тестов не тащим: она подменяет программу сервера.
    qunsetenv("CHUI_LSP_STUB");
    QString program = QStandardPaths::findExecutable(QStringLiteral("qmlls6"));
    if (program.isEmpty())
        program = QStandardPaths::findExecutable(QStringLiteral("qmlls"));
    qputenv("CHUI_LSP_QML", QFile::encodeName(program));

    LspManager manager;
    manager.setProjectRoot(dir.path());
    QHash<QString, QVariantList> byPath;
    connect(&manager, &LspManager::diagnostics, &manager,
            [&byPath](const QString &changed, const QVariantList &items) {
                byPath.insert(changed, items);
            });

    // didOpen — тот путь, которым qmlls документ действительно получает.
    manager.openDocument(open, QString::fromUtf8(broken));
    QTRY_VERIFY_WITH_TIMEOUT(!byPath.value(open).isEmpty(), 60000);

    // Уведомление о файле без didOpen: диагностики по нему нет. Три секунды —
    // не ожидание ответа, а окно, в котором он бы уже пришёл.
    manager.notifyFilesChanged(QStringList{never});
    QTest::qWait(3000);
    QVERIFY2(byPath.value(never).isEmpty(),
             "qmlls начал линтовать неоткрытые файлы: пункт в TASKS.md пора снять");

    // Правка агента для открытого файла: LspManager перечитывает диск и шлёт
    // didChange + didSave, ошибка уходит без переоткрытия документа.
    QVERIFY(!writeFile(dir, QStringLiteral("A.qml"),
                       QByteArrayLiteral("import QtQuick\n\nItem {\n    width: 1\n}\n"))
                 .isEmpty());
    manager.notifyFilesChanged(QStringList{open});
    QTRY_VERIFY_WITH_TIMEOUT(byPath.value(open).isEmpty(), 60000);

    manager.stopAll();
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// Что объявляет живой typescript-language-server: два пункта из TASKS.md
// держатся на этом — `inlayHint` (вывод типов) и pull-диагностика.
// Третий сервер подряд говорит одно и то же про diagnosticProvider: его нет
// ни у clangd 18.1.3, ни у qmlls 6.12, ни здесь — на запрос сервер отвечает
// «Unhandled method textDocument/diagnostic».
void TestLsp::liveTypescriptCapabilities()
{
    const QString reason = liveTypescriptSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    TypescriptLiveFixture f;
    QVERIFY(!f.source.isEmpty());
    QVERIFY(f.manager.prepareDocument(f.source));
    QTRY_VERIFY_WITH_TIMEOUT(f.manager.supportsInlayHints(f.source), 60000);
    qInfo("[INFO] LSP live=typescript inlayHint=да callHierarchy=да pullDiagnostics=%s",
          f.manager.supportsPullDiagnostics(f.source) ? "да" : "нет");
    QVERIFY(f.manager.supportsCallHierarchy(f.source));
    // Если сервер когда-нибудь научится pull-диагностике, проверка скажет об
    // этом падением — и пункт в TASKS.md пора будет закрывать живьём.
    QVERIFY(!f.manager.supportsPullDiagnostics(f.source));
}

// Вывод типов в коде: без preferences в initializationOptions сервер отдаёт
// пустой список, с ними — тип переменной и имена параметров. Это и есть
// живая проверка этапа 3 — в редакторе её видно плашкой, а клиент проверяется
// здесь, без окна.
void TestLsp::liveTypescriptInlayHints()
{
    const QString reason = liveTypescriptSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    TypescriptLiveFixture f;
    QVERIFY(!f.source.isEmpty());
    QVERIFY(f.manager.prepareDocument(f.source));
    QTRY_VERIFY_WITH_TIMEOUT(f.manager.supportsInlayHints(f.source), 60000);

    QSignalSpy spy(&f.manager, &LspManager::inlayHints);
    f.manager.requestInlayHints(f.source, 0, 8);
    QVERIFY2(spy.wait(60000), "typescript-language-server не ответил на inlayHint за минуту");
    const QVariantList hints = spy.last().at(1).toList();
    QStringList labels;
    bool hasParameter = false;
    bool hasNumberType = false;
    for (const QVariant &value : hints) {
        const QVariantMap hint = value.toMap();
        const QString label = hint.value(QStringLiteral("label")).toString();
        labels << label;
        if (hint.value(QStringLiteral("kindName")).toString() == QLatin1String("parameter"))
            hasParameter = true;
        if (label.contains(QStringLiteral("number")))
            hasNumberType = true;
    }
    qInfo("[INFO] LSP live=typescript inlayHint hints=%d: %s", int(hints.size()),
          qPrintable(labels.join(QStringLiteral(" | "))));
    QVERIFY2(!hints.isEmpty(), "подсказок нет: проверь initializationOptions.preferences");
    QVERIFY2(hasNumberType, qPrintable(labels.join(QStringLiteral(" | "))));
    QVERIFY2(hasParameter, qPrintable(labels.join(QStringLiteral(" | "))));
}

// «Кого зовёт» — то, чего clangd 18.1.3 не умеет: объявляет провайдера и
// отвечает «method not found». Здесь исходящий ход настоящий: `twice()` зовёт
// `value()`, и ответ приходит списком, а не ошибкой.
void TestLsp::liveTypescriptCallHierarchy()
{
    const QString reason = liveTypescriptSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    TypescriptLiveFixture f;
    QVERIFY(!f.source.isEmpty());
    QVERIFY(f.manager.prepareDocument(f.source));
    QTRY_VERIFY_WITH_TIMEOUT(f.manager.supportsCallHierarchy(f.source), 60000);

    QSignalSpy spy(&f.manager, &LspManager::callHierarchy);
    f.manager.requestCallHierarchy(f.source, TypescriptLiveFixture::kTwiceLine - 1,
                                   TypescriptLiveFixture::kTwiceColumn - 1, /*outgoing=*/true);
    QVERIFY2(spy.wait(60000), "typescript-language-server не ответил на outgoingCalls за минуту");
    const QVariantMap outgoing = spy.last().at(3).toMap();
    QCOMPARE(outgoing.value(QStringLiteral("direction")).toString(), QStringLiteral("outgoing"));
    QVERIFY2(outgoing.value(QStringLiteral("available")).toBool(),
             qPrintable(outgoing.value(QStringLiteral("message")).toString()));
    QStringList callees;
    for (const QVariant &value : outgoing.value(QStringLiteral("calls")).toList())
        callees << value.toMap().value(QStringLiteral("name")).toString();
    qInfo("[INFO] LSP live=typescript outgoingCalls: %s", qPrintable(callees.join(',')));
    QVERIFY2(callees.contains(QStringLiteral("value")), qPrintable(callees.join(',')));
}

// Диагностика четвёртого сервера: tsserver шлёт push на didOpen, и клиент
// разбирает её теми же полями, что у clangd и qmlls. Ошибка — настоящая
// (строка в число), чтобы её привёл не линтер по стилю, а проверка типов.
void TestLsp::liveTypescriptDiagnostics()
{
    const QString reason = liveTypescriptSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    TypescriptLiveFixture f;
    const QString broken = writeFile(f.project, QStringLiteral("bad.ts"),
                                     QByteArrayLiteral("const size: number = \"строка\";\n"));
    QVERIFY(!broken.isEmpty());
    QSignalSpy spy(&f.manager, &LspManager::diagnostics);
    QVERIFY(f.manager.prepareDocument(broken));
    QVERIFY2(spy.wait(60000), "typescript-language-server не прислал диагностику за минуту");
    QStringList messages;
    for (const QVariant &value : spy.last().at(1).toList())
        messages << value.toMap().value(QStringLiteral("message")).toString();
    qInfo("[INFO] LSP live=typescript diagnostics=%d: %s", int(messages.size()),
          qPrintable(messages.join(QStringLiteral(" | "))));
    QVERIFY(!messages.isEmpty());
    QVERIFY2(messages.join(QLatin1Char(' ')).contains(QStringLiteral("not assignable")),
             qPrintable(messages.join(QStringLiteral(" | "))));
}

// Быстрые правки четвёртого сервера: tsserver не только объявляет
// codeActionProvider, но и отдаёт готовые правки с edit — раньше «правки
// отдаёт только clangd» было верно для трёх серверов, не для этого.
void TestLsp::liveTypescriptCodeActions()
{
    const QString reason = liveTypescriptSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    TypescriptLiveFixture f;
    // Неиспользуемое объявление и импорт несуществующего модуля — две ошибки,
    // к которым tsserver даёт разные правки.
    const QString broken = writeFile(
        f.project, QStringLiteral("quick.ts"),
        QByteArrayLiteral("import { unused } from \"./nope\";\n\nconst size: number = 1;\n"));
    QVERIFY(!broken.isEmpty());
    // Контекст берётся у самой модели, как в приложении: именно она кладёт
    // code диагностики в codeActionContext, а без него tsserver быстрых
    // правок не даёт вовсе — только refactor «Move to a new file».
    DiagnosticsModel model;
    connect(&f.manager, &LspManager::diagnostics, &model,
            [&model](const QString &path, const QVariantList &items) {
                model.setFileDiagnostics(path, items);
            });
    QVERIFY(f.manager.prepareDocument(broken));
    QTRY_VERIFY_WITH_TIMEOUT(f.manager.supportsCodeActions(broken), 60000);
    QVariantList context;
    QTRY_VERIFY_WITH_TIMEOUT(!(context = model.codeActionContext(broken, 2)).isEmpty(), 60000);

    QSignalSpy spy(&f.manager, &LspManager::codeActions);
    f.manager.requestCodeActions(broken, 2, 6, context);
    QVERIFY2(spy.wait(60000), "typescript-language-server не ответил на codeAction за минуту");
    const QVariantList actions = spy.last().at(3).toList();
    QStringList titles;
    bool editable = false;
    for (const QVariant &value : actions) {
        const QVariantMap action = value.toMap();
        titles << action.value(QStringLiteral("title")).toString();
        if (action.value(QStringLiteral("hasEdit")).toBool())
            editable = true;
    }
    qInfo("[INFO] LSP live=typescript codeAction=%d: %s", int(actions.size()),
          qPrintable(titles.join(QStringLiteral(" | "))));
    QVERIFY2(!actions.isEmpty(), "tsserver не предложил правок");
    QVERIFY2(editable, qPrintable(titles.join(QStringLiteral(" | "))));
    // Быстрая правка к самой диагностике, а не только refactor: в контексте
    // есть code — значит модель его не потеряла.
    QVERIFY2(titles.join(QLatin1Char(' ')).contains(QStringLiteral("unused")),
             qPrintable(titles.join(QStringLiteral(" | "))));
}

// Этап 2 живьём: pull-диагностика против сервера, который её объявляет. Из
// четырёх серверов среды её не умеет ни один (clangd 18.1.3, qmlls 6.12,
// typescript-language-server), поэтому ветка держалась на заглушке — здесь она
// проверена настоящим ответом на textDocument/diagnostic. Проверяется то, ради
// чего этап: ошибки приходят своим ответом (pullDiagnostics), поля разобраны
// тем же путём, что у push, а после правки мимо сервера ответ уже про новый
// текст — push приходит когда захочет сервер, а шаг агента должен видеть то,
// что сам только что записал.
void TestLsp::liveJsonPullDiagnostics()
{
    const QString reason = liveJsonSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    QTemporaryDir project;
    QVERIFY(project.isValid());
    // Висячая запятая: ошибка самого json, без схем и настроек.
    const QString broken = QStringLiteral("{\n  \"a\": 1,\n  \"b\": 2,\n}\n");
    const QString path = writeFile(project, QStringLiteral("a.json"), broken.toUtf8());
    QVERIFY(!path.isEmpty());

    LspClient client;
    LspClient::ServerConfig config;
    config.program = jsonLiveProgram();
    config.arguments = QStringList{QStringLiteral("--stdio")};
    config.languageId = QStringLiteral("json");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy pullSpy(&client, &LspClient::pullDiagnostics);
    QVERIFY2(client.start(config, project.path()), qPrintable(client.statusText()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 60000);
    QVERIFY2(client.supportsPullDiagnostics(), "сервер не объявил diagnosticProvider");

    client.openDocument(path, broken);
    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(pullSpy.count() >= 1, 60000);
    const QVariantList items = pullSpy.last().at(1).toList();
    QStringList messages;
    for (const QVariant &value : items)
        messages << value.toMap().value(QStringLiteral("message")).toString();
    qInfo("[INFO] LSP live=json pull diagnostics=%d: %s", int(items.size()),
          qPrintable(messages.join(QStringLiteral(" | "))));
    QVERIFY2(!items.isEmpty(), "сервер ответил пустым списком на висячую запятую");
    // Координаты — LSP, с нуля: запятая в третьей строке (2), колонка 8;
    // severity 1 — «ошибка», source — имя сервера в диагностике.
    const QVariantMap item = items.first().toMap();
    QCOMPARE(item.value(QStringLiteral("line")).toInt(), 2);
    QCOMPARE(item.value(QStringLiteral("character")).toInt(), 8);
    QCOMPARE(item.value(QStringLiteral("severity")).toInt(), 1);
    QCOMPARE(item.value(QStringLiteral("source")).toString(), QStringLiteral("json"));

    // Правка мимо сервера — так пишет агент: текст целиком, затем didSave.
    // Push после этого может не прийти вовсе (объявившему textDocument.diagnostic
    // сервер отвечает только на запросы), поэтому ждать его бессмысленно:
    // свежий список должен принести наш же запрос.
    client.changeDocument(path, QStringLiteral("{\n  \"a\": 1,\n  \"b\": 2\n}\n"));
    client.saveDocument(path);
    const int before = pullSpy.count();
    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(pullSpy.count() > before, 60000);
    const QVariantList after = pullSpy.last().at(1).toList();
    QStringList afterMessages;
    for (const QVariant &value : after)
        afterMessages << value.toMap().value(QStringLiteral("message")).toString();
    qInfo("[INFO] LSP live=json pull after edit=%d: %s", int(after.size()),
          qPrintable(afterMessages.join(QStringLiteral(" | "))));
    QVERIFY2(after.isEmpty(), qPrintable(afterMessages.join(QStringLiteral(" | "))));

    client.stop();
}

// CSS — второй язык реестра с pull-диагностикой, из того же пакета
// vscode-langservers-extracted. Проверяется то, чего не было: сервер объявляет
// diagnosticProvider и отвечает на textDocument/diagnostic, но только когда
// клиент ответил на workspace/configuration (с null на `a { color: ; }`
// приходит пустой список — снято зондом до configurationFor). Push этот
// сервер не шлёт вовсе, так что свежий список приносит только запрос.
void TestLsp::liveCssPullDiagnostics()
{
    const QString reason = liveLangServerSkipReason(QStringLiteral("vscode-css-language-server"));
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    QTemporaryDir project;
    QVERIFY(project.isValid());
    // Пустое значение свойства — ошибка самого css: ни схем, ни файла настроек.
    const QString broken = QStringLiteral("a { color: ; }\n");
    const QString path = writeFile(project, QStringLiteral("a.css"), broken.toUtf8());
    QVERIFY(!path.isEmpty());

    LspClient client;
    LspClient::ServerConfig config;
    config.program = lspLiveProgram(QStringLiteral("vscode-css-language-server"));
    config.arguments = QStringList{QStringLiteral("--stdio")};
    config.languageId = QStringLiteral("css");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy pullSpy(&client, &LspClient::pullDiagnostics);
    QVERIFY2(client.start(config, project.path()), qPrintable(client.statusText()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 60000);
    QVERIFY2(client.supportsPullDiagnostics(), "сервер не объявил diagnosticProvider");

    client.openDocument(path, broken);
    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(pullSpy.count() >= 1, 60000);
    const QVariantList items = pullSpy.last().at(1).toList();
    QStringList messages;
    for (const QVariant &value : items)
        messages << value.toMap().value(QStringLiteral("message")).toString();
    qInfo("[INFO] LSP live=css pull diagnostics=%d: %s", int(items.size()),
          qPrintable(messages.join(QStringLiteral(" | "))));
    QVERIFY2(!items.isEmpty(), "сервер ответил пустым списком на пустое значение свойства");
    // Координаты — LSP, с нуля: точка с запятой в первой строке (0), колонка 11;
    // severity 1 — «ошибка», source — имя сервера в диагностике.
    const QVariantMap item = items.first().toMap();
    QCOMPARE(item.value(QStringLiteral("line")).toInt(), 0);
    QCOMPARE(item.value(QStringLiteral("character")).toInt(), 11);
    QCOMPARE(item.value(QStringLiteral("severity")).toInt(), 1);
    QCOMPARE(item.value(QStringLiteral("source")).toString(), QStringLiteral("css"));

    // Правка мимо сервера — так пишет агент: текст целиком и didSave.
    client.changeDocument(path, QStringLiteral("a { color: red; }\n"));
    client.saveDocument(path);
    const int before = pullSpy.count();
    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(pullSpy.count() > before, 60000);
    const QVariantList after = pullSpy.last().at(1).toList();
    QStringList afterMessages;
    for (const QVariant &value : after)
        afterMessages << value.toMap().value(QStringLiteral("message")).toString();
    qInfo("[INFO] LSP live=css pull after edit=%d: %s", int(after.size()),
          qPrintable(afterMessages.join(QStringLiteral(" | "))));
    QVERIFY2(after.isEmpty(), qPrintable(afterMessages.join(QStringLiteral(" | "))));

    client.stop();
}

// HTML — третий pull-сервер пакета. Самой разметки он не проверяет (снято
// зондом: ни незакрытый <div>, ни дубль id не дают ничего), диагностика у него
// про вложенные <style>/<script> — с source css или javascript. Валидация при
// этом по умолчанию выключена, так что этот тест держит и ответ клиента на
// workspace/configuration (configurationFor в LspClient.cpp).
void TestLsp::liveHtmlPullDiagnostics()
{
    const QString reason = liveLangServerSkipReason(QStringLiteral("vscode-html-language-server"));
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    QTemporaryDir project;
    QVERIFY(project.isValid());
    const QString broken = QStringLiteral("<style>a { color: ; }</style>\n");
    const QString path = writeFile(project, QStringLiteral("a.html"), broken.toUtf8());
    QVERIFY(!path.isEmpty());

    LspClient client;
    LspClient::ServerConfig config;
    config.program = lspLiveProgram(QStringLiteral("vscode-html-language-server"));
    config.arguments = QStringList{QStringLiteral("--stdio")};
    config.languageId = QStringLiteral("html");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy pullSpy(&client, &LspClient::pullDiagnostics);
    QVERIFY2(client.start(config, project.path()), qPrintable(client.statusText()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 60000);
    QVERIFY2(client.supportsPullDiagnostics(), "сервер не объявил diagnosticProvider");

    client.openDocument(path, broken);
    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(pullSpy.count() >= 1, 60000);
    const QVariantList items = pullSpy.last().at(1).toList();
    QStringList messages;
    for (const QVariant &value : items)
        messages << value.toMap().value(QStringLiteral("message")).toString();
    qInfo("[INFO] LSP live=html pull diagnostics=%d: %s", int(items.size()),
          qPrintable(messages.join(QStringLiteral(" | "))));
    QVERIFY2(!items.isEmpty(), "html-сервер не проверил вложенный style");
    // Диагностику вложенного css отдаёт css-сервис — source css, а не html.
    const QVariantMap item = items.first().toMap();
    QCOMPARE(item.value(QStringLiteral("line")).toInt(), 0);
    QCOMPARE(item.value(QStringLiteral("character")).toInt(), 18);
    QCOMPARE(item.value(QStringLiteral("severity")).toInt(), 1);
    QCOMPARE(item.value(QStringLiteral("source")).toString(), QStringLiteral("css"));

    client.changeDocument(path, QStringLiteral("<style>a { color: red; }</style>\n"));
    client.saveDocument(path);
    const int before = pullSpy.count();
    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(pullSpy.count() > before, 60000);
    const QVariantList after = pullSpy.last().at(1).toList();
    QStringList afterMessages;
    for (const QVariant &value : after)
        afterMessages << value.toMap().value(QStringLiteral("message")).toString();
    qInfo("[INFO] LSP live=html pull after edit=%d: %s", int(after.size()),
          qPrintable(afterMessages.join(QStringLiteral(" | "))));
    QVERIFY2(after.isEmpty(), qPrintable(afterMessages.join(QStringLiteral(" | "))));

    client.stop();
}

// CSS в реестре — не только ради диагностики: сервер объявляет и references
// (refs=1 в логе initialize), поэтому find_references работает на .css так
// же, как на cpp. Проверяется через менеджер — то есть заодно и то, что .css
// получил сервер из реестра, а не из теста.
void TestLsp::liveCssReferences()
{
    const QString reason = liveLangServerSkipReason(QStringLiteral("vscode-css-language-server"));
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    QTemporaryDir project;
    QVERIFY(project.isValid());
    // Класс .cls объявлен в первом правиле и использован во втором.
    const QString css = QStringLiteral(".cls { color: red; }\ndiv.cls { color: blue; }\n");
    const QString path = writeFile(project, QStringLiteral("a.css"), css.toUtf8());
    QVERIFY(!path.isEmpty());

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    useTempLspSettings(lspDir);
    qunsetenv("CHUI_LSP_STUB");
    qputenv("CHUI_LSP_CSS", (lspLiveProgram(QStringLiteral("vscode-css-language-server")) +
                             QStringLiteral(" --stdio"))
                                .toUtf8());

    LspManager manager;
    manager.setProjectRoot(project.path());
    QCOMPARE(manager.languageForPath(path), QStringLiteral("css"));
    QVERIFY(manager.prepareDocument(path));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsReferences(path), 60000);

    QSignalSpy spy(&manager, &LspManager::references);
    // Позиция — на самом .cls в объявлении; координаты менеджера — с нуля.
    manager.requestReferences(path, 0, 1);
    QVERIFY2(spy.wait(60000), "css-сервер не ответил на references за минуту");

    const QVariantList locations = spy.last().at(3).toList();
    QStringList places;
    for (const QVariant &value : locations) {
        const QVariantMap location = value.toMap();
        places << QStringLiteral("%1:%2").arg(
            QFileInfo(location.value(QStringLiteral("path")).toString()).fileName(),
            QString::number(location.value(QStringLiteral("line")).toInt() + 1));
    }
    const QString seen = places.join(QLatin1Char(','));
    qInfo("[INFO] LSP live=css references=%d: %s", int(places.size()), qPrintable(seen));
    // Объявление в первой строке и использование во второй — оба в одном файле.
    QVERIFY2(places.contains(QStringLiteral("a.css:1")), qPrintable(seen));
    QVERIFY2(places.contains(QStringLiteral("a.css:2")), qPrintable(seen));

    manager.stopAll();
    qunsetenv("CHUI_LSP_CSS");
    qunsetenv("CHUI_LSP_INI");
}

// css объявляет codeActionProvider, но правки отдаёт не всегда и не CodeAction
// с edit, а Command: на неизвестное свойство (`a { colr: red; }`) приходят три
// «Rename to 'color' / 'clear' / 'clip'» с `command: "_css.applyCodeAction"` и
// аргументами [uri, версия, TextEdit[]], а на пустое значение (`color: ;`) —
// пустой список (снято зондом, там же проверены пять видов ошибок). Команда
// эта клиентская: executeCommandProvider сервер не объявляет и на
// workspace/executeCommand отвечает -32601 Unhandled method, поэтому применить
// действие можно только правками из аргументов (codeActionArgumentsEdit в
// LspClient.cpp). Здесь проверяется весь путь панели «Проблемы»: список
// действий → применение → запись правки в файл.
void TestLsp::liveCssCodeAction()
{
    const QString reason = liveLangServerSkipReason(QStringLiteral("vscode-css-language-server"));
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    QTemporaryDir project;
    QVERIFY(project.isValid());
    // Неизвестное свойство — единственная из проверенных ошибок css, на которую
    // сервер отвечает правками.
    const QString broken = QStringLiteral("a { colr: red; }\n");
    const QString path = writeFile(project, QStringLiteral("a.css"), broken.toUtf8());
    QVERIFY(!path.isEmpty());

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    useTempLspSettings(lspDir);
    qunsetenv("CHUI_LSP_STUB");
    qputenv("CHUI_LSP_CSS", (lspLiveProgram(QStringLiteral("vscode-css-language-server")) +
                             QStringLiteral(" --stdio"))
                                .toUtf8());

    LspManager manager;
    manager.setProjectRoot(project.path());
    QCOMPARE(manager.languageForPath(path), QStringLiteral("css"));
    QVariantList brokenDiagnostics;
    connect(&manager, &LspManager::diagnostics, &manager,
            [&brokenDiagnostics, &path](const QString &changed, const QVariantList &items) {
                if (changed == path)
                    brokenDiagnostics = items;
            });
    QVERIFY(manager.prepareDocument(path));
    QTRY_VERIFY_WITH_TIMEOUT(!brokenDiagnostics.isEmpty(), 60000);
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsCodeActions(path), 60000);

    // Тот же контекст, что строит DiagnosticsModel::codeActionContext: сервер
    // правки даёт только когда в контексте есть диагностика с code.
    QVariantList context;
    for (const QVariant &value : std::as_const(brokenDiagnostics)) {
        const QVariantMap item = value.toMap();
        context.append(QVariantMap{
            {QStringLiteral("range"),
             QVariantMap{
                 {QStringLiteral("start"),
                  QVariantMap{{QStringLiteral("line"), item.value(QStringLiteral("line"))},
                              {QStringLiteral("character"),
                               item.value(QStringLiteral("character"))}}},
                 {QStringLiteral("end"),
                  QVariantMap{{QStringLiteral("line"), item.value(QStringLiteral("endLine"))},
                              {QStringLiteral("character"),
                               item.value(QStringLiteral("endCharacter"))}}}}},
            {QStringLiteral("severity"), item.value(QStringLiteral("severity"))},
            {QStringLiteral("message"), item.value(QStringLiteral("message"))},
            {QStringLiteral("code"), item.value(QStringLiteral("code"))},
            {QStringLiteral("source"), item.value(QStringLiteral("source"))},
        });
    }
    QVERIFY(!context.isEmpty());

    QSignalSpy spy(&manager, &LspManager::codeActions);
    // Позиция — на самом имени свойства «colr» (строка 1 с 1, колонка 6).
    manager.requestCodeActions(path, 0, 5, context);
    QVERIFY2(spy.wait(60000), "css-сервер не ответил на codeAction за минуту");
    const QVariantList actions = spy.last().at(3).toList();
    QStringList seen;
    for (const QVariant &value : actions) {
        const QVariantMap action = value.toMap();
        seen << QStringLiteral("%1 [%2] edit=%3 cmd=%4")
                    .arg(action.value(QStringLiteral("title")).toString(),
                         action.value(QStringLiteral("kind")).toString(),
                         action.value(QStringLiteral("hasEdit")).toBool() ? QStringLiteral("да")
                                                                         : QStringLiteral("нет"),
                         action.value(QStringLiteral("command")).toString());
    }
    qInfo("[INFO] LSP live=css codeActions=%d: %s", int(actions.size()),
          qPrintable(seen.join(QStringLiteral(" | "))));
    QVERIFY2(!actions.isEmpty(), "css-сервер не предложил правок на неизвестное свойство");
    // Правок в edit нет ни у одного действия: только команда с аргументами.
    const QVariantMap first = actions.first().toMap();
    QVERIFY2(!first.value(QStringLiteral("hasEdit")).toBool(),
             qPrintable(seen.join(QStringLiteral(" | "))));
    QCOMPARE(first.value(QStringLiteral("command")).toString(),
             QStringLiteral("_css.applyCodeAction"));

    // Применение: правка обязана прийти из аргументов команды, а не от сервера
    // (executeCommand он не умеет).
    QSignalSpy editSpy(&manager, &LspManager::codeActionEdit);
    manager.requestApplyCodeAction(path, 0, 5, 1);
    // Ответ на такую команду приходит сразу же, внутри вызова: спрашивать сервер
    // не о чем. Поэтому wait() (он ждёт следующего сигнала) здесь был бы ложным
    // провалом — проверяем, что сигнал уже есть.
    QVERIFY2(editSpy.count() >= 1 || editSpy.wait(60000),
             "применение действия не вернулось за минуту");
    const QVariantMap edit = editSpy.last().at(3).toMap();
    QVERIFY2(edit.value(QStringLiteral("available")).toBool(),
             qPrintable(edit.value(QStringLiteral("message")).toString()));
    // Тот же путь записи, что у панели «Проблемы» (ApplicationController).
    FileTools::Context tools{project.path(), QStringLiteral("full"), {}};
    const FileTools::Result result =
        FileTools::applyServerEdits(tools, edit.value(QStringLiteral("files")).toList());
    QVERIFY2(result.ok, qPrintable(result.output));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()), QStringLiteral("a { color: red; }\n"));
    file.close();

    manager.stopAll();
    qunsetenv("CHUI_LSP_CSS");
    qunsetenv("CHUI_LSP_INI");
}

// html объявляет references (refs=1 в логе), но ищет он только по css-части:
// внутри <style> на `.cls` находит и объявление, и использование, а на
// class="cls" в разметке отвечает пустым списком — связку «атрибут ↔ селектор»
// сервер не делает (снято зондом). Факт держит тест: начнёт связывать — он
// скажет, и пункт в TASKS.md закроется сам.
void TestLsp::liveHtmlReferences()
{
    const QString reason = liveLangServerSkipReason(QStringLiteral("vscode-html-language-server"));
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    QTemporaryDir project;
    QVERIFY(project.isValid());
    // Класс .cls объявлен в первом правиле встроенного css и использован во
    // втором; в разметке тот же класс стоит у <div>.
    const QString html = QStringLiteral("<style>.cls { color: red; }\n"
                                        "div.cls { color: blue; }</style>\n"
                                        "<div class=\"cls\">x</div>\n");
    const QString path = writeFile(project, QStringLiteral("a.html"), html.toUtf8());
    QVERIFY(!path.isEmpty());

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    useTempLspSettings(lspDir);
    qunsetenv("CHUI_LSP_STUB");
    qputenv("CHUI_LSP_HTML", (lspLiveProgram(QStringLiteral("vscode-html-language-server")) +
                              QStringLiteral(" --stdio"))
                                 .toUtf8());

    LspManager manager;
    manager.setProjectRoot(project.path());
    QCOMPARE(manager.languageForPath(path), QStringLiteral("html"));
    QVERIFY(manager.prepareDocument(path));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsReferences(path), 60000);

    QSignalSpy spy(&manager, &LspManager::references);
    // Позиция — на .cls в первом правиле (строка 1 с 1, колонка 9); координаты
    // менеджера — с нуля.
    manager.requestReferences(path, 0, 8);
    QVERIFY2(spy.wait(60000), "html-сервер не ответил на references за минуту");
    const QVariantList locations = spy.last().at(3).toList();
    QStringList places;
    for (const QVariant &value : locations) {
        const QVariantMap location = value.toMap();
        places << QStringLiteral("%1:%2").arg(
            QFileInfo(location.value(QStringLiteral("path")).toString()).fileName(),
            QString::number(location.value(QStringLiteral("line")).toInt() + 1));
    }
    const QString seen = places.join(QLatin1Char(','));
    qInfo("[INFO] LSP live=html references=%d: %s", int(places.size()), qPrintable(seen));
    QCOMPARE(places.size(), 2);
    QVERIFY2(places.contains(QStringLiteral("a.html:1")), qPrintable(seen));
    QVERIFY2(places.contains(QStringLiteral("a.html:2")), qPrintable(seen));

    // Тот же класс в разметке: пустой список — ответ сервера, а не промах
    // клиента (позиция внутри значения class).
    const int before = spy.count();
    manager.requestReferences(path, 2, 14);
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() > before, 60000);
    QVERIFY2(spy.last().at(3).toList().isEmpty(),
             "html-сервер связал class в разметке с селектором: пункт в TASKS.md пора снять");

    manager.stopAll();
    qunsetenv("CHUI_LSP_HTML");
    qunsetenv("CHUI_LSP_INI");
}

// json объявляет TextDocumentSyncKind.Incremental, и клиент шлёт диапазоны
// правок, но проверяла это только заглушка (incrementalChangeSentAsRanges).
// Здесь дельта уходит настоящему серверу и он по ней пересчитывает документ:
// запятая, вставленная диапазоном, даёт ошибку на третьей строке, а снятая
// обратным диапазоном — пустой список. Полная замена текста такого различия не
// показала бы: обе диагностики пришли бы и от неё.
void TestLsp::liveJsonIncrementalChanges()
{
    const QString reason = liveJsonSkipReason();
    if (!reason.isEmpty())
        QSKIP(qPrintable(reason));

    QTemporaryDir project;
    QVERIFY(project.isValid());
    const QString source = QStringLiteral("{\n  \"a\": 1\n}\n");
    const QString path = writeFile(project, QStringLiteral("a.json"), source.toUtf8());
    QVERIFY(!path.isEmpty());

    LspClient client;
    LspClient::ServerConfig config;
    config.program = jsonLiveProgram();
    config.arguments = QStringList{QStringLiteral("--stdio")};
    config.languageId = QStringLiteral("json");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy pullSpy(&client, &LspClient::pullDiagnostics);
    QVERIFY2(client.start(config, project.path()), qPrintable(client.statusText()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 60000);
    QVERIFY2(client.supportsPullDiagnostics(), "сервер не объявил diagnosticProvider");

    client.openDocument(path, source);
    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(pullSpy.count() >= 1, 60000);
    QVERIFY2(pullSpy.last().at(1).toList().isEmpty(), "валидный json дал диагностику");

    // Дельта: «1» → «1,». Позиции — смещения в текущем тексте документа.
    const int counted = source.indexOf(QLatin1Char('1'));
    QVERIFY(counted > 0);
    client.changeDocument(path, QVector<LspClient::TextChange>{
                                     LspClient::TextChange{counted, 1, QStringLiteral("1,")}});
    int before = pullSpy.count();
    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(pullSpy.count() > before, 60000);
    const QVariantList broken = pullSpy.last().at(1).toList();
    QStringList messages;
    for (const QVariant &value : broken)
        messages << value.toMap().value(QStringLiteral("message")).toString();
    qInfo("[INFO] LSP live=json incremental diagnostics=%d: %s", int(broken.size()),
          qPrintable(messages.join(QStringLiteral(" | "))));
    QVERIFY2(!broken.isEmpty(), "сервер не увидел запятую из диапазона правок");
    // Вторая строка (1 с нуля) — та, где встала запятая: текст после дельты
    // «{\n  "a": 1,\n}\n». Не применилась бы дельта — диагностики не было бы.
    QCOMPARE(broken.first().toMap().value(QStringLiteral("line")).toInt(), 1);

    // Обратная дельта убирает запятую — сервер обязан увидеть и это.
    client.changeDocument(path, QVector<LspClient::TextChange>{
                                     LspClient::TextChange{counted + 1, 1, QString()}});
    before = pullSpy.count();
    client.requestDiagnostics(path);
    QTRY_VERIFY_WITH_TIMEOUT(pullSpy.count() > before, 60000);
    const QVariantList after = pullSpy.last().at(1).toList();
    QStringList afterMessages;
    for (const QVariant &value : after)
        afterMessages << value.toMap().value(QStringLiteral("message")).toString();
    qInfo("[INFO] LSP live=json incremental after reverse=%d: %s", int(after.size()),
          qPrintable(afterMessages.join(QStringLiteral(" | "))));
    QVERIFY2(after.isEmpty(), qPrintable(afterMessages.join(QStringLiteral(" | "))));

    client.stop();
}

// Настройки серверов: реестр языков и файл lsp.ini — без процессов и сети.
class TestLspSettings : public QObject
{
    Q_OBJECT

private slots:
    void registryCoversLanguages();
    void roundTripKeepsValues();
    void programAvailability();
    void versionedCandidatesResolve();
    void localNodeProgramFound();
    void typeScriptPackageCheck();
    void installHints();
    void initializationHints();
};

void TestLspSettings::registryCoversLanguages()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    useTempLspSettings(dir);

    const QVector<LspLanguageDefaults> &languages = lspDefaultLanguages();
    // Реестр: C/C++, QML, Python, четыре JS/TS-диалекта, JSON, CSS и HTML —
    // диалект это languageId протокола, сервер у всех четырёх один.
    QCOMPARE(languages.size(), 10);
    QCOMPARE(lspLanguageForPath(QStringLiteral("a.cpp")), QStringLiteral("cpp"));
    QCOMPARE(lspLanguageForPath(QStringLiteral("Main.qml")), QStringLiteral("qml"));
    QCOMPARE(lspLanguageForPath(QStringLiteral("tool.py")), QStringLiteral("python"));
    // JS/TS: JSX и TSX — отдельные languageId: с чужим tsserver ругается на
    // разметку.
    QCOMPARE(lspLanguageForPath(QStringLiteral("app.js")), QStringLiteral("javascript"));
    QCOMPARE(lspLanguageForPath(QStringLiteral("app.cjs")), QStringLiteral("javascript"));
    QCOMPARE(lspLanguageForPath(QStringLiteral("view.ts")), QStringLiteral("typescript"));
    QCOMPARE(lspLanguageForPath(QStringLiteral("view.jsx")), QStringLiteral("javascriptreact"));
    QCOMPARE(lspLanguageForPath(QStringLiteral("view.tsx")), QStringLiteral("typescriptreact"));
    // JSON — ради pull-диагностики: сервер объявляет diagnosticProvider
    // (единственный такой в среде), и запись в реестре делает его языком
    // редактора, а не гостем теста.
    QCOMPARE(lspLanguageForPath(QStringLiteral("a.json")), QStringLiteral("json"));
    QCOMPARE(lspLanguageForPath(QStringLiteral("settings.jsonc")), QStringLiteral("json"));
    // CSS и HTML — из того же пакета, что и json: второй и третий сервер с
    // pull-диагностикой (TestLsp::liveCssPullDiagnostics,
    // liveHtmlPullDiagnostics). .htm — тот же html.
    QCOMPARE(lspLanguageForPath(QStringLiteral("style.css")), QStringLiteral("css"));
    QCOMPARE(lspLanguageForPath(QStringLiteral("index.html")), QStringLiteral("html"));
    QCOMPARE(lspLanguageForPath(QStringLiteral("old.htm")), QStringLiteral("html"));
    // Языков без сервера в реестре нет: расширение не получает язык.
    QCOMPARE(lspLanguageForPath(QStringLiteral("main.rs")), QString());
    QCOMPARE(lspLanguageForPath(QStringLiteral("notes.md")), QString());
    QCOMPARE(lspDefaultLanguages().value(4).programs.value(0),
             QStringLiteral("typescript-language-server"));

    // Без файла настроек — по записи на язык, с подставленными значениями:
    // лист показывает полную картину, а не пустые поля.
    const LspSettings settings = LspSettings::load();
    QCOMPARE(settings.servers.size(), languages.size());
    for (const LspServerSettings &server : settings.servers) {
        QVERIFY(!server.language.isEmpty());
        QVERIFY(server.enabled);
    }
    qunsetenv("CHUI_LSP_INI");
}

void TestLspSettings::roundTripKeepsValues()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    useTempLspSettings(dir);

    LspSettings settings = LspSettings::load();
    for (LspServerSettings &server : settings.servers) {
        if (server.language != QLatin1String("qml"))
            continue;
        server.enabled = false;
        // Путь с пробелами и кириллицей: проверяется и запись UTF-8 в ini.
        server.program = QStringLiteral("/opt/свой сервер/qmlls");
        server.arguments = {QStringLiteral("--no-cmake-calls"), QStringLiteral("--build dir")};
        server.initializationOptions = QStringLiteral("{\"qml\":{\"extendedCompletion\":true}}");
        server.root = QStringLiteral("/tmp/root");
    }
    QString error;
    QVERIFY2(settings.save(&error), qPrintable(error));

    const LspSettings loaded = LspSettings::load();
    const LspServerSettings *qml = loaded.serverFor(QStringLiteral("qml"));
    QVERIFY(qml);
    QVERIFY(!qml->enabled);
    QCOMPARE(qml->program, QStringLiteral("/opt/свой сервер/qmlls"));
    QCOMPARE(qml->arguments,
             QStringList({QStringLiteral("--no-cmake-calls"), QStringLiteral("--build dir")}));
    QCOMPARE(qml->initializationOptions, QStringLiteral("{\"qml\":{\"extendedCompletion\":true}}"));
    QCOMPARE(qml->root, QStringLiteral("/tmp/root"));

    // Остальные языки файл не трогал — они остались из реестра.
    const LspServerSettings *cpp = loaded.serverFor(QStringLiteral("cpp"));
    QVERIFY(cpp);
    QVERIFY(cpp->enabled);
    QCOMPARE(cpp->program, QStringLiteral("clangd"));
    qunsetenv("CHUI_LSP_INI");
}

void TestLspSettings::versionedCandidatesResolve()
{
    // Пакет из дистрибутива ставит только clangd-18 — без симлинка clangd.
    const LspLanguageDefaults &cpp = lspDefaultLanguages().value(0);
    QCOMPARE(cpp.language, QStringLiteral("cpp"));
    QCOMPARE(cpp.programs.value(0), QStringLiteral("clangd"));
    QVERIFY(cpp.programs.contains(QStringLiteral("clangd-18")));

    // «Как в реестре» (пусто или подставленный load() первый кандидат) —
    // пробуются все; своё значение — ровно оно, без тихой подмены.
    LspServerSettings server;
    server.language = QStringLiteral("cpp");
    QCOMPARE(lspProgramCandidates(server), cpp.programs);
    server.program = QStringLiteral("clangd");
    QCOMPARE(lspProgramCandidates(server), cpp.programs);
    server.program = QStringLiteral("/opt/сборка/clangd");
    QCOMPARE(lspProgramCandidates(server), QStringList{QStringLiteral("/opt/сборка/clangd")});

    // Язык вне реестра своих кандидатов не имеет — одна программа как есть.
    server.language = QStringLiteral("zig");
    QCOMPARE(lspProgramCandidates(server).size(), 1);
    server.program.clear();
    QVERIFY(lspProgramCandidates(server).isEmpty());
}

void TestLspSettings::programAvailability()
{
    QVERIFY(!lspProgramAvailable(QString()));
    QVERIFY(!lspProgramAvailable(QStringLiteral("/nonexistent/clangd")));
    QVERIFY(lspProgramAvailable(QCoreApplication::applicationFilePath()));
    // Каталог — не программа, даже если в него можно войти.
    QVERIFY(!lspProgramAvailable(QDir::tempPath()));
#if defined(Q_OS_UNIX)
    // Имя без пути ищется в PATH — так же, как его ищет менеджер.
    QVERIFY(lspProgramAvailable(QStringLiteral("sh")));
#endif
}

void TestLspSettings::localNodeProgramFound()
{
    // Обычная установка JS/TS: `npm i -D typescript-language-server` кладёт
    // сервер в node_modules/.bin проекта, а в PATH его нет — без поиска по
    // корню лист настроек и менеджер говорили бы «не найден».
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString bin = dir.filePath(QStringLiteral("node_modules/.bin"));
    QVERIFY(QDir().mkpath(bin));
    const QString fake = bin + QStringLiteral("/chui-fake-lsp");
    QFile script(fake);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write("#!/bin/sh\n");
    script.close();
    QVERIFY(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

    // Имя есть только в корне проекта — найдено там.
    QVERIFY(lspProgramAvailable(QStringLiteral("chui-fake-lsp"), dir.path()));
    QCOMPARE(lspResolveProgram(QStringLiteral("chui-fake-lsp"), dir.path()), fake);
    // Без корня и без PATH — не найдено: чужие каталоги не просматриваются.
    QVERIFY(!lspProgramAvailable(QStringLiteral("chui-fake-lsp")));
    QVERIFY(lspResolveProgram(QStringLiteral("chui-fake-lsp")).isEmpty());
    QVERIFY(lspResolveProgram(QStringLiteral("chui-fake-lsp"), dir.filePath(QStringLiteral("нет")))
                .isEmpty());
    // Своё значение с путём — это выбор человека, по каталогам не ищем.
    QCOMPARE(lspResolveProgram(fake, dir.path()), fake);
    QVERIFY(lspResolveProgram(QStringLiteral("/nonexistent/chui-fake-lsp"), dir.path()).isEmpty());
}

void TestLspSettings::typeScriptPackageCheck()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!lspTypeScriptInstalled(dir.path()));
    QVERIFY(!lspTypeScriptInstalled(QString()));
    // Пустой каталог пакета — не установка: сервер упадёт на require tsserver.
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("node_modules/typescript"))));
    QVERIFY(!lspTypeScriptInstalled(dir.path()));
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("node_modules/typescript/lib"))));
    QFile tsserver(dir.filePath(QStringLiteral("node_modules/typescript/lib/tsserver.js")));
    QVERIFY(tsserver.open(QIODevice::WriteOnly));
    tsserver.close();
    QVERIFY(lspTypeScriptInstalled(dir.path()));
}

void TestLspSettings::installHints()
{
    // Подсказка — только там, где сервер ставится пакетным менеджером языка:
    // у clangd и qmlls её нет (они приходят с дистрибутивом и Qt).
    // typescript@5, а не просто typescript: живём проверено, что npm сегодня
    // ставит TypeScript 7 без lib/tsserver.js, и сервер не стартует.
    const QString npm = QStringLiteral("npm i -D typescript@5 typescript-language-server");
    for (const QString &language :
         {QStringLiteral("javascript"), QStringLiteral("javascriptreact"),
          QStringLiteral("typescript"), QStringLiteral("typescriptreact")})
        QCOMPARE(lspInstallHint(language), npm);
    QCOMPARE(lspInstallHint(QStringLiteral("python")),
             QStringLiteral("pip install python-lsp-server"));
    // json, css и html — один пакет vscode-langservers-extracted, команда одна.
    for (const QString &language :
         {QStringLiteral("json"), QStringLiteral("css"), QStringLiteral("html")})
        QCOMPARE(lspInstallHint(language), QStringLiteral("npm i -D vscode-langservers-extracted"));
    QVERIFY(lspInstallHint(QStringLiteral("cpp")).isEmpty());
    QVERIFY(lspInstallHint(QStringLiteral("qml")).isEmpty());
    QVERIFY(lspInstallHint(QString()).isEmpty());
}

void TestLspSettings::initializationHints()
{
    // Подсказка initializationOptions — там, где без неё сервер молчит:
    // у typescript-language-server 6.1 inlayHint без preferences отдаёт
    // пустой список (проверено живьём, TASKS.md). Строка обязана быть
    // объектом JSON, иначе лист настроек закрыл бы сохранение.
    const QString prefs = lspInitializationHint(QStringLiteral("typescript"));
    QVERIFY(!prefs.isEmpty());
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(prefs.toUtf8(), &parseError);
    QCOMPARE(parseError.error, QJsonParseError::NoError);
    QVERIFY(doc.isObject());
    const QJsonObject preferences = doc.object().value(QStringLiteral("preferences")).toObject();
    QCOMPARE(preferences.value(QStringLiteral("includeInlayParameterNameHints")).toString(),
             QStringLiteral("all"));
    QVERIFY(preferences.value(QStringLiteral("includeInlayVariableTypeHints")).toBool());
    // У всех четырёх JS/TS-диалектов сервер один, значит и строка одна.
    for (const QString &language : {QStringLiteral("javascript"), QStringLiteral("javascriptreact"),
                                    QStringLiteral("typescriptreact")})
        QCOMPARE(lspInitializationHint(language), prefs);
    // clangd и pylsp настраиваются своими файлами — JSON им не выдумываем.
    QVERIFY(lspInitializationHint(QStringLiteral("cpp")).isEmpty());
    QVERIFY(lspInitializationHint(QStringLiteral("qml")).isEmpty());
    QVERIFY(lspInitializationHint(QStringLiteral("python")).isEmpty());
    QVERIFY(lspInitializationHint(QString()).isEmpty());
}

namespace {
QColor colorAt(const QTextBlock &block, int position)
{
    const QVector<QTextLayout::FormatRange> formats = block.layout()->formats();
    QColor color;
    for (const QTextLayout::FormatRange &range : formats) {
        if (range.start <= position && position < range.start + range.length)
            color = range.format.foreground().color();
    }
    return color;
}
} // namespace

// Базовый слой без AST: слова классифицирует словарь в CppHighlighter, а не
// десятки правил-регексов на строку. Тест держит то, что видно человеку:
// цвета ключевого слова, типа, вызова, числа и неприкосновенность литералов.
class TestRuleHighlight : public QObject
{
    Q_OBJECT

private slots:
    void wordsAndNumbersByOnePass();
    void keywordBeatsCallForm();
    void literalsAndCommentsStayUntouched();
};

void TestRuleHighlight::wordsAndNumbersByOnePass()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int f(int a) { return 42; }\n"));
    CppHighlighter highlighter(&document);
    // Текст появился раньше хайлайтера: первый проход надо попросить явно.
    highlighter.rehighlight();
    const QTextBlock block = document.firstBlock();

    QCOMPARE(colorAt(block, 0).name(), QStringLiteral("#569cd6")); // int — ключевое слово
    QCOMPARE(colorAt(block, 4).name(), QStringLiteral("#dcdcaa"));  // f( — вызов
    QCOMPARE(colorAt(block, 22).name(), QStringLiteral("#b5cea8")); // 42 — число
}

void TestRuleHighlight::keywordBeatsCallForm()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("if (x) { }\n"));
    CppHighlighter highlighter(&document);
    highlighter.rehighlight();
    // «if (» — всё-таки ключевое слово: словарь важнее формы вызова.
    QCOMPARE(colorAt(document.firstBlock(), 0).name(), QStringLiteral("#569cd6"));
}

void TestRuleHighlight::literalsAndCommentsStayUntouched()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("a = \"int f(x)\"; // int g(1)\n"));
    CppHighlighter highlighter(&document);
    highlighter.rehighlight();
    const QTextBlock block = document.firstBlock();
    // Внутри строки и комментария правило не работает: цвет — литерала/комментария.
    QCOMPARE(colorAt(block, 5).name(), QStringLiteral("#ce9178"));
    QCOMPARE(colorAt(block, 16).name(), QStringLiteral("#6a9955"));
    QCOMPARE(colorAt(block, 21).name(), QStringLiteral("#6a9955"));
}

// Семантические токены сервера ложатся поверх подсветки по регуляркам:
// проверяется цвет конкретного диапазона в QTextLayout, то есть то, что
// реально увидит человек в редакторе.
class TestSemanticHighlight : public QObject
{
    Q_OBJECT

private slots:
    void tokensOverrideRules();
    void clearRestoresRules();
};

void TestSemanticHighlight::tokensOverrideRules()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int value = 1;\n"));
    CppHighlighter highlighter(&document);

    // «int» красит правило-ключевое слово, а сервер говорит «type» — цвет
    // сервера должен победить именно в этом диапазоне.
    QVector<CppHighlighter::SemanticToken> tokens;
    tokens.append({0, 0, 3, QStringLiteral("type")});
    highlighter.setSemanticTokens(tokens);
    QVERIFY(highlighter.hasSemanticTokens());
    QCOMPARE(colorAt(document.firstBlock(), 0).name(), QStringLiteral("#4ec9b0"));

    // Токен вне диапазона правил: «value» ничем не была покрашена, теперь есть.
    tokens.append({0, 4, 5, QStringLiteral("variable")});
    highlighter.setSemanticTokens(tokens);
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#9cdcfe"));
}

void TestSemanticHighlight::clearRestoresRules()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int value = 1;\n"));
    CppHighlighter highlighter(&document);
    QVector<CppHighlighter::SemanticToken> tokens;
    tokens.append({0, 0, 3, QStringLiteral("type")});
    highlighter.setSemanticTokens(tokens);
    QCOMPARE(colorAt(document.firstBlock(), 0).name(), QStringLiteral("#4ec9b0"));

    // Сервер замолчал (документ закрыли/переключили) — возвращается правило.
    highlighter.clearSemanticTokens();
    QVERIFY(!highlighter.hasSemanticTokens());
    QCOMPARE(colorAt(document.firstBlock(), 0).name(), QStringLiteral("#569cd6"));
}

// Волнистые подчёркивания диагностики живут в форматах блока: цвет букв —
// от подсветки, подчёркивание — от сервера. Проверяем именно слияние, потому
// что рисует его QTextEdit уже по формату (как и цвет в тесте выше).
class TestDiagnosticUnderline : public QObject
{
    Q_OBJECT

private slots:
    void waveOnRangeKeepsForeground();
    void multilineSpanCoversWholeLines();
    void emptySpanMarksNeighbour();
    void clearRemovesWave();
};

namespace {
// Слияние всех FormatRange, накрывающих позицию, — ровно то, что делает
// QTextLayout при отрисовке (формат диагностики идёт последним).
QTextCharFormat mergedFormatAt(const QTextBlock &block, int position)
{
    QTextCharFormat format;
    const QVector<QTextLayout::FormatRange> formats = block.layout()->formats();
    for (const QTextLayout::FormatRange &range : formats) {
        if (range.start <= position && position < range.start + range.length)
            format.merge(range.format);
    }
    return format;
}
} // namespace

void TestDiagnosticUnderline::waveOnRangeKeepsForeground()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int value = 1;\n"));
    CppHighlighter highlighter(&document);

    QVector<CppHighlighter::DiagnosticSpan> spans;
    spans.append({0, 0, 0, 3, 1});
    highlighter.setDiagnostics(spans);
    QVERIFY(highlighter.hasDiagnostics());

    const QTextBlock block = document.firstBlock();
    const QTextCharFormat marked = mergedFormatAt(block, 0);
    QCOMPARE(marked.underlineStyle(), QTextCharFormat::WaveUnderline);
    QCOMPARE(marked.underlineColor().name(), QStringLiteral("#f14c4c"));
    // Волна не затирает цвет слова от подсветки синтаксиса.
    QCOMPARE(marked.foreground().color().name(), QStringLiteral("#569cd6"));
    // За пределом диапазона волны нет.
    QCOMPARE(mergedFormatAt(block, 4).underlineStyle(), QTextCharFormat::NoUnderline);
}

void TestDiagnosticUnderline::multilineSpanCoversWholeLines()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int a = 1;\nint b = 2;\nint c = 3;\n"));
    CppHighlighter highlighter(&document);

    // Предупреждение с середины первой строки до третьей строки.
    highlighter.setDiagnostics({{0, 5, 2, 3, 2}});

    QTextBlock block = document.firstBlock();
    QCOMPARE(mergedFormatAt(block, 4).underlineStyle(), QTextCharFormat::NoUnderline);
    QCOMPARE(mergedFormatAt(block, 5).underlineColor().name(), QStringLiteral("#cca700"));

    // Средняя строка накрыта целиком — от нулевой колонки.
    block = block.next();
    QCOMPARE(mergedFormatAt(block, 0).underlineStyle(), QTextCharFormat::WaveUnderline);
    QCOMPARE(mergedFormatAt(block, block.length() - 2).underlineStyle(),
             QTextCharFormat::WaveUnderline);

    // Третья — только до присланной колонки.
    block = block.next();
    QCOMPARE(mergedFormatAt(block, 2).underlineStyle(), QTextCharFormat::WaveUnderline);
    QCOMPARE(mergedFormatAt(block, 3).underlineStyle(), QTextCharFormat::NoUnderline);
}

void TestDiagnosticUnderline::emptySpanMarksNeighbour()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int value = 1;\n"));
    CppHighlighter highlighter(&document);

    // Сервер указал точку (start == end): подчёркиваем соседний символ,
    // иначе такая ошибка была бы невидимой.
    highlighter.setDiagnostics({{0, 5, 0, 5, 1}});
    const QTextBlock block = document.firstBlock();
    QCOMPARE(mergedFormatAt(block, 5).underlineStyle(), QTextCharFormat::WaveUnderline);
}

void TestDiagnosticUnderline::clearRemovesWave()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int value = 1;\n"));
    CppHighlighter highlighter(&document);
    highlighter.setDiagnostics({{0, 0, 0, 3, 1}});
    QCOMPARE(mergedFormatAt(document.firstBlock(), 0).underlineStyle(),
             QTextCharFormat::WaveUnderline);

    // Файл стал чистым (пустой publishDiagnostics) — волны снимаются.
    highlighter.clearDiagnostics();
    QVERIFY(!highlighter.hasDiagnostics());
    QCOMPARE(mergedFormatAt(document.firstBlock(), 0).underlineStyle(),
             QTextCharFormat::NoUnderline);
}

// Подсветка по дереву разбора: роли слов проверяются на настоящем разборе,
// формат — по QTextLayout, как и у остальных слоёв.
class TestAstHighlight : public QObject
{
    Q_OBJECT

private slots:
    void cppRoles();
    void multilineCommentPerLine();
    void unicodeColumns();
    void astColorsIdentifiers();
    void astClearsToRules();
    void semanticWinsOverAst();
    void pythonRoles();
    void typescriptRoles();
    void documentReparsesOnEdit();
    void incrementalParseMatchesFull();
    void unclosedCommentRepaintsTail();
    void editAtEndReusesTokens();
};

namespace {
// Совпадают ли два разбора: у Ast::Token нет operator==, а печатать
// QVector<Token> в отчёте нечего — важнее номера строк и колонок.
bool sameTokens(const QVector<Ast::Token> &left, const QVector<Ast::Token> &right)
{
    if (left.size() != right.size())
        return false;
    for (int i = 0; i < left.size(); ++i) {
        if (left.at(i).line != right.at(i).line || left.at(i).character != right.at(i).character ||
            left.at(i).length != right.at(i).length || left.at(i).kind != right.at(i).kind)
            return false;
    }
    return true;
}

// Роль, накрывающая позицию (строка, колонка).
bool astKindAt(const QVector<Ast::Token> &tokens, int line, int character, Ast::Kind *kind)
{
    for (const Ast::Token &token : tokens) {
        if (token.line == line && token.character <= character &&
            character < token.character + token.length) {
            *kind = token.kind;
            return true;
        }
    }
    return false;
}

// QCOMPARE над enum class без QDebug-оператора печатает только номера:
// переводим роль в число, чтобы проверка вообще собралась.
int roleOf(Ast::Kind kind)
{
    return int(kind);
}
} // namespace

void TestAstHighlight::cppRoles()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: роли слов берутся из правил");

    const QString code = QStringLiteral("#include <vector>\n"
                                        "// int в комментарии\n"
                                        "struct Point { int x = 0; };\n"
                                        "int main() {\n"
                                        "    int total = 0;\n"
                                        "    return total + 42;\n"
                                        "}\n");
    const QVector<Ast::Token> tokens = Ast::tokens(QStringLiteral("cpp"), code);
    QVERIFY(!tokens.isEmpty());

    Ast::Kind kind = Ast::Kind::Comment;
    // Директива и системный заголовок — разные роли.
    QVERIFY(astKindAt(tokens, 0, 0, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Preprocessor));
    QVERIFY(astKindAt(tokens, 0, 9, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::String));
    // Слово в комментарии ключевым не становится.
    QVERIFY(astKindAt(tokens, 1, 3, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Comment));
    // Объявление: struct — ключевое, Point — тип, поле — свойство.
    QVERIFY(astKindAt(tokens, 2, 0, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
    QVERIFY(astKindAt(tokens, 2, 7, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Type));
    QVERIFY(astKindAt(tokens, 2, 15, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
    QVERIFY(astKindAt(tokens, 2, 19, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Property));
    QVERIFY(astKindAt(tokens, 2, 23, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Number));
    // Имя функции в определении — функция, а не переменная.
    QVERIFY(astKindAt(tokens, 3, 4, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Function));
    // Локальная переменная — переменная (правила такого не знали).
    QVERIFY(astKindAt(tokens, 4, 8, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Variable));
    QVERIFY(astKindAt(tokens, 5, 11, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Variable));
    QVERIFY(astKindAt(tokens, 5, 19, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Number));
}

void TestAstHighlight::multilineCommentPerLine()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: роли слов берутся из правил");

    // Блочный комментарий — один узел дерева, но формат живёт в пределах
    // блока, поэтому токенов должно быть по одному на строку.
    const QString code = QStringLiteral("/* первый\nвторой */\nint x = 1;\n");
    const QVector<Ast::Token> tokens = Ast::tokens(QStringLiteral("cpp"), code);

    Ast::Kind kind = Ast::Kind::Keyword;
    QVERIFY(astKindAt(tokens, 0, 3, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Comment));
    QVERIFY(astKindAt(tokens, 1, 2, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Comment));
    QVERIFY(astKindAt(tokens, 2, 0, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
}

void TestAstHighlight::unicodeColumns()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: роли слов берутся из правил");

    // Байты дерева и колонки UTF-16 в QTextDocument — разные вещи: после
    // строки с кириллицей колонки разъезжаются на длину её UTF-8.
    const QString code = QStringLiteral("const char *s = \"привет\"; int x = 1;\n");
    const QVector<Ast::Token> tokens = Ast::tokens(QStringLiteral("cpp"), code);

    Ast::Kind kind = Ast::Kind::Comment;
    QVERIFY(astKindAt(tokens, 0, 20, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::String));
    QVERIFY(astKindAt(tokens, 0, 26, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
    QVERIFY(astKindAt(tokens, 0, 30, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Variable));
}

void TestAstHighlight::astColorsIdentifiers()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: подсветка остаётся на правилах");

    const QString code = QStringLiteral("int value = 1;\n");
    QTextDocument document;
    document.setPlainText(code);
    CppHighlighter highlighter(&document);

    // Правила такое слово не знают: до AST «value» — обычный текст.
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#000000"));

    highlighter.setAstTokens(Ast::tokens(QStringLiteral("cpp"), code));
    QVERIFY(highlighter.astActive());
    QCOMPARE(colorAt(document.firstBlock(), 0).name(), QStringLiteral("#569cd6"));
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#9cdcfe"));
    QCOMPARE(colorAt(document.firstBlock(), 12).name(), QStringLiteral("#b5cea8"));
}

void TestAstHighlight::astClearsToRules()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: подсветка остаётся на правилах");

    const QString code = QStringLiteral("int value = 1;\n");
    QTextDocument document;
    document.setPlainText(code);
    CppHighlighter highlighter(&document);
    highlighter.setAstTokens(Ast::tokens(QStringLiteral("cpp"), code));
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#9cdcfe"));

    // Документ переименовали в формат без грамматики — возвращается правило.
    highlighter.clearAstTokens();
    QVERIFY(!highlighter.astActive());
    QCOMPARE(colorAt(document.firstBlock(), 0).name(), QStringLiteral("#569cd6"));
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#000000"));
}

void TestAstHighlight::semanticWinsOverAst()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: подсветка остаётся на правилах");

    const QString code = QStringLiteral("int value = 1;\n");
    QTextDocument document;
    document.setPlainText(code);
    CppHighlighter highlighter(&document);
    highlighter.setAstTokens(Ast::tokens(QStringLiteral("cpp"), code));
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#9cdcfe"));

    // Сервер знает больше дерева (переменная на самом деле функция) — его цвет
    // ложится поверх AST.
    highlighter.setSemanticTokens({{0, 4, 5, QStringLiteral("function")}});
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#dcdcaa"));
}

void TestAstHighlight::pythonRoles()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: роли слов берутся из правил");

    const QString code = QStringLiteral("def foo(a):\n    return 1\n");
    const QVector<Ast::Token> tokens = Ast::tokens(QStringLiteral("py"), code);
    QVERIFY(!tokens.isEmpty());

    Ast::Kind kind = Ast::Kind::Comment;
    QVERIFY(astKindAt(tokens, 0, 0, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
    QVERIFY(astKindAt(tokens, 0, 4, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Function));
    QVERIFY(astKindAt(tokens, 0, 8, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Variable));
    QVERIFY(astKindAt(tokens, 1, 4, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
    QVERIFY(astKindAt(tokens, 1, 11, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Number));
}

// TypeScript и TSX — свои грамматики: без них .ts в редакторе оставался бы
// на правилах-регексах, а .tsx (JSX) вообще не разбирался бы.
void TestAstHighlight::typescriptRoles()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: роли слов берутся из правил");

    const QString code = QStringLiteral("interface Point { x: number }\n"
                                        "const n: number = 1;\n"
                                        "// 1 в комментарии\n");
    const QVector<Ast::Token> tokens = Ast::tokens(QStringLiteral("ts"), code);
    QVERIFY(!tokens.isEmpty());

    Ast::Kind kind = Ast::Kind::Comment;
    // interface — ключевое слово, Point — тип.
    QVERIFY(astKindAt(tokens, 0, 0, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
    QVERIFY(astKindAt(tokens, 0, 10, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Type));
    // Поле интерфейса — свойство.
    QVERIFY(astKindAt(tokens, 0, 18, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Property));
    // Имя переменной и число в объявлении.
    QVERIFY(astKindAt(tokens, 1, 6, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Variable));
    QVERIFY(astKindAt(tokens, 1, 18, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Number));
    // Цифра в комментарии остаётся комментарием.
    QVERIFY(astKindAt(tokens, 2, 3, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Comment));

    // TSX: JSX-разметку понимает только tsx-грамматика — проверяем строку
    // атрибута (на plain-ts разборе здесь была бы ошибка и развал токенов).
    const QVector<Ast::Token> tsx = Ast::tokens(
        QStringLiteral("tsx"), QStringLiteral("const el = <div className=\"a\">text</div>;\n"));
    QVERIFY(!tsx.isEmpty());
    QVERIFY(astKindAt(tsx, 0, 26, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::String));
}

void TestAstHighlight::documentReparsesOnEdit()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: подсветка остаётся на правилах");

    QTemporaryDir dir;
    const QString path =
        writeFile(dir, QStringLiteral("sample.cpp"), QByteArray("int value = 1;\n"));
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QVERIFY(document.load(path));
    // Разбор идёт по паузе, а не в самом load: ждём срабатывания таймера.
    QTRY_VERIFY_WITH_TIMEOUT(document.highlighter()->astActive(), 2000);
    QCOMPARE(colorAt(document.textDocument()->firstBlock(), 4).name(), QStringLiteral("#9cdcfe"));

    // Текст пришёл извне (reload, ответ агента) — те же пауза и пересборка.
    document.setContents(QStringLiteral("int value = 1;\nlong more = 2;\n"));
    QTRY_VERIFY_WITH_TIMEOUT(colorAt(document.textDocument()->findBlockByNumber(1), 5).name() ==
                                 QStringLiteral("#9cdcfe"),
                             2000);
}

// Инкрементальный разбор: дерево пересобирается от прошлого, но роли, строки
// и колонки обязаны совпасть с полным разбором — иначе подсветка поехала бы
// тихо, без единой ошибки. Проверяются все виды правки сразу: вставка,
// удаление, замена, правка в самом начале, в середине слова и в хвосте.
void TestAstHighlight::incrementalParseMatchesFull()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: роли слов берутся из правил");

    const QString base = QStringLiteral("#include <QString>\n"
                                        "// комментарий с кириллицей\n"
                                        "int value = 1;\n"
                                        "void f() { int b = 2; }\n"
                                        "struct Point { int x; int y; };\n");
    const QVector<QString> edits{
        // вставка строки в середину
        QStringLiteral(
            "#include <QString>\n// комментарий с кириллицей\nQString s = \"привет\";\n"
            "int value = 1;\nvoid f() { int b = 2; }\nstruct Point { int x; int y; };\n"),
        // удаление строки
        QStringLiteral("#include <QString>\n// комментарий с кириллицей\nint value = 1;\n"
                       "struct Point { int x; int y; };\n"),
        // замена в самом начале (смещение 0)
        QStringLiteral("# import <QString>\n// комментарий с кириллицей\nint value = 1;\n"
                       "void f() { int b = 2; }\nstruct Point { int x; int y; };\n"),
        // правка внутри многобайтного слова: границы UTF-8 держат смещения
        QStringLiteral("#include <QString>\n// комментарии с кириллицей\nint value = 1;\n"
                       "void f() { int b = 2; }\nstruct Point { int x; int y; };\n"),
        // правка в хвосте
        QStringLiteral("#include <QString>\n// комментарий с кириллицей\nint value = 1;\n"
                       "void f() { int b = 2; }\nstruct Point { int x; int y; int z; };\n"),
        // слово в комментарии той же длины: текст поменялся, структура — нет
        QStringLiteral("#include <QString>\n// комментврий с кириллицей\nint value = 1;\n"
                       "void f() { int b = 2; }\nstruct Point { int x; int y; int z; };\n"),
        // незакрытая скобка в середине: дерево ниже правки уходит в ERROR
        QStringLiteral(
            "#include <QString>\n// комментврий с кириллицей\nint value = 1;\n"
            "void f() { int b = 2; }\nvoid g() {\nstruct Point { int x; int y; int z;\n"),
        // тот же текст — править нечего
        base,
    };

    Ast::Session session;
    QVERIFY(sameTokens(session.tokens(QStringLiteral("cpp"), base),
                       Ast::tokens(QStringLiteral("cpp"), base)));
    QString current = base;
    for (const QString &next : edits) {
        const QVector<Ast::Token> incremental = session.tokens(QStringLiteral("cpp"), next);
        const QVector<Ast::Token> full = Ast::tokens(QStringLiteral("cpp"), next);
        QCOMPARE(incremental.size(), full.size());
        for (int i = 0; i < full.size(); ++i) {
            QCOMPARE(incremental.at(i).line, full.at(i).line);
            QCOMPARE(incremental.at(i).character, full.at(i).character);
            QCOMPARE(incremental.at(i).length, full.at(i).length);
            QCOMPARE(roleOf(incremental.at(i).kind), roleOf(full.at(i).kind));
        }
        current = next;
    }

    // Смена языка (файл переименовали) начинает с нуля, а не тянет чужое
    // дерево: роли питона обязаны быть питоновскими.
    const QString py = QStringLiteral("def f(x):\n    return x + 1\n");
    QVERIFY(sameTokens(session.tokens(QStringLiteral("py"), py),
                       Ast::tokens(QStringLiteral("py"), py)));
    // И обратно на C++: после смены языка дерево собирается заново, роли
    // ключевых слов снова плюсовые, а не питоновские.
    Ast::Kind kind = Ast::Kind::Comment;
    QVERIFY(astKindAt(session.tokens(QStringLiteral("cpp"), current), 2, 0, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
}

// Структурная правка может поменять роли далеко за пределами своей строки:
// удалённый закрывающий «*/» делает комментарием весь хвост файла. Строки
// правки об этом ничего не знают — границы пересборки расширяет changed_ranges.
void TestAstHighlight::unclosedCommentRepaintsTail()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: ролей из дерева нет");

    Ast::Session session;
    const QString base = QStringLiteral("/* x\nint a = 1;\n*/\nint b = 2;\n");
    QVERIFY(sameTokens(session.tokens(QStringLiteral("cpp"), base),
                       Ast::tokens(QStringLiteral("cpp"), base)));

    // Правка — два символа в третьей строке, а четвёртая из кода стала текстом
    // комментария. Сверка с полным разбором и есть проверка.
    const QString edited = QStringLiteral("/* x\nint a = 1;\nint b = 2;\n");
    QVERIFY(sameTokens(session.tokens(QStringLiteral("cpp"), edited),
                       Ast::tokens(QStringLiteral("cpp"), edited)));
}

// Токены вне правки переезжают из прошлого разбора, а не собираются заново:
// на большом файле правка в хвосте должна стоить несравнимо дешевле полного
// разбора, иначе обход дерева так и остался бы платой за каждую правку.
// Роли при этом сверяются с полным разбором — выигрыш не в ущерб подсветке.
void TestAstHighlight::editAtEndReusesTokens()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: ролей из дерева нет");

    const int lines = 20000;
    QString base;
    base.reserve(lines * 28);
    for (int i = 0; i < lines; ++i)
        base += QStringLiteral("int value%1 = %1; // строка\n").arg(i);

    QElapsedTimer timer;
    timer.start();
    Ast::Session session;
    const QVector<Ast::Token> first = session.tokens(QStringLiteral("cpp"), base);
    const qint64 fullMs = qMax<qint64>(timer.elapsed(), 1);
    QVERIFY(!first.isEmpty());

    // Правка в самом хвосте: до неё тысячи нетронутых строк.
    const QString tail = QStringLiteral("int value19999 = 19999;");
    QString edited = base;
    QVERIFY(edited.contains(tail));
    edited.replace(tail, QStringLiteral("int value19999 = 7;"));
    QVERIFY(edited != base);
    timer.restart();
    const QVector<Ast::Token> incremental = session.tokens(QStringLiteral("cpp"), edited);
    const qint64 editMs = timer.elapsed();

    QVERIFY(sameTokens(incremental, Ast::tokens(QStringLiteral("cpp"), edited)));
    qInfo("[INFO] AST lines=%d full=%dms edit=%dms", lines, int(fullMs), int(editMs));
    QVERIFY2(editMs * 2 < fullMs,
             qPrintable(QStringLiteral("правка в хвосте %1 мс против полного разбора %2 мс")
                            .arg(editMs)
                            .arg(fullMs)));
}

// Модель панели «Проблемы»: приход по файлу заменяет его строки, счётчики и
// путь от корня считаются на лету.
class TestDiagnostics : public QObject
{
    Q_OBJECT

private slots:
    void groupsByFileAndCounts();
    void keepsRangeForEditor();
    void codeActionContextIsLspShaped();
    void panelAsksForFixesByRow();
};

void TestDiagnostics::groupsByFileAndCounts()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QFileInfo(dir.filePath(QStringLiteral("src/a.cpp"))).absoluteFilePath();

    DiagnosticsModel model;
    model.setRootPath(dir.path());

    QVariantMap error;
    error.insert(QStringLiteral("line"), 3);
    error.insert(QStringLiteral("character"), 2);
    error.insert(QStringLiteral("severity"), 1);
    error.insert(QStringLiteral("message"), QStringLiteral("ошибка"));
    error.insert(QStringLiteral("source"), QStringLiteral("clangd"));
    QVariantMap warning = error;
    warning.insert(QStringLiteral("severity"), 2);
    warning.insert(QStringLiteral("message"), QStringLiteral("предупреждение"));

    model.setFileDiagnostics(path, {error, warning});
    QCOMPARE(model.count(), 2);
    QCOMPARE(model.errorCount(), 1);
    QCOMPARE(model.warningCount(), 1);
    // Путь в панели — от корня проекта, а не абсолютный.
    QCOMPARE(model.data(model.index(0, 0), DiagnosticsModel::FileRole).toString(),
             QStringLiteral("src/a.cpp"));
    QCOMPARE(model.data(model.index(0, 0), DiagnosticsModel::SeverityRole).toInt(), 1);
    const QVariantMap info = model.rowInfo(1);
    QCOMPARE(info.value(QStringLiteral("path")).toString(), path);
    QCOMPARE(info.value(QStringLiteral("line")).toInt(), 3);
    QCOMPARE(info.value(QStringLiteral("message")).toString(), QStringLiteral("предупреждение"));

    // Пустой список — файл стал чистым, строки исчезают вместе со счётчиками.
    model.setFileDiagnostics(path, {});
    QCOMPARE(model.count(), 0);
    QCOMPARE(model.errorCount(), 0);
    QVERIFY(model.rowInfo(0).isEmpty());
}

void TestDiagnostics::keepsRangeForEditor()
{
    const QString path = QStringLiteral("/tmp/chui-range/a.cpp");
    DiagnosticsModel model;

    QVariantMap item;
    item.insert(QStringLiteral("line"), 4);
    item.insert(QStringLiteral("character"), 2);
    item.insert(QStringLiteral("endLine"), 4);
    item.insert(QStringLiteral("endCharacter"), 9);
    item.insert(QStringLiteral("severity"), 2);
    item.insert(QStringLiteral("message"), QStringLiteral("мелочь"));
    model.setFileDiagnostics(path, {item});

    // Конец диапазона нужен редактору: без него волна была бы в один символ.
    QCOMPARE(model.data(model.index(0, 0), DiagnosticsModel::EndLineRole).toInt(), 4);
    QCOMPARE(model.data(model.index(0, 0), DiagnosticsModel::EndCharacterRole).toInt(), 9);

    // Тот, кто открыл файл позже прихода диагностики, берёт её отсюда.
    const QVariantList stored = model.diagnosticsFor(path);
    QCOMPARE(stored.size(), 1);
    QCOMPARE(stored.first().toMap().value(QStringLiteral("endCharacter")).toInt(), 9);
    QCOMPARE(stored.first().toMap().value(QStringLiteral("severity")).toInt(), 2);
    QVERIFY(model.diagnosticsFor(QStringLiteral("/tmp/chui-range/b.cpp")).isEmpty());
}

void TestDiagnostics::codeActionContextIsLspShaped()
{
    const QString path = QStringLiteral("/tmp/chui-actions/a.cpp");
    DiagnosticsModel model;

    QVariantMap first;
    first.insert(QStringLiteral("line"), 4);
    first.insert(QStringLiteral("character"), 2);
    first.insert(QStringLiteral("endLine"), 4);
    first.insert(QStringLiteral("endCharacter"), 9);
    first.insert(QStringLiteral("severity"), 1);
    first.insert(QStringLiteral("message"), QStringLiteral("нет ;"));
    first.insert(QStringLiteral("source"), QStringLiteral("clangd"));
    // code тоже часть контекста: tsserver по нему выбирает быструю правку
    // (без code остаётся только refactor — проверено живьём).
    first.insert(QStringLiteral("code"), QStringLiteral("6133"));
    // Соседняя строка и чужой файл в контекст не попадают: сервер выбирает
    // действия по диагностике именно этой строки.
    QVariantMap other = first;
    other.insert(QStringLiteral("line"), 5);
    model.setFileDiagnostics(path, {first, other});
    model.setFileDiagnostics(QStringLiteral("/tmp/chui-actions/b.cpp"), {first});

    const QVariantList context = model.codeActionContext(path, 4);
    QCOMPARE(context.size(), 1);
    const QVariantMap item = context.first().toMap();
    // Форма — та же, что ждёт context.diagnostics: range из двух позиций.
    const QVariantMap range = item.value(QStringLiteral("range")).toMap();
    const QVariantMap start = range.value(QStringLiteral("start")).toMap();
    const QVariantMap end = range.value(QStringLiteral("end")).toMap();
    QCOMPARE(start.value(QStringLiteral("line")).toInt(), 4);
    QCOMPARE(start.value(QStringLiteral("character")).toInt(), 2);
    QCOMPARE(end.value(QStringLiteral("line")).toInt(), 4);
    QCOMPARE(end.value(QStringLiteral("character")).toInt(), 9);
    QCOMPARE(item.value(QStringLiteral("severity")).toInt(), 1);
    QCOMPARE(item.value(QStringLiteral("message")).toString(), QStringLiteral("нет ;"));
    QCOMPARE(item.value(QStringLiteral("source")).toString(), QStringLiteral("clangd"));
    QCOMPARE(item.value(QStringLiteral("code")).toString(), QStringLiteral("6133"));

    // Строка без диагностики и пустой файл — пустой контекст, а не чужие строки.
    QVERIFY(model.codeActionContext(path, 0).isEmpty());
    QVERIFY(model.codeActionContext(QStringLiteral("/tmp/chui-actions/c.cpp"), 4).isEmpty());
}

// Панель «Проблемы» сама в LSP не ходит: она спрашивает строку сигналом
// (контроллер знает сервер), а номер выбранного действия отдаёт наружу.
void TestDiagnostics::panelAsksForFixesByRow()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "DiagnosticsPanel {\n"
                                        "    width: 400; height: 200\n"
                                        "    property int askedRow: -2\n"
                                        "    codeActions: [{index: 1, title: \"Добавить ;\","
                                        "                   disabled: \"\"}]\n"
                                        "    onCodeActionsRequested: (row) => askedRow = row\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> panel(component.create());
    QVERIFY2(panel, qPrintable(component.errorString()));

    // Модель — настоящая (роли строк читает делегат панели): одна ошибка в
    // файле, по ней и спрашиваем правки.
    const QString path = QStringLiteral("/tmp/chui-panel/a.cpp");
    DiagnosticsModel model;
    model.setFileDiagnostics(path,
                             {QVariantMap{{QStringLiteral("line"), 3},
                                          {QStringLiteral("character"), 1},
                                          {QStringLiteral("severity"), 1},
                                          {QStringLiteral("message"), QStringLiteral("нет ;")}}});
    panel->setProperty("model", QVariant::fromValue(static_cast<QObject *>(&model)));

    // Popup без окна не открывается — даём панели настоящее (offscreen) окно.
    QQuickWindow window;
    window.resize(400, 200);
    if (auto *item = qobject_cast<QQuickItem *>(panel.data()))
        item->setParentItem(window.contentItem());
    window.show();

    QVERIFY(QMetaObject::invokeMethod(panel.data(), "requestFixes", Q_ARG(QVariant, QVariant(0))));
    QCOMPARE(panel->property("askedRow").toInt(), 0);

    // Список уже обновился и такой строки нет — не спрашиваем вовсе: иначе
    // меню открылось бы над чужой ошибкой.
    QVERIFY(QMetaObject::invokeMethod(panel.data(), "requestFixes", Q_ARG(QVariant, QVariant(5))));
    QCOMPARE(panel->property("askedRow").toInt(), 0);

    // Обратный путь — тоже сигналом: номер действия панель не применяет сама.
    QVERIFY(panel->metaObject()->indexOfSignal("codeActionChosen(int)") >= 0);
    QVERIFY(panel->metaObject()->indexOfSignal("codeActionsRequested(int)") >= 0);
}

// Иконка строки проводника: тип выбирается по имени файла, поэтому правила
// живут в FileIcon.qml и проверяются экземпляром того же компонента, который
// рисует делегат дерева, — а не снимком с экрана.
class TestFileIcons : public QObject
{
    Q_OBJECT

private slots:
    void folderAndItsOpenState();
    void iconsByExtension();
    void specialNamesBeatExtension();
    void unknownIsNeutral();
    void everyIconIsInResources();
};

// Экземпляр FileIcon из того же QML-модуля, что поднимает приложение:
// свойство iconFile — ровно то, что уходит в Image.source.
static QString iconFileForFileIcon(const QString &name, bool isDir = false,
                                   bool expanded = false)
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "FileIcon { }\n"),
                      QUrl());
    QScopedPointer<QObject> icon(component.create());
    if (!icon)
        return QStringLiteral("<компонент не собрался: %1>").arg(component.errorString());
    icon->setProperty("fileName", name);
    icon->setProperty("isDir", isDir);
    icon->setProperty("expanded", expanded);
    return icon->property("iconFile").toString();
}

void TestFileIcons::folderAndItsOpenState()
{
    QCOMPARE(iconFileForFileIcon(QStringLiteral("src"), true), QStringLiteral("folder.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("src"), true, true),
             QStringLiteral("folder-open.svg"));
    // Раскрытие у файла ничего не меняет: состояние — свойство строки-каталога.
    QCOMPARE(iconFileForFileIcon(QStringLiteral("main.cpp"), false, true),
             QStringLiteral("file-cpp.svg"));
}

void TestFileIcons::iconsByExtension()
{
    QCOMPARE(iconFileForFileIcon(QStringLiteral("Main.qml")), QStringLiteral("file-qml.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("CodeDocument.cpp")),
             QStringLiteral("file-cpp.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("CodeDocument.h")),
             QStringLiteral("file-h.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("tool.c")), QStringLiteral("file-c.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("README.md")), QStringLiteral("file-md.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("run.sh")), QStringLiteral("file-sh.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("icons.qrc")), QStringLiteral("file.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("logo.svg")), QStringLiteral("file-image.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("notes.txt")), QStringLiteral("file.svg"));
}

void TestFileIcons::specialNamesBeatExtension()
{
    // CMakeLists.txt и LICENSE.md — не текст и не документация: имя важнее
    // расширения, иначе сборка получала бы серый лист, а лицензия — синий.
    QCOMPARE(iconFileForFileIcon(QStringLiteral("CMakeLists.txt")),
             QStringLiteral("file-cmake.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("Makefile")), QStringLiteral("file-cmake.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("LICENSE.md")),
             QStringLiteral("file-license.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("COPYING")), QStringLiteral("file-license.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral(".gitignore")), QStringLiteral("file-git.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("README")), QStringLiteral("file-md.svg"));
    // Регистр не важен: QFileSystemModel отдаёт имя как на диске.
    QCOMPARE(iconFileForFileIcon(QStringLiteral("MAIN.QML")), QStringLiteral("file-qml.svg"));
}

void TestFileIcons::unknownIsNeutral()
{
    QCOMPARE(iconFileForFileIcon(QStringLiteral("data.bin")), QStringLiteral("file.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("")), QStringLiteral("file.svg"));
}

// Каждое имя из карт обязано лежать в qrc:/icons: пропавший файл иначе
// выглядит просто серым листом, и опечатку видно только глазом.
void TestFileIcons::everyIconIsInResources()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "FileIcon { }\n"),
                      QUrl());
    QScopedPointer<QObject> icon(component.create());
    QVERIFY2(icon, qPrintable(component.errorString()));

    QStringList icons;
    const QVariantMap byName = icon->property("iconsByName").toMap();
    for (const QVariant &value : byName)
        icons << value.toString();
    const QVariantMap byExt = icon->property("iconsByExtension").toMap();
    for (const QVariant &value : byExt)
        icons << value.toString();
    // Значки, которые выбирает не карта, а сама функция (папки и общий лист).
    icons << QStringLiteral("folder.svg") << QStringLiteral("folder-open.svg")
          << QStringLiteral("file.svg");
    icons.removeDuplicates();

    QVERIFY(icons.size() > 15);
    for (const QString &name : icons)
        QVERIFY2(QFile::exists(QStringLiteral(":/icons/") + name),
                 qPrintable(QStringLiteral("нет в :/icons: %1").arg(name)));
}

// Вёрстка ответа модели: блоки разбираются здесь, поэтому таблицы, списки
// и код проверяются без QML — по картам, которые получит делегат ленты.
class TestMarkdown : public QObject
{
    Q_OBJECT

private slots:
    void tableBecomesCellBlock();
    void tableKeepsCodeSpanIntact();
    void pipesWithoutDelimiterStayText();
    void ruleAfterParagraphStaysRule();
    void indentedLineContinuesItem();
};

void TestMarkdown::tableBecomesCellBlock()
{
    const QVariantList blocks = Markdown::blocks(QStringLiteral("| имя | тип | значение |\n"
                                                                "| :--- | :---: | ---: |\n"
                                                                "| `a` | int | 1 |\n"
                                                                "| **b** | строка | 22 |\n"));
    QCOMPARE(blocks.size(), 1);

    const QVariantMap table = blocks.first().toMap();
    QCOMPARE(table.value(QStringLiteral("kind")).toString(), QStringLiteral("table"));

    const QVariantList header = table.value(QStringLiteral("header")).toList();
    QCOMPARE(header.size(), 3);
    QCOMPARE(header.at(0).toString(), QStringLiteral("имя"));
    // Ячейка — готовый html: инлайн-код и жирный рисует делегат.
    QVERIFY(header.at(2).toString().contains(QStringLiteral("значение")));

    const QVariantList rows = table.value(QStringLiteral("rows")).toList();
    QCOMPARE(rows.size(), 2);
    const QVariantList first = rows.at(0).toList();
    QCOMPARE(first.size(), 3);
    QVERIFY(first.at(0).toString().contains(QStringLiteral("font-family")));
    QCOMPARE(first.at(2).toString(), QStringLiteral("1"));
    QVERIFY(rows.at(1).toList().at(0).toString().contains(QStringLiteral("<b>b</b>")));

    // Выравнивание — из двоеточий разделителя.
    const QVariantList aligns = table.value(QStringLiteral("aligns")).toList();
    QCOMPARE(aligns.size(), 3);
    QCOMPARE(aligns.at(0).toInt(), 0);
    QCOMPARE(aligns.at(1).toInt(), 1);
    QCOMPARE(aligns.at(2).toInt(), 2);

    // Ширины — относительные веса: у всех колонок есть ненулевой вес.
    const QVariantList widths = table.value(QStringLiteral("widths")).toList();
    QCOMPARE(widths.size(), 3);
    for (const QVariant &weight : widths)
        QVERIFY(weight.toInt() > 0);
}

void TestMarkdown::tableKeepsCodeSpanIntact()
{
    // Палка внутри `кода` границей колонки не считается — иначе разъехались бы
    // ячейки с куском кода.
    const QVariantList blocks =
        Markdown::blocks(QStringLiteral("| а | б |\n| --- | --- |\n| `x|y` | 2 |\n"));
    QCOMPARE(blocks.size(), 1);
    const QVariantList row =
        blocks.first().toMap().value(QStringLiteral("rows")).toList().at(0).toList();
    QCOMPARE(row.size(), 2);
    QVERIFY(row.at(0).toString().contains(QStringLiteral("x|y")));
    QCOMPARE(row.at(1).toString(), QStringLiteral("2"));
}

void TestMarkdown::pipesWithoutDelimiterStayText()
{
    const QVariantList blocks = Markdown::blocks(QStringLiteral("a | b\nпросто текст | тоже"));
    QCOMPARE(blocks.size(), 1);
    QCOMPARE(blocks.first().toMap().value(QStringLiteral("kind")).toString(),
             QStringLiteral("text"));
    QVERIFY(
        blocks.first().toMap().value(QStringLiteral("html")).toString().contains(QLatin1Char('|')));
}

void TestMarkdown::ruleAfterParagraphStaysRule()
{
    // «a | b», за которым идёт «---», — это абзац и разделитель, а не таблица
    // из одной колонки: число ячеек разделителя не совпало с шапкой.
    const QVariantList blocks = Markdown::blocks(QStringLiteral("a | b\n---\n"));
    QCOMPARE(blocks.size(), 2);
    QCOMPARE(blocks.at(0).toMap().value(QStringLiteral("kind")).toString(), QStringLiteral("text"));
    QCOMPARE(blocks.at(1).toMap().value(QStringLiteral("kind")).toString(), QStringLiteral("rule"));
}

void TestMarkdown::indentedLineContinuesItem()
{
    // Строка с отступом — это ещё текст пункта, а не новый абзац у левого
    // края: иначе список разваливается на пункт и отдельный абзац.
    const QVariantList blocks = Markdown::blocks(QStringLiteral("1. первый пункт,\n"
                                                                "   его продолжение\n"
                                                                "2. второй пункт\n"
                                                                "\n"
                                                                "   текст после пустой строки"));
    QCOMPARE(blocks.size(), 3);

    const QVariantMap first = blocks.at(0).toMap();
    QCOMPARE(first.value(QStringLiteral("kind")).toString(), QStringLiteral("item"));
    QCOMPARE(first.value(QStringLiteral("html")).toString(),
             QStringLiteral("первый пункт, его продолжение"));

    // Второй пункт остался отдельным: строки с маркером — всегда новый пункт.
    const QVariantMap second = blocks.at(1).toMap();
    QCOMPARE(second.value(QStringLiteral("kind")).toString(), QStringLiteral("item"));
    QCOMPARE(second.value(QStringLiteral("html")).toString(), QStringLiteral("второй пункт"));

    // Пустая строка отрывает текст от пункта: это уже абзац.
    QCOMPARE(blocks.at(2).toMap().value(QStringLiteral("kind")).toString(), QStringLiteral("text"));
}

// Таблица в ленте: вёрстка проверяется живьём — компонент берётся из модуля
// ChuiIde, того же файла, что видит ChatPanel. Скриншот тут не нужен:
// ширины колонок и высота строк — геометрия, её видно из QQuickItem.
class TestChatTable : public QObject
{
    Q_OBJECT

private slots:
    void columnsSplitWidthByWeight();
    void headerIsBoldAndRowsAreSeparated();
};

namespace {
// Ячейки создаёт Repeater: у делегатов QObject-родитель — сам Repeater,
// поэтому ищем их через itemAt, а не findChild.
QQuickItem *repeaterItem(QQuickItem *from, const QString &name, int index)
{
    QObject *repeater = from ? from->findChild<QObject *>(name) : nullptr;
    QQuickItem *item = nullptr;
    if (!repeater || !QMetaObject::invokeMethod(
                         repeater, "itemAt", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, index)))
        return nullptr;
    return item;
}

// Ячейка шапки (row всегда 0) или тела: у тела делегат — строка, внутри неё
// свой Repeater с ячейками.
QQuickItem *cellAt(QQuickItem *table, bool header, int row, int col)
{
    if (header)
        return repeaterItem(table, QStringLiteral("tableHeader"), col);
    QQuickItem *rowItem = repeaterItem(table, QStringLiteral("tableBody"), row);
    return rowItem ? repeaterItem(rowItem, QStringLiteral("tableCells"), col) : nullptr;
}

struct TableHarness
{
    QQmlEngine engine;
    std::unique_ptr<QObject> object;
    std::unique_ptr<QQuickWindow> window;
    QQuickItem *item = nullptr;

    // Окно нужно не для пикселей, а для раскладки: без него QML не проходит
    // polish, и высоты строк остаются нулевыми (текст ещё не свёрстан).
    bool open(qreal width)
    {
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral("import ChuiIde\nChatTable {}"), QUrl());
        object.reset(component.create());
        if (!object) {
            qWarning("ChatTable: %s", qUtf8Printable(component.errorString()));
            return false;
        }
        item = qobject_cast<QQuickItem *>(object.get());
        if (!item) {
            qWarning("ChatTable: корень не Item (QQuickItem)");
            return false;
        }
        object->setProperty("width", width);

        window = std::make_unique<QQuickWindow>();
        window->resize(int(width) + 16, 600);
        item->setParentItem(window->contentItem());
        item->setPosition(QPointF(8, 8));
        window->show();
        return true;
    }

    void fill(const QStringList &header, const QVariantList &rows, const QVariantList &aligns,
              const QVariantList &weights)
    {
        object->setProperty("header", header);
        object->setProperty("rows", rows);
        object->setProperty("aligns", aligns);
        object->setProperty("weights", weights);
        QTest::qWait(30); // кадр раскладки: колонки и высоты строк пересчитаны
    }
};
} // namespace

// Колонки делят ширину ленты по весам: сумма — ровно width, поэтому шапка
// и строки сходятся по вертикалям.
void TestChatTable::columnsSplitWidthByWeight()
{
    TableHarness table;
    QVERIFY(table.open(400));
    table.fill({QStringLiteral("свойство"), QStringLiteral("цена")},
               {QVariantList{QStringLiteral("a"), QStringLiteral("1")}}, {0, 2}, {1, 3});

    QQuickItem *shortCell = cellAt(table.item, true, 0, 0);
    QQuickItem *longCell = cellAt(table.item, true, 0, 1);
    QVERIFY(shortCell && longCell);
    QCOMPARE(shortCell->width(), 100.0);
    QCOMPARE(longCell->width(), 300.0);

    // Вправо — из выравнивания колонки, а не из веса.
    QCOMPARE(longCell->property("horizontalAlignment").toInt(), int(Qt::AlignRight));
    QCOMPARE(shortCell->property("horizontalAlignment").toInt(), int(Qt::AlignLeft));
}

// Высоту таблица считает сама (Column по строкам), шапка — подложка карточки,
// строки разделены линией в 1 px.
void TestChatTable::headerIsBoldAndRowsAreSeparated()
{
    TableHarness table;
    QVERIFY(table.open(320));
    table.fill({QStringLiteral("имя")},
               {QVariantList{QStringLiteral("строка 1")}, QVariantList{QStringLiteral("строка 2")}},
               {0}, {1});

    QVERIFY(table.item->implicitHeight() > 0);
    QCOMPARE(table.object->property("rowCount").toInt(), 2);

    QQuickItem *head = cellAt(table.item, true, 0, 0);
    QVERIFY(head);
    QCOMPARE(head->property("text").toString(), QStringLiteral("имя"));
    QVERIFY(head->property("font").value<QFont>().bold());

    QQuickItem *first = cellAt(table.item, false, 0, 0);
    QQuickItem *second = cellAt(table.item, false, 1, 0);
    QVERIFY(first && second);
    QCOMPARE(first->property("text").toString(), QStringLiteral("строка 1"));
    QCOMPARE(second->property("text").toString(), QStringLiteral("строка 2"));
    // Ячейки — дети Row внутри строки, поэтому их y локальный: строки
    // сравниваем в координатах таблицы.
    QVERIFY(first->height() > 0);
    const qreal firstY = first->mapToItem(table.item, QPointF(0, 0)).y();
    const qreal secondY = second->mapToItem(table.item, QPointF(0, 0)).y();
    QVERIFY2(secondY > firstY, qPrintable(QStringLiteral("y: %1, %2").arg(firstY).arg(secondY)));
}

// Границы проекта: корень «/» не должен ломать правило «внутри» — иначе на
// машине с проектом в корне замена по панели и файловые инструменты агента
// считали бы чужим всё, а проверка тихо отключалась бы вовсе.
class TestProjectPath : public QObject
{
    Q_OBJECT

private slots:
    void rootOfFilesystemIsInside();
    void siblingWithSamePrefixIsOutside();
    void trailingSlashRootWorks();
};

void TestProjectPath::rootOfFilesystemIsInside()
{
    QCOMPARE(ProjectPath::insideCanonical(QStringLiteral("/"), QStringLiteral("/etc/passwd")),
             true);
    QCOMPARE(ProjectPath::inside(QStringLiteral("/"), QStringLiteral("/etc/passwd")), true);
    // Сам корень — тоже «внутри».
    QCOMPARE(ProjectPath::insideCanonical(QStringLiteral("/"), QStringLiteral("/")), true);
}

void TestProjectPath::siblingWithSamePrefixIsOutside()
{
    QCOMPARE(ProjectPath::insideCanonical(QStringLiteral("/tmp/x"), QStringLiteral("/tmp/xy/a")),
             false);
    QCOMPARE(ProjectPath::insideCanonical(QStringLiteral("/tmp/x"), QStringLiteral("/tmp/x/a")),
             true);
}

void TestProjectPath::trailingSlashRootWorks()
{
    QCOMPARE(ProjectPath::insideCanonical(QStringLiteral("/tmp/x/"), QStringLiteral("/tmp/x/a")),
             true);
    QCOMPARE(ProjectPath::insideCanonical(QString(), QStringLiteral("/tmp/x/a")), false);
}

// Открытие и запись файла: байты, которых пользователь не менял (BOM, CRLF),
// должны пережить Ctrl+S, а не-текст — не открываться вовсе.
class TestDocumentIO : public QObject
{
    Q_OBJECT

private slots:
    void keepsBomAndCrlf();
    void reloadOnlyWhenChanged();
    void refusesBinary();
    void refusesHugeFile();
};

void TestDocumentIO::keepsBomAndCrlf()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original("\xEF\xBB\xBFint a;\r\nint b;\r\n");
    const QString path = writeFile(dir, QStringLiteral("a.cpp"), original);
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QString error;
    QVERIFY2(document.load(path, &error), qPrintable(error));
    // В буфере — обычный перевод строки и без BOM.
    QCOMPARE(document.contents(), QStringLiteral("int a;\nint b;\n"));

    QVERIFY2(document.save(&error), qPrintable(error));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
}

void TestDocumentIO::reloadOnlyWhenChanged()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n"));
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QVERIFY(document.load(path));
    // Своё же сохранение и простое событие файла не должны перечитывать буфер.
    QCOMPARE(document.reloadIfChanged(), false);

    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("two\r\n")).isEmpty());
    QString error;
    QVERIFY2(document.reloadIfChanged(&error), qPrintable(error));
    QCOMPARE(document.contents(), QStringLiteral("two\n"));
    QVERIFY(!document.isModified());
    // Повторно перечитывать нечего.
    QCOMPARE(document.reloadIfChanged(), false);
}

void TestDocumentIO::refusesBinary()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("data.bin"), QByteArray("abc\0def", 7));
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QString error;
    QCOMPARE(document.load(path, &error), false);
    QVERIFY(error.contains(QStringLiteral("двоичн")));
}

void TestDocumentIO::refusesHugeFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeSparseFile(dir, QStringLiteral("huge.txt"), 16 * 1024 * 1024 + 1);
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QString error;
    QCOMPARE(document.load(path, &error), false);
    QVERIFY2(error.contains(QStringLiteral("потолк")), qPrintable(error));
}

// Шаг отступа редактора: одно свойство (CodeEditorItem::indentWidth) и три
// потребителя — Enter в C++, сдвиг выделения в QML и ширина таба при рисовании
// (TextEdit.tabStopDistance). До этого «4» стояло четырьмя копиями, а таб из
// чужого файла рисовался шириной Qt по умолчанию, то есть не по отступу проекта.
class TestCodeEditor : public QObject
{
    Q_OBJECT

private slots:
    void enterUsesIndentWidth();
    void tabStopFollowsIndentWidth();
    void findMatchesWithoutTextCopy();
    void highlightMarksOnlyHits();
    // Контекстное меню редактора: «Спросить об этом» — только по выделению,
    // и выделение уходит сигналом наружу (в чат), а не в файл.
    void contextMenuAsksAboutSelection();
};

// Поиск по переписке и чип выделения живут в панели чата: проверяются без
// окна, как карточка вопроса (PromptCard) и таблица (ChatTable).
class TestChatFind : public QObject
{
    Q_OBJECT

private slots:
    void searchBarOpensAndCloses();
    void pinnedSelectionBecomesChip();
    // «Спросить об этом» из панели «Проблемы»: путь, строка и текст
    // диагностики становятся контекстом шага (чип + подставленный вопрос).
    void diagnosticBecomesPinnedSelection();
    void diagnosticsPanelAsksAboutRow();
};

void TestCodeEditor::enterUsesIndentWidth()
{
    // Четыре по умолчанию — как TabWidth в .clang-format проекта: цифра одна
    // на C++, QML и стиль форматирования, поэтому она и держится здесь.
    QCOMPARE(CodeEditorItem::kDefaultIndentWidth, 4);

    CodeDocument document;
    document.setFileContent(QStringLiteral("/tmp/chui-indent.cpp"),
                            QStringLiteral("void f() {}"));
    CodeEditorItem editor;
    editor.setDocument(&document);
    QCOMPARE(editor.indentWidth(), CodeEditorItem::kDefaultIndentWidth);

    // Шаг 2: Enter после '{' углубляется на два пробела, а не на «4».
    editor.setIndentWidth(2);
    const int brace = document.contents().indexOf(QLatin1Char('{'));
    QVERIFY(brace > 0);
    editor.setSelection(brace + 1, brace + 1);
    editor.insertNewline();
    QCOMPARE(document.contents(), QStringLiteral("void f() {\n  \n}"));

    // Вне разумного — не отступ: 0 и 99 обрезаются до 1 и 8.
    editor.setIndentWidth(0);
    QCOMPARE(editor.indentWidth(), 1);
    editor.setIndentWidth(99);
    QCOMPARE(editor.indentWidth(), 8);
}

void TestCodeEditor::tabStopFollowsIndentWidth()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import ChuiIde\nCodeEditorView {}"), QUrl());
    std::unique_ptr<QObject> view(component.create());
    QVERIFY2(view, qUtf8Printable(component.errorString()));
    QQuickItem *item = qobject_cast<QQuickItem *>(view.get());
    QVERIFY(item);

    // Поле редактора ищется по свойству, а не по приватному типу: tabStopDistance
    // и wrapMode вместе есть только у TextEdit.
    QObject *text = nullptr;
    for (QObject *child : item->findChildren<QObject *>()) {
        if (child->property("tabStopDistance").isValid()
            && child->property("wrapMode").isValid()) {
            text = child;
            break;
        }
    }
    QVERIFY2(text, "в редакторе нет TextEdit");

    // Ширина таба — ровно шаг отступа в пикселях, а не дефолт Qt (80 px):
    // до правки «4» стояло четырьмя копиями, а таб рисовался по-своему.
    const qreal four = text->property("tabStopDistance").toReal();
    QVERIFY2(four > 0, "ширина таба не задана: Qt рисует его по-своему");
    // Допуск в пиксель: TextEdit держит ширину таба целыми пикселями
    // (31 против 31.1875) — дроби в раскладке таба всё равно нет.
    const qreal step = item->property("indentPixels").toReal();
    QVERIFY2(qAbs(four - step) < 1.0,
             qPrintable(QStringLiteral("таб %1 против шага %2").arg(four).arg(step)));
    item->setProperty("indentWidth", 8);
    const qreal eight = text->property("tabStopDistance").toReal();
    // Ширина — в шагах отступа: удвоили шаг — удвоилась и ширина таба.
    QVERIFY2(qAbs(eight - four * 2) < 1.0,
             qPrintable(QStringLiteral("шаг 8: таб %1 вместо %2").arg(eight).arg(four * 2)));
}

// Поиск в файле идёт курсором по документу (QTextDocument::find), а не по копии
// текста: прежний toPlainText() копировал файл целиком на каждый вызов, а вызов
// идёт и на каждый символ набора, и на каждую правку в редакторе. Снаружи
// проверяется то, что видит QML: позиции вхождений, регистр и потолок.
void TestCodeEditor::findMatchesWithoutTextCopy()
{
    const QString text = QStringLiteral("alpha beta alpha\nAlpha gamma alpha_end\n");
    CodeDocument document;
    document.setFileContent(QStringLiteral("/tmp/chui-find.txt"), text);
    CodeEditorItem editor;
    editor.setDocument(&document);

    // Без учёта регистра — четыре вхождения; координаты обязаны совпасть с
    // координатами QString, иначе подсветка и переход лягут мимо.
    const QVariantList hits = editor.findMatches(QStringLiteral("alpha"));
    QCOMPARE(hits.size(), 4);
    int from = 0;
    for (const QVariant &entry : hits) {
        const QVariantMap hit = entry.toMap();
        const int expected = text.indexOf(QStringLiteral("alpha"), from, Qt::CaseInsensitive);
        QVERIFY(expected >= 0);
        QCOMPARE(hit.value(QStringLiteral("start")).toInt(), expected);
        QCOMPARE(hit.value(QStringLiteral("length")).toInt(), 5);
        from = expected + 1;
    }

    // С учётом регистра «Alpha» выпадает.
    QCOMPARE(editor.findMatches(QStringLiteral("alpha"), true).size(), 3);
    // Пустой запрос — пустой список, а не весь файл.
    QVERIFY(editor.findMatches(QString()).isEmpty());
    // Запрос с переводом строки в поле поиска не набрать (оно однострочное),
    // но находится он и так — прежним проходом по копии текста.
    QCOMPARE(editor.findMatches(QStringLiteral("alpha\nAlpha")).size(), 1);

    // Потолок: список для UI, а не отчёт — больше 2000 вхождений не копим.
    document.setFileContent(QStringLiteral("/tmp/chui-find-big.txt"),
                            QString(3000, QLatin1Char('a')));
    QCOMPARE(editor.findMatches(QStringLiteral("a")).size(), 2000);
}

// Подсветка вхождений: фон ложится на вхождения, а когда вхождений не осталось
// — снимается. Проход по всему документу заменён на диапазоны (highlightRanges);
// снаружи важно, что фон не остаётся на несовпавших символах.
void TestCodeEditor::highlightMarksOnlyHits()
{
    CodeDocument document;
    document.setFileContent(QStringLiteral("/tmp/chui-find.txt"),
                            QStringLiteral("alpha beta\nalpha gamma\n"));
    CodeEditorItem editor;
    editor.setDocument(&document);

    const QVariantList hits = editor.findMatches(QStringLiteral("alpha"));
    QCOMPARE(hits.size(), 2);
    editor.highlightMatches(QStringLiteral("alpha"), hits, 0);

    QTextDocument *doc = document.textDocument();
    QVERIFY(doc);
    for (const QVariant &entry : hits) {
        const int start = entry.toMap().value(QStringLiteral("start")).toInt();
        QTextCursor cursor(doc);
        cursor.setPosition(start);
        cursor.setPosition(start + 5, QTextCursor::KeepAnchor);
        QVERIFY2(cursor.charFormat().background().style() != Qt::NoBrush,
                 "фон на вхождении не лёг");
    }

    // Запрос, который ничего не нашёл, обязан снять прежнюю подсветку: иначе фон
    // остаётся на символах, уже не совпадающих с запросом.
    editor.highlightMatches(QStringLiteral("нет-такого"), {}, -1);
    QTextCursor first(doc);
    first.setPosition(0);
    first.setPosition(5, QTextCursor::KeepAnchor);
    QCOMPARE(first.charFormat().background().style(), Qt::NoBrush);
}

// Меню редактора: правый клик в offscreen мыши не делает, поэтому меню
// проверяется по пунктам, а выделение ставится теми же свойствами, что у
// TextEdit после Shift+стрелок. Наружу уходит сигнал, а не правка: что именно
// выделено, собирает EditorPane — путь файла знает только он.
void TestCodeEditor::contextMenuAsksAboutSelection()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "EditorPane {\n"
                                        "    id: pane\n"
                                        "    property var doc: null\n"
                                        "    controller: QtObject {\n"
                                        "        property var activeDocument: pane.doc\n"
                                        "        property int tabCount: 1\n"
                                        "    }\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> pane(component.create());
    QVERIFY2(pane, qUtf8Printable(component.errorString()));

    CodeDocument document(QStringLiteral("/tmp/chui-ask.cpp"));
    document.setFileContent(QStringLiteral("/tmp/chui-ask.cpp"),
                            QStringLiteral("int a = 1;\nint b = 2;\n"));
    pane->setProperty("doc", QVariant::fromValue(static_cast<QObject *>(&document)));

    auto *ask = pane->findChild<QObject *>(QStringLiteral("editorMenuAsk"));
    QVERIFY2(ask, "в меню редактора нет пункта «спросить об этом»");
    QCOMPARE(ask->property("text").toString(), QStringLiteral("Спросить об этом"));
    // Без выделения «об этом» ничего не значит — пункт выключен.
    QCOMPARE(ask->property("enabled").toBool(), false);

    // Выделение «a = 1»: те же свойства, что у TextEdit после Shift+стрелок.
    QObject *text = nullptr;
    for (QObject *child : pane->findChildren<QObject *>()) {
        if (child->property("selectionStart").isValid()
            && child->property("tabStopDistance").isValid()) {
            text = child;
            break;
        }
    }
    QVERIFY2(text, "в редакторе нет TextEdit");
    // Документ подсаживается в TextEdit после привязки — ждём его текст.
    QTRY_COMPARE(text->property("text").toString(),
                 QStringLiteral("int a = 1;\nint b = 2;\n"));
    // selectionStart/selectionEnd у TextEdit — только чтение: выделение
    // ставится его же функцией select(), как после Shift+стрелок.
    QVERIFY(QMetaObject::invokeMethod(text, "select", Q_ARG(int, 4), Q_ARG(int, 9)));
    QCOMPARE(ask->property("enabled").toBool(), true);

    QSignalSpy asked(pane.get(), SIGNAL(askAboutSelection(QVariant)));
    QVERIFY(asked.isValid());
    // Пункт меню жмётся сигналом triggered — так же, как мышью.
    QVERIFY(QMetaObject::invokeMethod(ask, "triggered"));
    QCOMPARE(asked.count(), 1);
    const QVariantMap selection = asked.first().first().toMap();
    QCOMPARE(selection.value(QStringLiteral("path")).toString(),
             QStringLiteral("/tmp/chui-ask.cpp"));
    // Строки — с единицы, как в статусбаре: lineAt() уже так считает.
    QCOMPARE(selection.value(QStringLiteral("from")).toInt(), 1);
    QCOMPARE(selection.value(QStringLiteral("to")).toInt(), 1);
    QCOMPARE(selection.value(QStringLiteral("empty")).toBool(), false);
    // Текст выделения едет всегда: спрашивают именно про него. Выделение —
    // «a = 1» (с 4-й по 9-ю позицию первого абзаца).
    QCOMPARE(selection.value(QStringLiteral("text")).toString(), QStringLiteral("a = 1"));
}

// Поиск по переписке: полоска над лентой не занимает место, пока её не позвали,
// а пустой запрос не считается найденным. Совпадения считает контроллер.
void TestChatFind::searchBarOpensAndCloses()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import ChuiIde\nChatPanel {}\n"), QUrl());
    std::unique_ptr<QObject> panel(component.create());
    QVERIFY2(panel, qUtf8Printable(component.errorString()));

    auto *bar = panel->findChild<QObject *>(QStringLiteral("chatSearchBar"));
    QVERIFY2(bar, "в панели нет полоски поиска");
    QCOMPARE(bar->property("visible").toBool(), false);
    QCOMPARE(bar->property("height").toReal(), 0.0);

    QVERIFY(QMetaObject::invokeMethod(panel.get(), "openSearch"));
    QCOMPARE(bar->property("visible").toBool(), true);
    // Пустое поле — не «найдено всё»: счётчика нет вовсе.
    QCOMPARE(panel->property("searchCountText").toString(), QString());

    QVERIFY(QMetaObject::invokeMethod(panel.get(), "closeSearch"));
    QCOMPARE(bar->property("visible").toBool(), false);
    QCOMPARE(panel->property("searchHitRow").toInt(), -1);
}

// Выделение из меню редактора (ChatPanel.askAboutSelection): чип показывает,
// о чём спросят, и снимается крестиком.
void TestChatFind::pinnedSelectionBecomesChip()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import ChuiIde\nChatPanel {}\n"), QUrl());
    std::unique_ptr<QObject> panel(component.create());
    QVERIFY2(panel, qUtf8Printable(component.errorString()));

    const QVariantMap selection{{QStringLiteral("path"), QStringLiteral("/tmp/proj/a.cpp")},
                                {QStringLiteral("from"), 12},
                                {QStringLiteral("to"), 20},
                                {QStringLiteral("empty"), false},
                                {QStringLiteral("text"), QStringLiteral("int x;")}};
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "askAboutSelection",
                                      Q_ARG(QVariant, QVariant::fromValue(selection))));
    QCOMPARE(panel->property("selectionChipLabel").toString(),
             QStringLiteral("выделено: a.cpp:12–20"));

    auto *chip = panel->findChild<QObject *>(QStringLiteral("composerSelectionChip"));
    QVERIFY2(chip, "в композере нет чипа выделения");
    QCOMPARE(chip->property("visible").toBool(), true);

    // Крестик чипа снимает выделение: «об этом» больше не про что.
    QVERIFY(QMetaObject::invokeMethod(chip, "removed"));
    QCOMPARE(chip->property("visible").toBool(), false);
    QCOMPARE(panel->property("selectionChipLabel").toString(), QString());
}

// «Спросить об этом» из «Проблем»: вместо текста выделения едет сама
// диагностика, а в композер подставляется вопрос про это место.
void TestChatFind::diagnosticBecomesPinnedSelection()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import ChuiIde\nChatPanel {}\n"), QUrl());
    std::unique_ptr<QObject> panel(component.create());
    QVERIFY2(panel, qUtf8Printable(component.errorString()));

    const QVariantMap info{
        {QStringLiteral("path"), QStringLiteral("/tmp/proj/a.cpp")},
        {QStringLiteral("line"), 7},
        {QStringLiteral("diagnostic"), QStringLiteral("ошибка (clangd): expected ';'")}};
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "askAboutDiagnostic",
                                      Q_ARG(QVariant, QVariant::fromValue(info))));

    // Строка — с единицы: чип говорит то же, что и панель «Проблемы».
    QCOMPARE(panel->property("selectionChipLabel").toString(),
             QStringLiteral("выделено: a.cpp:7"));
    const QVariantMap pinned = panel->property("pinnedSelection").toMap();
    QCOMPARE(pinned.value(QStringLiteral("diagnostic")).toString(),
             QStringLiteral("ошибка (clangd): expected ';'"));

    // Вопрос уже в поле ввода: набирать его заново не надо.
    auto *input = panel->findChild<QObject *>(QStringLiteral("chatInput"));
    QVERIFY2(input, "в композере нет поля ввода");
    QVERIFY(input->property("text").toString().contains(QStringLiteral("починить")));
}

// Панель «Проблемы» сама в чат не ходит: она отдаёт сигнал (его ловит Main),
// а строку и тяжесть собирает её же функция.
void TestChatFind::diagnosticsPanelAsksAboutRow()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QFileInfo(dir.filePath(QStringLiteral("src/a.cpp"))).absoluteFilePath();

    DiagnosticsModel model;
    model.setRootPath(dir.path());
    QVariantMap error;
    error.insert(QStringLiteral("line"), 3);
    error.insert(QStringLiteral("severity"), 1);
    error.insert(QStringLiteral("message"), QStringLiteral("expected ';'"));
    error.insert(QStringLiteral("source"), QStringLiteral("clangd"));
    model.setFileDiagnostics(path, {error});

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import ChuiIde\nDiagnosticsPanel {}\n"), QUrl());
    std::unique_ptr<QObject> panel(component.create());
    QVERIFY2(panel, qUtf8Printable(component.errorString()));
    panel->setProperty("model", QVariant::fromValue(static_cast<QObject *>(&model)));

    QSignalSpy asked(panel.get(), SIGNAL(askRequested(QString, int, QString)));
    QVERIFY(asked.isValid());
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "askRow", Q_ARG(QVariant, QVariant(0))));
    QCOMPARE(asked.count(), 1);
    const QList<QVariant> args = asked.at(0);
    QCOMPARE(args.at(0).toString(), path);
    // Строка — с единицы (LSP считает с нуля).
    QCOMPARE(args.at(1).toInt(), 4);
    QCOMPARE(args.at(2).toString(),
             QStringLiteral("ошибка (clangd): expected ';'"));
}

// editor.ini: умолчания, запись-чтение и границы. Путь подменяется
// CHUI_EDITOR_INI — боевой файл разработчика тесты не трогают.
class TestEditorSettings : public QObject
{
    Q_OBJECT

private slots:
    void defaultsWithoutFile();
    void roundTripAndBounds();
};

void TestEditorSettings::defaultsWithoutFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Прежнее значение возвращаем: в main он выставлен на весь прогон, и
    // стереть его значило бы пустить следующие тесты в боевой editor.ini.
    const QByteArray savedIni = qgetenv("CHUI_EDITOR_INI");
    qputenv("CHUI_EDITOR_INI", QFile::encodeName(dir.path() + "/editor.ini"));
    const EditorSettings settings = EditorSettings::load();
    // Умолчания — те же, что были зашиты в QML до появления раздела.
    QCOMPARE(settings.fontSize, 13);
    QCOMPARE(settings.wrapLines, false);
    QCOMPARE(settings.indentWidth, 4);
    qputenv("CHUI_EDITOR_INI", savedIni);
}

void TestEditorSettings::roundTripAndBounds()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray savedIni = qgetenv("CHUI_EDITOR_INI");
    qputenv("CHUI_EDITOR_INI", QFile::encodeName(dir.path() + "/editor.ini"));

    EditorSettings settings;
    settings.fontSize = 17;
    settings.wrapLines = true;
    settings.indentWidth = 2;
    QString error;
    QVERIFY2(settings.save(&error), qPrintable(error));
    const EditorSettings loaded = EditorSettings::load();
    QCOMPARE(loaded.fontSize, 17);
    QCOMPARE(loaded.wrapLines, true);
    QCOMPARE(loaded.indentWidth, 2);

    // Из файла может прийти что угодно (правили руками) — значения зажимаются:
    // иначе шрифт в 1 px или шаг в 40 развалили бы раскладку редактора.
    // Пишем через QSettings, а не байтами: тот кэширует разобранный файл и
    // подмену «снаружи» в том же процессе не заметит, а боевой сценарий —
    // именно правка значения, а не mtime.
    {
        QSettings ini(EditorSettings::filePath(), QSettings::IniFormat);
        ini.beginGroup(QStringLiteral("editor"));
        ini.setValue(QStringLiteral("fontSize"), 1);
        ini.setValue(QStringLiteral("indentWidth"), 40);
        ini.setValue(QStringLiteral("wrapLines"), true);
        ini.endGroup();
        ini.sync();
    }
    const EditorSettings clamped = EditorSettings::load();
    QCOMPARE(clamped.fontSize, EditorSettings::kMinFontSize);
    QCOMPARE(clamped.indentWidth, EditorSettings::kMaxIndent);

    // Запись зажимает тоже: файл пишут не только из окна настроек.
    EditorSettings wild;
    wild.fontSize = 100;
    wild.indentWidth = 0;
    QVERIFY(wild.save());
    const EditorSettings saved = EditorSettings::load();
    QCOMPARE(saved.fontSize, EditorSettings::kMaxFontSize);
    QCOMPARE(saved.indentWidth, EditorSettings::kMinIndent);
    qputenv("CHUI_EDITOR_INI", savedIni);
}

// Python-инструменты: откуда берётся интерпретатор и что в выводе pytest
// считается упавшим тестом. Оба — без запуска pytest и без окна.
class TestPython : public QObject
{
    Q_OBJECT

private slots:
    void venvWinsOverPath();
    void moduleCheck();
    void listDoesNotRunProcesses();
    void checkReportsModules();
    void explicitInterpreterKeepsChoice();
    void settingsRoundTrip();
    void parsesPytestFailures();
    void emptyPytestOutput();
};

void TestPython::venvWinsOverPath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // venv-заглушка: важен сам файл в .venv/bin, а не работа интерпретатора.
    const QString binDir = dir.filePath(QStringLiteral(".venv/bin"));
    QVERIFY(QDir().mkpath(binDir));
    const QString fake = binDir + QStringLiteral("/python");
    QFile script(fake);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write("#!/bin/sh\n");
    script.close();
    QVERIFY(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

    // Окружение проекта важнее PATH: пакеты, которые видит проект, есть только
    // в его venv.
    QCOMPARE(pythonVenvDirectories(dir.path()),
             QStringList({dir.filePath(QStringLiteral(".venv"))}));
    QCOMPARE(pythonInVenv(dir.filePath(QStringLiteral(".venv"))), fake);

    const QVector<PythonInterpreter> candidates = pythonInterpreters(dir.path());
    QVERIFY(!candidates.isEmpty());
    QCOMPARE(candidates.first().path, fake);
    QCOMPARE(candidates.first().source, QStringLiteral(".venv проекта"));
    QVERIFY(candidates.first().exists);

    PythonSettings settings;
    QCOMPARE(pythonResolveInterpreter(settings, dir.path()), fake);
    QCOMPARE(pythonPreferredInterpreter(settings, dir.path()), fake);
}

void TestPython::moduleCheck()
{
    // pylsp запускается интерпретатором проекта только когда модуль в нём есть;
    // проверка — импорт, а не файл: консольного скрипта может не быть.
    const QString python = QStandardPaths::findExecutable(QStringLiteral("python3"));
    if (python.isEmpty())
        QSKIP("python3 нет в PATH");
    QVERIFY(pythonHasModule(python, QStringLiteral("sys")));
    QVERIFY(!pythonHasModule(python, QStringLiteral("chui_нет_такого_модуля")));
    // Несуществующий интерпретатор — тот же ответ, без запуска.
    QVERIFY(!pythonHasModule(QStringLiteral("/нет/такого/python"), QStringLiteral("sys")));
    QVERIFY(!pythonHasModule(QString(), QStringLiteral("sys")));
}

// Список кандидатов — без запуска процессов: версию и модули спрашивает
// проверка в фоновом потоке (pythonCheckInterpreter). Иначе открытие листа
// настроек ждало бы python, а на медленном интерпретаторе — секунды.
void TestPython::listDoesNotRunProcesses()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString binDir = dir.filePath(QStringLiteral(".venv/bin"));
    QVERIFY(QDir().mkpath(binDir));
    const QString fake = binDir + QStringLiteral("/python");
    QFile script(fake);
    QVERIFY(script.open(QIODevice::WriteOnly));
    // Заглушка отвечает версией на любой -c: если бы список её спрашивал,
    // версия появилась бы уже здесь.
    script.write("#!/bin/sh\necho 3.99.0\n");
    script.close();
    QVERIFY(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

    const QVector<PythonInterpreter> candidates = pythonInterpreters(dir.path());
    QVERIFY(!candidates.isEmpty());
    QCOMPARE(candidates.first().path, fake);
    QVERIFY2(candidates.first().version.isEmpty(), "список запустил процесс");

    // А проверка — спрашивает, и версия приходит уже оттуда.
    QCOMPARE(pythonCheckInterpreter(fake).version, QStringLiteral("3.99.0"));
}

// Проверка интерпретатора — обычная функция без QObject: её зовёт рабочий
// поток (QtConcurrent::mapped в ApplicationController), поэтому тест зовёт её
// прямо здесь. Что важно: три ответа про модули совпадают с прямым вопросом,
// а несуществующий путь даёт пустую проверку без запусков.
void TestPython::checkReportsModules()
{
    const QString python = QStandardPaths::findExecutable(QStringLiteral("python3"));
    if (python.isEmpty())
        QSKIP("python3 нет в PATH");

    const PythonInterpreterCheck check = pythonCheckInterpreter(python);
    QCOMPARE(check.path, python);
    QVERIFY2(!check.version.isEmpty(), "версия интерпретатора не спросилась");
    QVERIFY(check.version.contains(QLatin1Char('.')));
    QCOMPARE(check.pylsp, pythonHasModule(python, QStringLiteral("pylsp")));
    QCOMPARE(check.pyflakes, pythonHasModule(python, QStringLiteral("pyflakes")));
    QCOMPARE(check.pytest, pythonHasModule(python, QStringLiteral("pytest")));

    const PythonInterpreterCheck missing =
        pythonCheckInterpreter(QStringLiteral("/нет/такого/python"));
    QVERIFY(missing.version.isEmpty());
    QVERIFY(!missing.pylsp);
    QVERIFY(!missing.pyflakes);
    QVERIFY(!missing.pytest);

    // Список — по порядку и той же длины, что и вход.
    const QVector<PythonInterpreterCheck> many =
        pythonCheckInterpreters({python, QStringLiteral("/нет/такого/python")});
    QCOMPARE(many.size(), 2);
    QCOMPARE(many.first().path, python);
    QCOMPARE(many.first().version, check.version);
    QCOMPARE(many.last().path, QStringLiteral("/нет/такого/python"));
}

void TestPython::explicitInterpreterKeepsChoice()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    PythonSettings settings;
    // Даже если такого файла уже нет: молча подставить другой — значит
    // запускать не тот код.
    settings.interpreter = QStringLiteral("/нет/такого/python");
    QCOMPARE(pythonPreferredInterpreter(settings, dir.path()),
             QStringLiteral("/нет/такого/python"));
    // Пустой проект без выбора — хоть что-то из PATH, а не пустая строка.
    QVERIFY(!pythonPreferredInterpreter(PythonSettings(), dir.path()).isEmpty());
}

void TestPython::settingsRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Свой python.ini: тест не трогает настройки разработчика.
    const QByteArray ini = QFile::encodeName(dir.filePath(QStringLiteral("python.ini")));
    qputenv("CHUI_PYTHON_INI", ini);
    QCOMPARE(PythonSettings::filePath(), dir.filePath(QStringLiteral("python.ini")));

    PythonSettings defaults = PythonSettings::load();
    QVERIFY(defaults.interpreter.isEmpty());
    QCOMPARE(defaults.testArguments, QStringLiteral("-q"));

    PythonSettings settings;
    settings.interpreter = QStringLiteral("/usr/bin/python3.12");
    settings.testArguments = QStringLiteral("-q -x -k smoke");
    QString error;
    QVERIFY2(settings.save(&error), qPrintable(error));

    const PythonSettings loaded = PythonSettings::load();
    QCOMPARE(loaded.interpreter, settings.interpreter);
    QCOMPARE(loaded.testArguments, settings.testArguments);
    qunsetenv("CHUI_PYTHON_INI");
}

void TestPython::parsesPytestFailures()
{
    // Вывод pytest -q, как его видит панель: заголовок, точки, итог и строки
    // short test summary info.
    const QString output = QStringLiteral(
        "============================= test session starts ==============================\n"
        "collected 3 items\n\n"
        "tests/test_a.py .F.\n\n"
        "=================================== FAILURES ===================================\n"
        "E   assert 1 == 2\n\n"
        "=========================== short test summary info ============================\n"
        "FAILED tests/test_a.py::test_b - AssertionError: assert 1 == 2\n"
        "ERROR tests/test_c.py::TestD::test_e - RuntimeError: boom\n"
        "========================= 1 failed, 2 passed in 0.05s ==========================\n");
    QString summary;
    const QVariantList rows = PythonRunner::parsePytestOutput(output, &summary);
    QCOMPARE(rows.size(), 2);

    const QVariantMap failed = rows.at(0).toMap();
    QCOMPARE(failed.value(QStringLiteral("status")).toString(), QStringLiteral("FAILED"));
    QCOMPARE(failed.value(QStringLiteral("file")).toString(), QStringLiteral("tests/test_a.py"));
    QCOMPARE(failed.value(QStringLiteral("test")).toString(), QStringLiteral("test_b"));
    QCOMPARE(failed.value(QStringLiteral("message")).toString(),
             QStringLiteral("AssertionError: assert 1 == 2"));

    const QVariantMap errored = rows.at(1).toMap();
    QCOMPARE(errored.value(QStringLiteral("status")).toString(), QStringLiteral("ERROR"));
    QCOMPARE(errored.value(QStringLiteral("file")).toString(), QStringLiteral("tests/test_c.py"));
    // Класс остаётся в имени теста: по нему pytest отбирает -k.
    QCOMPARE(errored.value(QStringLiteral("test")).toString(), QStringLiteral("TestD::test_e"));
    QCOMPARE(errored.value(QStringLiteral("message")).toString(),
             QStringLiteral("RuntimeError: boom"));

    QCOMPARE(summary, QStringLiteral("1 failed, 2 passed in 0.05s"));
}

void TestPython::emptyPytestOutput()
{
    // Всё зелёное: строк FAILED нет, итог есть — панель показывает «3 passed»
    // и пустой список падений.
    QString summary;
    const QVariantList rows = PythonRunner::parsePytestOutput(
        QStringLiteral(
            "tests/test_a.py ...                                                      "
            " [100%]\n\n"
            "============================== 3 passed in 0.02s ===============================\n"),
        &summary);
    QVERIFY(rows.isEmpty());
    QCOMPARE(summary, QStringLiteral("3 passed in 0.02s"));
}

// NodeRunner — запуск .js через node в ту же панель «Вывод», что у Python.
// Процесс — настоящий (нет node — проверки пропускаются): панель показывает
// вывод, код возврата и итог одной строкой, а не только «запущено».
class TestNodeRunner : public QObject
{
    Q_OBJECT

private slots:
    void programOverride();
    void missingNodeSpeaksWords();
    void runsFile();
};

void TestNodeRunner::programOverride()
{
    const QByteArray saved = qgetenv("CHUI_NODE");
    qputenv("CHUI_NODE", QByteArrayLiteral("/opt/свой/node"));
    QCOMPARE(NodeRunner::detectProgram(), QStringLiteral("/opt/свой/node"));

    NodeRunner runner;
    QCOMPARE(runner.program(), QStringLiteral("/opt/свой/node"));
    // Своё значение в поле важнее окружения: это выбор человека, как
    // интерпретатор Python из настроек.
    runner.setProgram(QStringLiteral("/usr/local/bin/node"));
    QCOMPARE(runner.program(), QStringLiteral("/usr/local/bin/node"));
    runner.setProgram(QString());
    QCOMPARE(runner.program(), QStringLiteral("/opt/свой/node"));

    if (saved.isEmpty())
        qunsetenv("CHUI_NODE");
    else
        qputenv("CHUI_NODE", saved);
}

void TestNodeRunner::missingNodeSpeaksWords()
{
    // Без node панель говорит это словами и сразу закрывает прогон: иначе
    // человек видел бы «Стоп» у процесса, которого нет.
    const QByteArray savedNode = qgetenv("CHUI_NODE");
    const QByteArray savedPath = qgetenv("PATH");
    qunsetenv("CHUI_NODE");
    qputenv("PATH", QByteArrayLiteral("/nonexistent"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString script = dir.filePath(QStringLiteral("tool.js"));
    QFile file(script);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();

    NodeRunner runner;
    QSignalSpy finished(&runner, &NodeRunner::finished);
    runner.runFile(script);
    QCOMPARE(finished.count(), 1);
    QCOMPARE(runner.exitCode(), -1);
    QCOMPARE(runner.summary(), QStringLiteral("node не найден"));
    QVERIFY(runner.output().contains(QStringLiteral("CHUI_NODE")));
    QVERIFY(!runner.running());

    qputenv("PATH", savedPath);
    if (!savedNode.isEmpty())
        qputenv("CHUI_NODE", savedNode);
}

void TestNodeRunner::runsFile()
{
    if (NodeRunner::detectProgram().isEmpty())
        QSKIP("node нет в PATH");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString script = dir.filePath(QStringLiteral("tool.js"));
    QFile file(script);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("console.log('start');\nthrow new Error('boom');\n");
    file.close();

    NodeRunner runner;
    runner.setProjectRoot(dir.path());
    QSignalSpy started(&runner, &NodeRunner::started);
    QSignalSpy finished(&runner, &NodeRunner::finished);
    runner.runFile(script);
    QCOMPARE(started.count(), 1);
    QVERIFY(finished.wait(10000));

    QCOMPARE(runner.exitCode(), 1);
    QVERIFY2(runner.output().contains(QStringLiteral("start")), qPrintable(runner.output()));
    // Вывод stderr тоже в панели: каналы слиты, как у Python-раннера.
    QVERIFY2(runner.output().contains(QStringLiteral("Error: boom")), qPrintable(runner.output()));
    // Шапка панели — строка ошибки, а не только код: по ней видно, что упало.
    QCOMPARE(runner.summary(), QStringLiteral("Error: boom"));
    QVERIFY(runner.commandLine().endsWith(script));
    QVERIFY(!runner.running());
}

// ── Окно настроек: разделы ───────────────────────────────────────────────────
// Проверяется на тех же qml-файлах, что в приложении, и на настоящем окне
// (offscreen): Popup без окна не открывается, а сброс раздела живёт в onOpened,
// поэтому без открытия его не увидеть. Что смотрим: openSection (его зовут
// хуки отладочных снимков) открывает нужный раздел, обычное открытие — всегда
// первый, а стрелки и Tab листают список (раньше по нему ходили только мышью).
namespace {
struct SettingsWindow
{
    QQmlEngine engine;
    QQuickWindow window;
    QObject *dialog = nullptr;
    QVariantList sections;

    bool open()
    {
        // Контроллер в приложении приходит свойствами (Main → SettingsDialog →
        // страницы), и без него страницы показывают пустые черновики — именно
        // то, что нужно тесту разделов: ни lsp.ini, ни python.ini не читаются.
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral("import QtQuick\n"
                                           "import ChuiIde\n"
                                           "Item {\n"
                                           "    width: 900; height: 700\n"
                                           "    SettingsDialog { objectName: \"settingsDialog\" }\n"
                                           "}\n"),
                          QUrl());
        QQuickItem *root = qobject_cast<QQuickItem *>(component.create());
        if (!root) {
            qWarning("SettingsDialog: %s", qUtf8Printable(component.errorString()));
            return false;
        }
        root->setParentItem(window.contentItem());
        dialog = root->findChild<QObject *>(QStringLiteral("settingsDialog"));
        if (!dialog) {
            qWarning("SettingsDialog: окно не создалось");
            return false;
        }
        sections = dialog->property("sections").toList();
        window.resize(900, 700);
        window.show();
        QCoreApplication::processEvents();
        return true;
    }

    int currentSection() const { return dialog->property("currentSection").toInt(); }

    // Ключ выбранного раздела: именно его видят снаружи (снимки, отладка).
    QString currentKey() const
    {
        const int index = currentSection();
        if (index < 0 || index >= sections.size())
            return QString();
        return sections.at(index).toMap().value(QStringLiteral("key")).toString();
    }

    bool openSection(const QString &key)
    {
        const bool ok = QMetaObject::invokeMethod(dialog, "openSection",
                                                 Q_ARG(QVariant, key));
        QCoreApplication::processEvents();
        return ok;
    }
};
} // namespace

class TestSettingsDialog : public QObject
{
    Q_OBJECT

private slots:
    void opensOnRequestedSection();
    void plainOpenStartsAtFirstSection();
    void keyboardWalksSections();
};

void TestSettingsDialog::opensOnRequestedSection()
{
    SettingsWindow window;
    QVERIFY(window.open());
    QCOMPARE(window.sections.size(), 4);
    QCOMPARE(window.currentKey(), QStringLiteral("lsp"));

    // Хуки снимков зовут именно так: openSection(key) — и нужный раздел виден
    // сразу, без кликов. Неизвестный ключ — не ошибка, а первый раздел.
    QVERIFY(window.openSection(QStringLiteral("ai")));
    QCOMPARE(window.currentKey(), QStringLiteral("ai"));
    QVERIFY(window.openSection(QStringLiteral("python")));
    QCOMPARE(window.currentKey(), QStringLiteral("python"));
    // Четвёртый раздел — «Редактор»: шрифт, перенос строк и шаг отступа.
    QVERIFY(window.openSection(QStringLiteral("editor")));
    QCOMPARE(window.currentKey(), QStringLiteral("editor"));
    QVERIFY(window.openSection(QStringLiteral("нет-такого")));
    QCOMPARE(window.currentKey(), QStringLiteral("lsp"));
}

void TestSettingsDialog::plainOpenStartsAtFirstSection()
{
    SettingsWindow window;
    QVERIFY(window.open());
    QVERIFY(window.openSection(QStringLiteral("ai")));
    QCOMPARE(window.currentKey(), QStringLiteral("ai"));

    // Закрыли на AI и открыли заново через «Настройки…»/Ctrl+, (просто open):
    // окно показывает первый раздел, а не тот, на котором его закрыли.
    QVERIFY(QMetaObject::invokeMethod(window.dialog, "close"));
    QCoreApplication::processEvents();
    QVERIFY(QMetaObject::invokeMethod(window.dialog, "open"));
    QCoreApplication::processEvents();
    QCOMPARE(window.currentKey(), QStringLiteral("lsp"));
}

void TestSettingsDialog::keyboardWalksSections()
{
    SettingsWindow window;
    QVERIFY(window.open());
    QVERIFY(QMetaObject::invokeMethod(window.dialog, "open"));
    QCoreApplication::processEvents();
    QCOMPARE(window.currentKey(), QStringLiteral("lsp"));

    // Стрелки и Tab листают разделы, за края список не выходит.
    QTest::keyClick(&window.window, Qt::Key_Down);
    QCOMPARE(window.currentKey(), QStringLiteral("python"));
    QTest::keyClick(&window.window, Qt::Key_Down);
    QCOMPARE(window.currentKey(), QStringLiteral("ai"));
    QTest::keyClick(&window.window, Qt::Key_Down);
    QCOMPARE(window.currentKey(), QStringLiteral("editor"));
    QTest::keyClick(&window.window, Qt::Key_Down);
    QCOMPARE(window.currentKey(), QStringLiteral("editor"));
    QTest::keyClick(&window.window, Qt::Key_Up);
    QCOMPARE(window.currentKey(), QStringLiteral("ai"));
    QTest::keyClick(&window.window, Qt::Key_Backtab);
    QCOMPARE(window.currentKey(), QStringLiteral("python"));
    QTest::keyClick(&window.window, Qt::Key_Tab);
    QCOMPARE(window.currentKey(), QStringLiteral("ai"));
}

// Строки гамбургер-меню рисует один компонент на оба уровня — MenuList:
// верхний список разделов и подменю раздела. Проверяем, что записи доходят до
// строк (у раздела есть пункты — значит, угол подменю; у пункта — сочетание
// клавиш), и что высота списка считается по тем же строкам: по ней
// submenuPopup в Main.qml решает, влезает ли подменю в окно.
class TestMenuList : public QObject
{
    Q_OBJECT

private slots:
    void rowsComeFromItems();
};

void TestMenuList::rowsComeFromItems()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(
        QByteArrayLiteral("import QtQuick\n"
                          "import ChuiIde\n"
                          "MenuList {\n"
                          "    width: 240\n"
                          "    items: [\n"
                          "        { t: 'Файл', items: [{ t: 'Сохранить', k: 'Ctrl+S',"
                          " a: 'save' }] },\n"
                          "        { sep: true },\n"
                          "        { t: 'Выход', k: '', a: 'quit' }\n"
                          "    ]\n"
                          "}\n"),
        QUrl());
    QScopedPointer<QObject> object(component.create());
    QVERIFY2(object, qPrintable(component.errorString()));

    auto *item = qobject_cast<QQuickItem *>(object.data());
    QVERIFY(item);
    // Окно нужно настоящее: HoverHandler/TapHandler строк живут только в окне.
    QQuickWindow window;
    window.resize(320, 240);
    item->setParentItem(window.contentItem());
    window.show();
    QCoreApplication::processEvents();

    // Строки делегата, а не сам Repeater: он тоже ребёнок Column.
    QList<QQuickItem *> rows;
    for (QQuickItem *child : item->childItems()) {
        if (child->property("isSeparator").isValid())
            rows.append(child);
    }
    QCOMPARE(rows.size(), 3);

    // Раздел верхнего уровня: текст из записи, пункты — в items (угол подменю).
    QCOMPARE(rows.at(0)->property("label").toString(), QStringLiteral("Файл"));
    QVERIFY(rows.at(0)->property("hasSubmenu").toBool());
    QCOMPARE(rows.at(0)->height(), 28.0);

    // Разделитель ниже пункта и ничего не выбирает.
    QCOMPARE(rows.at(1)->height(), 9.0);
    QVERIFY(!rows.at(1)->property("selectable").toBool());

    // Пункт без пунктов внутри (в подменю такие) — без угла, без клавиши.
    QVERIFY(!rows.at(2)->property("hasSubmenu").toBool());
    QCOMPARE(rows.at(2)->property("keys").toString(), QString());

    // Высота списка — строки (28/9/28) плюс зазор 1 между ними.
    QCOMPARE(item->implicitHeight(), 28.0 + 1.0 + 9.0 + 1.0 + 28.0);

    // MenuList только сообщает о выборе: действие выполняет владелец меню
    // (root.runMenuAction в Main.qml), подменю раскрывает тоже он.
    QVERIFY(object->metaObject()->indexOfSignal("activated(QString)") >= 0);
    QVERIFY(object->metaObject()->indexOfSignal("submenuRequested(QVariant,QQuickItem*)") >= 0);
}

int main(int argc, char **argv)
{
    // Заглушка языкового сервера: тест сам себя перезапускает в этом режиме,
    // и процесс говорит по протоколу LSP вместо запуска GUI.
    if (qEnvironmentVariableIsSet("CHUI_LSP_STUB"))
        return runStubLspServer();

    // Без экрана: QClipboard на offscreen-платформе держит mime-данные в памяти.
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("chui_ide_tests"));
    // Снимки файлов (ai/FileHistory) — во временный каталог на весь прогон:
    // ctest не должен писать в боевую историю приложения, а каждый прогон
    // должен начинать с пустого места (иначе «снимок устарел» проверялся бы
    // на чужих файлах). Живёт до конца main — дольше всех тестов.
    QTemporaryDir historyDir;
    Q_ASSERT(historyDir.isValid());
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(historyDir.path()));
    // Настройки редактора (editor.ini) — тоже во временный файл на весь прогон:
    // без этого тесты форматирования читали бы боевой editor.ini разработчика
    // и отступ в них зависел бы от его настройки шага.
    QTemporaryDir editorIniDir;
    Q_ASSERT(editorIniDir.isValid());
    qputenv("CHUI_EDITOR_INI",
            QFile::encodeName(editorIniDir.filePath(QStringLiteral("editor.ini"))));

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
    {
        TestToolSchema schema;
        failed += QTest::qExec(&schema, argc, argv);
    }
    {
        TestProjectIndex index;
        failed += QTest::qExec(&index, argc, argv);
    }
    {
        TestUsage usage;
        failed += QTest::qExec(&usage, argc, argv);
    }
    {
        TestAiBalance balance;
        failed += QTest::qExec(&balance, argc, argv);
    }
    {
        TestFileTree fileTree;
        failed += QTest::qExec(&fileTree, argc, argv);
    }
    {
        TestGitStatus gitStatus;
        failed += QTest::qExec(&gitStatus, argc, argv);
    }
    {
        TestProjectReplace replace;
        failed += QTest::qExec(&replace, argc, argv);
    }
    {
        TestProjectSearchModel search;
        failed += QTest::qExec(&search, argc, argv);
    }
    {
        TestLsp lsp;
        failed += QTest::qExec(&lsp, argc, argv);
    }
    {
        TestLspSettings lspSettings;
        failed += QTest::qExec(&lspSettings, argc, argv);
    }
    {
        TestRuleHighlight rules;
        failed += QTest::qExec(&rules, argc, argv);
    }
    {
        TestSemanticHighlight highlight;
        failed += QTest::qExec(&highlight, argc, argv);
    }
    {
        TestDiagnosticUnderline underline;
        failed += QTest::qExec(&underline, argc, argv);
    }
    {
        TestAstHighlight ast;
        failed += QTest::qExec(&ast, argc, argv);
    }
    {
        TestDiagnostics diagnostics;
        failed += QTest::qExec(&diagnostics, argc, argv);
    }
    {
        TestModelCaps caps;
        failed += QTest::qExec(&caps, argc, argv);
    }
    {
        TestContextBudget budget;
        failed += QTest::qExec(&budget, argc, argv);
    }
    {
        TestChatController chat;
        failed += QTest::qExec(&chat, argc, argv);
    }
    {
        TestPromptCard card;
        failed += QTest::qExec(&card, argc, argv);
    }
    {
        TestFileIcons icons;
        failed += QTest::qExec(&icons, argc, argv);
    }
    {
        TestMarkdown markdown;
        failed += QTest::qExec(&markdown, argc, argv);
    }
    {
        TestChatTable table;
        failed += QTest::qExec(&table, argc, argv);
    }
    {
        TestVtScreen screen;
        failed += QTest::qExec(&screen, argc, argv);
    }
    {
        TestTerminalHistory history;
        failed += QTest::qExec(&history, argc, argv);
    }
    {
        TestTerminalTabs tabs;
        failed += QTest::qExec(&tabs, argc, argv);
    }
    {
        TestTerminalSearch terminalSearch;
        failed += QTest::qExec(&terminalSearch, argc, argv);
    }
    {
        TestWebTools web;
        failed += QTest::qExec(&web, argc, argv);
    }
    {
        TestPill pill;
        failed += QTest::qExec(&pill, argc, argv);
    }
    {
        TestSettingsDialog settingsDialog;
        failed += QTest::qExec(&settingsDialog, argc, argv);
    }
    {
        TestProjectPath paths;
        failed += QTest::qExec(&paths, argc, argv);
    }
    {
        TestDocumentIO documents;
        failed += QTest::qExec(&documents, argc, argv);
    }
    {
        TestCodeEditor codeEditor;
        failed += QTest::qExec(&codeEditor, argc, argv);
    }
    {
        TestChatFind chatFind;
        failed += QTest::qExec(&chatFind, argc, argv);
    }
    {
        TestEditorSettings editorSettings;
        failed += QTest::qExec(&editorSettings, argc, argv);
    }
    {
        TestPython python;
        failed += QTest::qExec(&python, argc, argv);
    }
    {
        TestNodeRunner node;
        failed += QTest::qExec(&node, argc, argv);
    }
    {
        TestMenuList menuList;
        failed += QTest::qExec(&menuList, argc, argv);
    }
#if defined(Q_OS_UNIX)
    {
        TestTerminalPty pty;
        failed += QTest::qExec(&pty, argc, argv);
    }
#endif
    return failed;
}

#include "chui_tests.moc"
