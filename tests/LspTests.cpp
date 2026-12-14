// Языковые серверы: рамки протокола, рукопожатие, ответы на запросы сервера,
// диагностика и семантические токены — на заглушке, которая говорит теми же
// Content-Length (бинарник тестов перезапускает сам себя), плюс настройки
// серверов в lsp.ini и живые прогоны с CHUI_LSP_LIVE=1.

#include "TestCommon.h"
#include "TestSupport.h"
#include "LspFixtures.h"

using namespace test_support;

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
    // Ctrl+F12 и Ctrl+Alt+F12: реализация и тип символа.
    void implementationAndTypeDefinitionRoundTrip();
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
    // Файл вне корня проекта: свой сервер, второй по счёту, со своим статусом.
    void managerServesFileOutsideRoot();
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
    // Реализация и тип — тот же случай: bool и объект с опциями дают одно
    // «умеет», а без признака редактор не спросил бы.
    QVERIFY(client.supportsImplementation());
    QVERIFY(client.supportsTypeDefinition());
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

// Реализация (Ctrl+F12) и тип (Ctrl+Alt+F12): у сервера спрашивают разные
// методы, а ответ того же вида, что у определения. Сигналы разные — перепутать
// реализацию с определением нельзя, и островок Alt+F12 чужого ответа не ждёт.
void TestLsp::implementationAndTypeDefinitionRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("i.qml"), QByteArrayLiteral("int foo = 1;\n"));
    QVERIFY(!path.isEmpty());

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    LspClient client;
    LspClient::ServerConfig config;
    config.program = QCoreApplication::applicationFilePath();
    config.languageId = QStringLiteral("test");

    QSignalSpy readySpy(&client, &LspClient::ready);
    QSignalSpy implementationSpy(&client, &LspClient::implementationResult);
    QSignalSpy typeSpy(&client, &LspClient::typeDefinitionResult);
    QSignalSpy definitionSpy(&client, &LspClient::definitionResult);
    QVERIFY(client.start(config, dir.path()));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
    client.openDocument(path, QStringLiteral("int foo = 1;\n"));

    client.requestImplementation(path, 1, 4);
    QTRY_COMPARE_WITH_TIMEOUT(implementationSpy.count(), 1, 10000);
    QCOMPARE(implementationSpy.at(0).at(0).toString(), path);
    // Позицию вопроса клиент возвращает ту же: по ней видно, про какое место
    // ответ, если нажали уже в другом месте.
    QCOMPARE(implementationSpy.at(0).at(1).toInt(), 1);
    QCOMPARE(implementationSpy.at(0).at(2).toInt(), 4);
    const QVariantList targets = implementationSpy.at(0).at(3).toList();
    QCOMPARE(targets.size(), 1);
    QCOMPARE(targets.first().toMap().value(QStringLiteral("line")).toInt(), 5);

    // Тип — своим сигналом: ответ на реализацию не считается ответом на тип.
    client.requestTypeDefinition(path, 1, 4);
    QTRY_COMPARE_WITH_TIMEOUT(typeSpy.count(), 1, 10000);
    QCOMPARE(typeSpy.at(0).at(3).toList().first().toMap().value(QStringLiteral("line")).toInt(), 7);
    QCOMPARE(implementationSpy.count(), 1);
    QCOMPARE(definitionSpy.count(), 0);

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

