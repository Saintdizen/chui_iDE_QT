// Точка входа тестов: подмена каталогов (история снимков, editor.ini) на
// временные и запуск классов по одному — в прежнем порядке. Сами проверки
// живут по файлам, здесь только расписание и заглушка языкового сервера.

#include "TestCommon.h"
#include "LspFixtures.h"
#include "TestRegistry.h"

int main(int argc, char **argv)
{
    // Заглушка языкового сервера: тест сам себя перезапускает в этом режиме,
    // и процесс говорит по протоколу LSP вместо запуска GUI.
    if (qEnvironmentVariableIsSet("CHUI_LSP_STUB"))
        return test_support::runStubLspServer();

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
    // Раскладка окна (layout.ini): тест Main.qml не должен оставлять
    // спрятанные панели в боевом файле разработчика.
    QTemporaryDir layoutIniDir;
    Q_ASSERT(layoutIniDir.isValid());
    qputenv("CHUI_LAYOUT_INI",
            QFile::encodeName(layoutIniDir.filePath(QStringLiteral("layout.ini"))));

    int failed = 0;
    failed += test_support::runTestClipboard(argc, argv);
    failed += test_support::runTestImageParts(argc, argv);
    failed += test_support::runTestPromptOptions(argc, argv);
    failed += test_support::runTestFileTools(argc, argv);
    failed += test_support::runTestToolSchema(argc, argv);
    failed += test_support::runTestProjectIndex(argc, argv);
    failed += test_support::runTestUsage(argc, argv);
    failed += test_support::runTestAiBalance(argc, argv);
    failed += test_support::runTestFileTree(argc, argv);
    failed += test_support::runTestTreeState(argc, argv);
    failed += test_support::runTestFindHistory(argc, argv);
    failed += test_support::runTestGitStatus(argc, argv);
    failed += test_support::runTestProjectReplace(argc, argv);
    failed += test_support::runTestProjectSearchModel(argc, argv);
    failed += test_support::runTestLsp(argc, argv);
    failed += test_support::runTestLspSettings(argc, argv);
    failed += test_support::runTestRuleHighlight(argc, argv);
    failed += test_support::runTestSemanticHighlight(argc, argv);
    failed += test_support::runTestDiagnosticUnderline(argc, argv);
    failed += test_support::runTestAstHighlight(argc, argv);
    failed += test_support::runTestDiagnostics(argc, argv);
    failed += test_support::runTestModelCaps(argc, argv);
    failed += test_support::runTestContextBudget(argc, argv);
    failed += test_support::runTestChatController(argc, argv);
    failed += test_support::runTestPromptCard(argc, argv);
    failed += test_support::runTestFileIcons(argc, argv);
    failed += test_support::runTestToolIcons(argc, argv);
    failed += test_support::runTestMarkdown(argc, argv);
    failed += test_support::runTestChatTable(argc, argv);
    failed += test_support::runTestToolCallCard(argc, argv);
    failed += test_support::runTestGroupCallCard(argc, argv);
    failed += test_support::runTestQuestionActions(argc, argv);
    failed += test_support::runTestMessageBody(argc, argv);
    failed += test_support::runTestChatFeedModel(argc, argv);
    failed += test_support::runTestFeedLook(argc, argv);
    failed += test_support::runTestComposerInput(argc, argv);
    failed += test_support::runTestComposerSuggest(argc, argv);
    failed += test_support::runTestVtScreen(argc, argv);
    failed += test_support::runTestTerminalHistory(argc, argv);
    failed += test_support::runTestTerminalTabs(argc, argv);
    failed += test_support::runTestTerminalSearch(argc, argv);
    failed += test_support::runTestWebTools(argc, argv);
    failed += test_support::runTestWebSocket(argc, argv);
    failed += test_support::runTestBrowserTools(argc, argv);
    failed += test_support::runTestBrowserSession(argc, argv);
    failed += test_support::runTestPill(argc, argv);
    failed += test_support::runTestSettingsDialog(argc, argv);
    failed += test_support::runTestProjectPath(argc, argv);
    failed += test_support::runTestSettingsFile(argc, argv);
    failed += test_support::runTestLayoutState(argc, argv);
    failed += test_support::runTestIgnoreRules(argc, argv);
    failed += test_support::runTestDocumentIO(argc, argv);
    failed += test_support::runTestSessionSnapshot(argc, argv);
    failed += test_support::runTestDocumentModel(argc, argv);
    failed += test_support::runTestReferences(argc, argv);
    failed += test_support::runTestDefinitionPeek(argc, argv);
    failed += test_support::runTestFileSymbols(argc, argv);
    failed += test_support::runTestTabStrip(argc, argv);
    failed += test_support::runTestStatusBar(argc, argv);
    failed += test_support::runTestCodeEditor(argc, argv);
    failed += test_support::runTestFindReplaceHistory(argc, argv);
    failed += test_support::runTestFormatRange(argc, argv);
    failed += test_support::runTestDocumentEdits(argc, argv);
    failed += test_support::runTestChatFind(argc, argv);
    failed += test_support::runTestEditorSettings(argc, argv);
    failed += test_support::runTestPython(argc, argv);
    failed += test_support::runTestNodeRunner(argc, argv);
    failed += test_support::runTestMenuList(argc, argv);
    failed += test_support::runTestCommandRegistry(argc, argv);
    failed += test_support::runTestFilePalette(argc, argv);
    failed += test_support::runTestRecentFiles(argc, argv);
    failed += test_support::runTestRecentProjects(argc, argv);
    failed += test_support::runTestStartScreen(argc, argv);
    failed += test_support::runTestDiskDiff(argc, argv);
    failed += test_support::runTestEditReview(argc, argv);
    failed += test_support::runTestMultiBuffer(argc, argv);
    failed += test_support::runTestLocalHistory(argc, argv);
    failed += test_support::runTestGhostText(argc, argv);
    failed += test_support::runTestApprovalRules(argc, argv);
    failed += test_support::runTestRevealInTree(argc, argv);
    failed += test_support::runTestCopyPath(argc, argv);
    failed += test_support::runTestOutputLinks(argc, argv);
    failed += test_support::runTestKeyboardLayout(argc, argv);
    failed += test_support::runTestWindowDriver(argc, argv);
#if defined(Q_OS_UNIX)
    failed += test_support::runTestTerminalPty(argc, argv);
#endif
    return failed;
}
