// Запуск тестов по классам: один класс — одна функция, у каждой свой файл.
// Список тот же, что у main, поэтому новый класс появляется в двух местах
// (раньше — в одном огромном файле).
#pragma once

namespace test_support {
int runTestClipboard(int argc, char **argv);
int runTestImageParts(int argc, char **argv);
int runTestPromptOptions(int argc, char **argv);
int runTestFileTools(int argc, char **argv);
int runTestToolSchema(int argc, char **argv);
int runTestProjectIndex(int argc, char **argv);
int runTestUsage(int argc, char **argv);
int runTestAiBalance(int argc, char **argv);
int runTestFileTree(int argc, char **argv);
int runTestTreeState(int argc, char **argv);
int runTestFindHistory(int argc, char **argv);
int runTestGitStatus(int argc, char **argv);
int runTestProjectReplace(int argc, char **argv);
int runTestProjectSearchModel(int argc, char **argv);
int runTestLsp(int argc, char **argv);
int runTestLspSettings(int argc, char **argv);
int runTestRuleHighlight(int argc, char **argv);
int runTestSemanticHighlight(int argc, char **argv);
int runTestDiagnosticUnderline(int argc, char **argv);
int runTestAstHighlight(int argc, char **argv);
int runTestDiagnostics(int argc, char **argv);
int runTestModelCaps(int argc, char **argv);
int runTestContextBudget(int argc, char **argv);
int runTestChatController(int argc, char **argv);
// Правки файлов и откаты: форматирование, диагностика, «вернуть как было»,
// точка стопа, ревизия правок хода (ChatAgentEditTests.cpp).
int runTestChatEdits(int argc, char **argv);
// Пачки вызовов шага, правка вопроса и «ещё раз» (ChatAgentBatchTests.cpp).
int runTestChatBatch(int argc, char **argv);
// Подтверждения агента и браузер (ChatAgentApprovalTests.cpp).
int runTestChatApproval(int argc, char **argv);
// Сетевые инструменты агента: web_answer и web_fetch (ChatAgentWebTests.cpp).
int runTestChatWebTools(int argc, char **argv);
// Контекст хода: ужимание старых выводов и аргументов, потолок пачки, окно
// истории по токенам, блок контекста на поздних шагах (ChatAgentContextTests.cpp).
int runTestChatContext(int argc, char **argv);
int runTestFileIcons(int argc, char **argv);
int runTestMarkdown(int argc, char **argv);
// Лента снизу вверх: перевёрнутая модель контроллера (ChatFeedModel),
// HTML-разметка строк (ChatFeedHtml) и значки её шапок.
int runTestChatFeedModel(int argc, char **argv);
// Поле ввода композера и список подсказок «/» и «@» — тоже части панели.
int runTestComposerInput(int argc, char **argv);
int runTestComposerSuggest(int argc, char **argv);
int runTestVtScreen(int argc, char **argv);
int runTestTerminalHistory(int argc, char **argv);
int runTestTerminalTabs(int argc, char **argv);
int runTestTerminalSearch(int argc, char **argv);
int runTestWebTools(int argc, char **argv);
int runTestWebSocket(int argc, char **argv);
int runTestBrowserTools(int argc, char **argv);
int runTestBrowserSession(int argc, char **argv);
int runTestPill(int argc, char **argv);
int runTestSettingsDialog(int argc, char **argv);
// Общий шаг колеса: обёртки прокрутки читают Theme.scrollWheelLines.
int runTestWheelStep(int argc, char **argv);
int runTestProjectPath(int argc, char **argv);
// Файл настроек узла: путь из окружения, каталог и проверенная запись ini.
int runTestSettingsFile(int argc, char **argv);
// Раскладка окна (layout.ini): флажки панелей в шапке переживают перезапуск.
int runTestLayoutState(int argc, char **argv);
int runTestIgnoreRules(int argc, char **argv);
int runTestDocumentIO(int argc, char **argv);
int runTestSessionSnapshot(int argc, char **argv);
int runTestDocumentModel(int argc, char **argv);
int runTestReferences(int argc, char **argv);
int runTestDefinitionPeek(int argc, char **argv);
int runTestFileSymbols(int argc, char **argv);
int runTestTabStrip(int argc, char **argv);
int runTestStatusBar(int argc, char **argv);
int runTestCodeEditor(int argc, char **argv);
// Поле «Заменить на…»: прошлая замена и листание списка замен.
int runTestFindReplaceHistory(int argc, char **argv);
int runTestFormatRange(int argc, char **argv);
int runTestDocumentEdits(int argc, char **argv);
int runTestChatFind(int argc, char **argv);
int runTestEditorSettings(int argc, char **argv);
int runTestPython(int argc, char **argv);
int runTestNodeRunner(int argc, char **argv);
int runTestMenuList(int argc, char **argv);
int runTestCommandRegistry(int argc, char **argv);
int runTestFilePalette(int argc, char **argv);
int runTestRecentFiles(int argc, char **argv);
// Недавние проекты (recent-projects.json): MRU, потолок и чтение-запись.
int runTestRecentProjects(int argc, char **argv);
// Стартовое окно: адрес и имя папки, открытие и создание проекта, история.
int runTestStartScreen(int argc, char **argv);
int runTestDiskDiff(int argc, char **argv);
// Правка агента в самом редакторе: участки, приёмка по кускам, «было/стало».
int runTestEditReview(int argc, char **argv);
// Буфер правок из поиска и «Проблем»: участки, разбор заголовков и запись.
int runTestMultiBuffer(int argc, char **argv);
// «История файла» (Local History): версии по времени, дифф и восстановление.
int runTestLocalHistory(int argc, char **argv);
// Ghost-text: предсказание продолжения строки моделью — пауза, отмена, SSE.
int runTestGhostText(int argc, char **argv);
// Правила подтверждений агента: виды совпадения и хранение «всегда» в ai.ini.
int runTestApprovalRules(int argc, char **argv);
int runTestRevealInTree(int argc, char **argv);
int runTestCopyPath(int argc, char **argv);
int runTestOutputLinks(int argc, char **argv);
int runTestKeyboardLayout(int argc, char **argv);
// Драйвер окна: действия пользователя и осмотр вида — JSON-команды над
// настоящим offscreen-окном (и один заход через локальный сокет).
int runTestWindowDriver(int argc, char **argv);
int runTestTerminalPty(int argc, char **argv);
// Дисциплина токенов темы: жёсткие цвета в qml — только в Theme.qml.
int runTestThemeDiscipline(int argc, char **argv);
} // namespace test_support