// Файл вне корня проекта: индекс проекта про него ничего не знает, поэтому его
// обслуживает второй сервер того же языка с корнем в каталоге этого файла. Оба
// сервера живут одновременно: чужой файл не гасит сервер проекта.
void TestLsp::managerServesFileOutsideRoot()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inside = writeFile(dir, QStringLiteral("p.qml"), QByteArrayLiteral("One\n"));
    QVERIFY(!inside.isEmpty());
    useTempLspSettings(dir);

    // Чужой файл — в другом временном каталоге: он вне корня проекта.
    QTemporaryDir outside;
    QVERIFY(outside.isValid());
    const QString foreign =
        writeFile(outside, QStringLiteral("чужой.qml"), QByteArrayLiteral("One\n"));
    QVERIFY(!foreign.isEmpty());
    QVERIFY(!ProjectPath::inside(dir.path(), foreign));

    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());
    LspManager manager;
    manager.setProjectRoot(dir.path());
    QSignalSpy diagnosticsSpy(&manager, &LspManager::diagnostics);
    QSignalSpy statusSpy(&manager, &LspManager::statusChanged);

    // Файл проекта — первый сервер, как и раньше. Готовность — после
    // initialize, поэтому ждём состояния, а не только запуска процесса.
    QVERIFY(manager.prepareDocument(inside));
    QTRY_COMPARE_WITH_TIMEOUT(manager.serverState(inside), QStringLiteral("ready"), 10000);
    QCOMPARE(manager.runningCount(), 1);

    // Чужой файл — второй сервер: не «языка нет», а своя сессия. Готовность
    // у неё своя: второй сервер отвечает на initialize отдельно от первого.
    QVERIFY(manager.prepareDocument(foreign));
    QTRY_COMPARE_WITH_TIMEOUT(manager.serverState(foreign), QStringLiteral("ready"), 10000);
    QCOMPARE(manager.runningCount(), 2);
    QCOMPARE(manager.serverState(inside), QStringLiteral("ready"));
    // Признаки сервера спрашиваются у того, кто обслуживает файл.
    QVERIFY(manager.supportsReferences(foreign));

    // По обоим файлам пришла диагностика: чужая сессия получила свой didOpen.
    QTRY_VERIFY_WITH_TIMEOUT(diagnosticsSpy.count() >= 2, 10000);
    QStringList paths;
    for (const QVariantList &args : std::as_const(diagnosticsSpy))
        paths.append(args.at(0).toString());
    QVERIFY2(paths.contains(inside), qPrintable(paths.join(QLatin1String(","))));
    QVERIFY2(paths.contains(foreign), qPrintable(paths.join(QLatin1String(","))));

    // В статусе вторая сессия подписана каталогом, а не тем же словом «qml».
    QStringList statuses;
    for (const QVariantList &args : std::as_const(statusSpy))
        statuses.append(args.at(0).toString());
    QVERIFY2(statuses.contains(QStringLiteral("LSP qml: работает")),
             qPrintable(statuses.join(QLatin1String(" / "))));
    QVERIFY2(statuses.contains(QStringLiteral("LSP qml (вне корня: %1): работает")
                                   .arg(QFileInfo(outside.path()).fileName())),
             qPrintable(statuses.join(QLatin1String(" / "))));

    // Закрытие чужого документа гасит только его сессию, проект не трогает.
    manager.closeDocument(foreign);
    QCOMPARE(manager.openDocuments(), QStringList{inside});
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
    // Реализация и тип идут той же дорогой через менеджер: признаки — у той
    // сессии, что открыла документ, ответ — своим сигналом, а не definition.
    QVERIFY(manager.supportsImplementation(path));
    QVERIFY(manager.supportsTypeDefinition(path));
    QSignalSpy implementationSpy(&manager, &LspManager::implementation);
    QSignalSpy typeSpy(&manager, &LspManager::typeDefinition);
    manager.requestImplementation(path, 3, 1);
    QTRY_COMPARE_WITH_TIMEOUT(implementationSpy.count(), 1, 10000);
    QCOMPARE(implementationSpy.at(0).at(0).toString(), path);
    QCOMPARE(implementationSpy.at(0)
                 .at(3)
                 .toList()
                 .first()
                 .toMap()
                 .value(QStringLiteral("line"))
                 .toInt(),
             5);
    manager.requestTypeDefinition(path, 3, 1);
    QTRY_COMPARE_WITH_TIMEOUT(typeSpy.count(), 1, 10000);
    QCOMPARE(typeSpy.at(0).at(3).toList().first().toMap().value(QStringLiteral("line")).toInt(), 7);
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

    // Уведомление о файле: диагностики по неоткрытому документу нет.
    manager.notifyFilesChanged(QStringList{never});

    // Правка в памяти снимает ошибку: пустой список — тоже ответ сервера.
    // Ждём события, а не времени: сервер разбирает сообщения в порядке прихода,
    // поэтому публикация по правке открытого файла приходит уже после
    // уведомления о чужом — она и есть барьер. Сон в три секунды под нагрузкой
    // давал ложный PASS: «ничего не пришло» значило «ещё не успело».
    manager.updateDocument(path, QStringLiteral("print(1)\n"));
    QTRY_VERIFY_WITH_TIMEOUT(byPath.value(path).isEmpty(), 60000);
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

    // Уведомление о файле без didOpen: диагностики по нему нет.
    manager.notifyFilesChanged(QStringList{never});

    // Правка агента для открытого файла: LspManager перечитывает диск и шлёт
    // didChange + didSave, ошибка уходит без переоткрытия документа. Это же и
    // барьер вместо сна в три секунды: сервер разбирает сообщения в порядке
    // прихода, поэтому публикация по правке идёт после уведомления о чужом.
    // Сон под нагрузкой давал ложный PASS — «ничего не пришло» значило «ещё не
    // успело».
    QVERIFY(!writeFile(dir, QStringLiteral("A.qml"),
                       QByteArrayLiteral("import QtQuick\n\nItem {\n    width: 1\n}\n"))
                 .isEmpty());
    manager.notifyFilesChanged(QStringList{open});
    QTRY_VERIFY_WITH_TIMEOUT(byPath.value(open).isEmpty(), 60000);
    QVERIFY2(byPath.value(never).isEmpty(),
             "qmlls начал линтовать неоткрытые файлы: пункт в TASKS.md пора снять");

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
                  QVariantMap{
                      {QStringLiteral("line"), item.value(QStringLiteral("line"))},
                      {QStringLiteral("character"), item.value(QStringLiteral("character"))}}},
                 {QStringLiteral("end"),
                  QVariantMap{
                      {QStringLiteral("line"), item.value(QStringLiteral("endLine"))},
                      {QStringLiteral("character"), item.value(QStringLiteral("endCharacter"))}}}}},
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
    client.changeDocument(
        path, QVector<LspClient::TextChange>{LspClient::TextChange{counted + 1, 1, QString()}});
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
    // Строка аргументов для ini и обратно — тем же разбором, что читает файл.
    void commandLineRoundTrip();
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

void TestLspSettings::commandLineRoundTrip()
{
    // Строка аргументов из ini и обратно: собирает CommandText::join, разбирает
    // QProcess::splitCommand — тот же разбор, что у настроек сервера. Аргумент с
    // пробелом обязан вернуться целым, иначе сохранённый сервер не запустится.
    const QStringList arguments{QStringLiteral("--no-cmake-calls"), QStringLiteral("--build dir")};
    const QString line = CommandText::join(QStringLiteral("qmlls"), arguments);
    QCOMPARE(line, QStringLiteral("qmlls --no-cmake-calls \"--build dir\""));
    QCOMPARE(QProcess::splitCommand(line),
             QStringList({QStringLiteral("qmlls"), QStringLiteral("--no-cmake-calls"),
                          QStringLiteral("--build dir")}));

    // А вот два случая разбор теряет — и терял до выделения общего места
    // (копии квотировали так же). Фиксируем как есть: пустой аргумент
    // splitCommand выбрасывает, а кавычку внутри аргумента закрывает без
    // экранирования. Починится своим разбором ini, а не квотированием.
    QCOMPARE(QProcess::splitCommand(
                 CommandText::join({QStringLiteral("a"), QString(), QStringLiteral("b")})),
             QStringList({QStringLiteral("a"), QStringLiteral("b")}));
    QCOMPARE(QProcess::splitCommand(CommandText::join({QStringLiteral("--define=N=\"x y\"")})),
             QStringList({QStringLiteral("--define=N=\\x"), QStringLiteral("y\\")}));

    // Одна программа без аргументов — без хвостового пробела: строка уходит в
    // шапку панели «Вывод» и читается глазами.
    QCOMPARE(CommandText::join(QStringLiteral("qmlls"), {}), QStringLiteral("qmlls"));
    // Аргумент без пробелов не берётся в кавычки: флаги читаются как в терминале.
    QCOMPARE(CommandText::join({QStringLiteral("--stdio")}), QStringLiteral("--stdio"));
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

// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestLsp(int argc, char **argv)
{
    TestLsp test;
    return QTest::qExec(&test, argc, argv);
}

int runTestLspSettings(int argc, char **argv)
{
    TestLspSettings test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "LspTests.moc"
