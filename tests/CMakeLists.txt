# Тесты chui_iDE. Один бинарник на все проверки: `ctest` в каталоге сборки
# запускает его целиком. Источники приложения линкуются напрямую, без
# библиотеки: тестам нужны ClipboardHelper и ChatImages, а не GUI.
add_executable(chui_tests
    # Проверки по темам, по файлу на тему (раньше был один файл на 25 тыс.
    # строк). Общие include — TestCommon.h, помощники — TestSupport.h, живые
    # фикстуры языковых серверов — LspFixtures.h, расписание — main.cpp.
    main.cpp
    ClipboardTests.cpp
    FileToolsTests.cpp
    AiTests.cpp
    ChatFeedTests.cpp
    ChatAgentTests.cpp
    ChatUiTests.cpp
    ProjectTests.cpp
    TerminalTests.cpp
    LspTests.cpp
    LspModelsTests.cpp
    HighlightTests.cpp
    DocumentTests.cpp
    EditorTests.cpp
    AppTests.cpp
    UiTests.cpp
    DriverTests.cpp
    WebTests.cpp
    TestCommon.h
    TestSupport.h
    LspFixtures.h
    TestRegistry.h
    ${CMAKE_SOURCE_DIR}/src/app/ClipboardHelper.cpp
    # Драйвер окна и его глаза (UiProbe): JSON-команды действий и осмотра
    # проверяются тестом на настоящем offscreen-окне.
    ${CMAKE_SOURCE_DIR}/src/app/UiProbe.cpp
    ${CMAKE_SOURCE_DIR}/src/app/WindowDriver.cpp
    # Права «только владелец»: те же 0600/0700, что у буфера, проверяются и у
    # истории разговоров и снимков правок.
    ${CMAKE_SOURCE_DIR}/src/app/PrivateFiles.cpp
    # Текст пути для копирования (путь / относительный / имя) — чистые строки.
    ${CMAKE_SOURCE_DIR}/src/app/PathText.cpp
    # Командная строка процесса одной строкой: нужно раннерам python/node и
    # настройкам LSP, которые тестовый бинарник тоже линкует.
    ${CMAKE_SOURCE_DIR}/src/app/CommandText.cpp
    # Файл настроек узла: путь с переопределением из окружения, каталог и
    # проверенная запись ini. Нужен всем восьми настроечным файлам, которые
    # тестовый бинарник линкует.
    ${CMAKE_SOURCE_DIR}/src/app/SettingsFile.cpp
    # Ссылки «файл:строка» в выводе: разбор строк gcc/ruff/pytest/traceback,
    # MSVC и стека node — без окна и без терминала.
    ${CMAKE_SOURCE_DIR}/src/app/OutputLinks.cpp
    # Ярлыки при русской раскладке: таблица ЙЦУКЕН → QWERTY и правила «когда
    # переводить» — чистые функции. Окно нужно только проводке: Shortcut и
    # Keys.onPressed должны увидеть латинскую клавишу вместо кириллической.
    ${CMAKE_SOURCE_DIR}/src/app/KeyboardLayout.cpp
    # Уведомления о ходе агента: правила «когда звонить» проверяются тестом,
    # показ подменяется — трей и D-Bus в тесте не нужны.
    ${CMAKE_SOURCE_DIR}/src/app/Notifier.cpp
    # Реестр команд: список для меню и палитры Ctrl+Shift+P. Поиск живёт в нём же,
    # поэтому «пустой запрос — все команды» и порядок подсказок проверяются
    # тестом без окна.
    ${CMAKE_SOURCE_DIR}/src/app/CommandRegistry.cpp
    # Палитра файлов: разбор префиксов `:`, `@`, `#`, отбор строк и
    # подсказки — без окна и без языкового сервера (дерево и поиск настоящие).
    ${CMAKE_SOURCE_DIR}/src/app/FilePaletteModel.cpp
    # Карта файла: одна на островок символов (Ctrl+Shift+O), крошки под вкладками
    # и закреплённую строку при прокрутке — отбор, цепочка крошек и границы
    # объявлений проверяются без окна и без сервера.
    ${CMAKE_SOURCE_DIR}/src/app/FileSymbolsModel.cpp
    # История сессии: недавние файлы и стек закрытых вкладок с местом каретки.
    # Проверяется без окна — как и палитры.
    ${CMAKE_SOURCE_DIR}/src/app/RecentFilesModel.cpp
    # Недавние проекты: правило MRU, потолок и чтение-запись
    # recent-projects.json — CHUI_RECENT_PROJECTS_JSON уводит файл в /tmp.
    ${CMAKE_SOURCE_DIR}/src/app/RecentProjects.cpp
    # Снимок сессии (hot exit): формат JSON, потолки, запись и чтение файла —
    # CHUI_SESSION_JSON уводит запись во временный каталог.
    # Стартовое окно: адрес и имя папки, открытие и создание проекта, история —
    # без окна, git и сети; CHUI_RECENT_PROJECTS_JSON уводит файл в /tmp.
    ${CMAKE_SOURCE_DIR}/src/app/StartScreen.cpp
    ${CMAKE_SOURCE_DIR}/src/app/SessionSnapshot.cpp
    # Состояние дерева проводника: раскладка по проектам, потолки и чтение-запись
    # tree.json — CHUI_TREE_JSON уводит файл во временный каталог.
    ${CMAKE_SOURCE_DIR}/src/app/TreeState.cpp
    # История поиска по файлу: порядок, потолки и чтение-запись find.json —
    # CHUI_FIND_JSON уводит файл во временный каталог.
    ${CMAKE_SOURCE_DIR}/src/app/FindHistory.cpp
    # Раскладка окна (проводник, редактор, чат) в layout.ini — CHUI_LAYOUT_INI
    # уводит файл во временный каталог.
    ${CMAKE_SOURCE_DIR}/src/app/LayoutState.cpp
    # «Вкладка против диска»: состояния (нет файла, одно и то же, отличия) и
    # строки диффа — сравнение и чтение диска без окна и без контроллера.
    ${CMAKE_SOURCE_DIR}/src/app/DiskDiffModel.cpp
    # Правка агента в самом редакторе: участки против снимка, приёмка по
    # кускам и «было/стало» — без окна, на настоящем CodeDocument.
    ${CMAKE_SOURCE_DIR}/src/app/EditReviewModel.cpp
    # Буфер правок из поиска и «Проблем»: участки, разбор по заголовкам,
    # запись по файлам — без окна, на настоящих файлах и CodeDocument.
    ${CMAKE_SOURCE_DIR}/src/app/MultiBufferModel.cpp
    # «История файла» (Local History): версии по времени на снимках FileHistory
    # — список, дифф и восстановление без окна.
    ${CMAKE_SOURCE_DIR}/src/app/LocalHistoryModel.cpp
    # Построчный дифф (patience) — чистая функция над двумя текстами.
    ${CMAKE_SOURCE_DIR}/src/document/LineDiff.cpp
    # Контроллер чата целиком: ask_user (карточка вопроса, ответ, таймаут)
    # проверяется на подменённом транспорте, без сети и без QML. Части
    # ChatController перечислены те же, что в корневом CMakeLists: распил
    # по темам — это отдельные TU, а класс один.
    ${CMAKE_SOURCE_DIR}/src/ai/ChatController.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatControllerFeed.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatControllerTurn.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatControllerContext.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatControllerLsp.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatControllerTools.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatControllerWeb.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatControllerThreads.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatControllerPrompt.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatControllerDebug.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/AiSettings.cpp
    # Перевёрнутая лента чата: строки модели контроллера снизу вверх
    # (BottomToTop) и роль sourceRow — настоящий номер записи.
    ${CMAKE_SOURCE_DIR}/src/ai/ChatFeedModel.cpp
    # Разметка ленты для WebEngine: тот же вход, что у делегатов, — модель
    # ленты, поэтому и в тестовом модуле тип должен быть виден QML.
    ${CMAKE_SOURCE_DIR}/src/ai/ChatFeedHtml.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/Markdown.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatImages.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatUsage.cpp
    # Бюджет контекста: окно модели, оценка токенов сообщений, сжатие вывода
    # команды и границы групп tool_call/tool_result — без сети и без модели.
    ${CMAKE_SOURCE_DIR}/src/ai/ContextBudget.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/AiBalance.cpp
    # Ghost-text: тело запроса, чистка ответа, пауза, отмена и поток SSE —
    # на подменённом транспорте, без сети.
    ${CMAKE_SOURCE_DIR}/src/ai/GhostTextClient.cpp
    # Правила подтверждений агента: виды совпадения и хранение «всегда» в ai.ini
    # — без окна и без сети.
    ${CMAKE_SOURCE_DIR}/src/ai/ApprovalRules.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ModelCaps.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/FileTools.cpp
    # Снимки прежней версии файла перед правкой (кнопка «вернуть как было»):
    # каталог истории подменяется CHUI_HISTORY_DIR — тесты не пишут в боевой.
    ${CMAKE_SOURCE_DIR}/src/ai/FileHistory.cpp
    # Правила проекта (AGENTS.md) и файлы разговоров — тем же путём, что в
    # приложении: проверяются без окна и без сети.
    ${CMAKE_SOURCE_DIR}/src/ai/ProjectRules.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatThreads.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ProjectIndex.cpp
    # Панель поиска по проекту: обёртка над индексом проверяется без QML —
    # роли строк, путь для перехода, победа последнего запроса.
    ${CMAKE_SOURCE_DIR}/src/project/ProjectSearchModel.cpp
    # Git-статус рабочего дерева: разбор `git status --porcelain=v1 -z`
    # и проводник (пометки строк, счётчик обновлений).
    ${CMAKE_SOURCE_DIR}/src/project/GitStatus.cpp
    ${CMAKE_SOURCE_DIR}/src/project/FileTreeModel.cpp
    # Замена по файлам проекта: план, кодировки, атомарная запись.
    ${CMAKE_SOURCE_DIR}/src/project/ProjectReplace.cpp
    # Границы проекта каноническими путями — общие у замены и файловых
    # инструментов (FileTools.cpp тоже линкуется в тесты).
    ${CMAKE_SOURCE_DIR}/src/project/ProjectPath.cpp
    # Правила .gitignore: шаблоны, отрицание, вложенные файлы и совпадение по
    # имени — чистые функции над временным деревом.
    ${CMAKE_SOURCE_DIR}/src/project/IgnoreRules.cpp
    # Языковые серверы: протокол проверяется на заглушке, которая говорит с
    # клиентом теми же рамками Content-Length (бинарник тестов сам себя
    # перезапускает с CHUI_LSP_STUB=1).
    ${CMAKE_SOURCE_DIR}/src/lsp/LspClient.cpp
    # Части клиента: запросы, разбор ответов и JSON протокола — те же исходники,
    # что у продукта, иначе тесты линковали бы не то, что работает в IDE.
    ${CMAKE_SOURCE_DIR}/src/lsp/LspClientRequests.cpp
    ${CMAKE_SOURCE_DIR}/src/lsp/LspClientResponses.cpp
    ${CMAKE_SOURCE_DIR}/src/lsp/LspJson.cpp
    ${CMAKE_SOURCE_DIR}/src/lsp/LspManager.cpp
    # Настройки серверов (lsp.ini): реестр языков, чтение и запись файла.
    ${CMAKE_SOURCE_DIR}/src/lsp/LspSettings.cpp
    ${CMAKE_SOURCE_DIR}/src/lsp/DiagnosticsModel.cpp
    # «Проблемы» деревом: заголовки папки и файла, фильтр и шаг F8 по видимым
    # строкам — без окна и без сервера.
    ${CMAKE_SOURCE_DIR}/src/lsp/DiagnosticsGroupsModel.cpp
    # «Кто это использует» (Shift+F12): строки ответа references — отбор,
    # порядок, путь от корня и текст строки без сервера и без окна.
    ${CMAKE_SOURCE_DIR}/src/lsp/ReferencesModel.cpp
    # «Определение в просмотре» (Alt+F12): цели ответа definition, отрывок
    # текста и причины, по которым отрывка нет — без окна и без сервера.
    ${CMAKE_SOURCE_DIR}/src/lsp/DefinitionPeekModel.cpp
    # Общий предок раннеров (процесс, вывод, «стоп»): без него ни Python, ни
    # Node в тестовом бинарнике не собрать.
    ${CMAKE_SOURCE_DIR}/src/app/ProcessRunner.cpp
    # Python: выбор интерпретатора (venv проекта, PATH) и разбор вывода pytest —
    # файлы и строки, без запуска процессов и окна.
    ${CMAKE_SOURCE_DIR}/src/python/PythonSettings.cpp
    ${CMAKE_SOURCE_DIR}/src/python/PythonRunner.cpp
    # Запуск js через node: та же панель «Вывод», что у Python. Проверяется
    # настоящим процессом — с поиском node в PATH и без него.
    ${CMAKE_SOURCE_DIR}/src/node/NodeRunner.cpp
    # Семантические токены ложатся в подсветку документа — проверяется по
    # форматам QTextLayout, а не глазами.
    ${CMAKE_SOURCE_DIR}/src/editor/CppHighlighter.cpp
    # Документ целиком: пауза перед разбором AST и выбор языка по расширению
    # проверяются на настоящем файле во временном каталоге.
    ${CMAKE_SOURCE_DIR}/src/document/CodeDocument.cpp
    # Вкладки: порядок активаций для Ctrl+Tab и строка по номеру — модели
    # довольно адресов документов, поэтому проверяется без окна.
    ${CMAKE_SOURCE_DIR}/src/document/DocumentModel.cpp
    # Шаг отступа редактора: один на Enter в C++, сдвиг выделения в QML и ширину
    # таба при рисовании. Раньше «4» стояло четырьмя копиями, а таб в файле
    # рисовался шириной Qt по умолчанию — проверяется без окна.
    ${CMAKE_SOURCE_DIR}/src/editor/CodeEditorItem.cpp
    # editor.ini: загрузка и запись с границами — через CHUI_EDITOR_INI, без окна.
    ${CMAKE_SOURCE_DIR}/src/editor/EditorSettings.cpp
    # Выделение → диапазон для форматирования: «какие строки уйдут серверу»
    # проверяется без окна и без clangd.
    ${CMAKE_SOURCE_DIR}/src/editor/FormatRange.cpp
    # Правки сервера в буфер: форматирование перед записью правит QTextDocument,
    # а не файл (на диске текст старее) — проверяется без окна.
    ${CMAKE_SOURCE_DIR}/src/editor/DocumentEdits.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/PromptOptions.cpp
    # Схема инструментов и правила к ней: цена в токенах замеряется тестом.
    ${CMAKE_SOURCE_DIR}/src/ai/ToolSchema.cpp
    # Сетевые инструменты: проверки адреса, разбор HTML/кодировки и формат
    # Instant Answer — чистые функции, проверяются без сети.
    ${CMAKE_SOURCE_DIR}/src/ai/WebTools.cpp
    # Браузер агента: рукопожатие и кадры WebSocket, флаги запуска Chrome и
    # формат снимка — чистые функции. Живой браузер в тесте — отдельно и
    # только если Chrome есть в PATH.
    ${CMAKE_SOURCE_DIR}/src/ai/WebSocket.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/BrowserTools.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/BrowserSession.cpp
    # Терминал: парсер экрана проверяется без PTY, процесс — с ним.
    ${CMAKE_SOURCE_DIR}/src/terminal/VtScreen.cpp
    ${CMAKE_SOURCE_DIR}/src/terminal/TerminalProcess.cpp
    # Накопитель команды из ввода и история команд по проектам: чистые
    # классы без PTY — проверяются байтами и файлом во временном каталоге.
    ${CMAKE_SOURCE_DIR}/src/terminal/CommandLineTracker.cpp
    ${CMAKE_SOURCE_DIR}/src/terminal/TerminalHistory.cpp
    ${CMAKE_SOURCE_DIR}/src/terminal/TerminalSession.cpp
    # Вкладки: сессии панели и их заголовки (оболочку поднимает QML).
    ${CMAKE_SOURCE_DIR}/src/terminal/TerminalTabs.cpp
    # Поиск по экрану и истории — чистые функции над VtScreen, без PTY.
    ${CMAKE_SOURCE_DIR}/src/terminal/TerminalSearch.cpp
)

target_include_directories(chui_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/app
    ${CMAKE_SOURCE_DIR}/src/ai
    ${CMAKE_SOURCE_DIR}/src/project
    ${CMAKE_SOURCE_DIR}/src/lsp
    ${CMAKE_SOURCE_DIR}/src/python
    ${CMAKE_SOURCE_DIR}/src/node
    ${CMAKE_SOURCE_DIR}/src/editor
    ${CMAKE_SOURCE_DIR}/src/document
    ${CMAKE_SOURCE_DIR}/src/terminal
)

# Отладочные входы моделей (ChatController::debug* и пропуск боевой сессии):
# в продукте их нет — тесты собирают те же исходники с тем же набором, что у
# смоука, иначе проверка ленты и карточек не собралась бы.
target_compile_definitions(chui_tests PRIVATE CHUI_DEBUG_HOOKS=1)

target_link_libraries(chui_tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Test
    # Notifier: иконка трея и balloon-уведомление (запасной путь без D-Bus).
    Qt6::Widgets
    # ChatController: HTTP к /chat/completions и пул агента для инструментов.
    Qt6::Network
    Qt6::Concurrent
    # file_skeleton: AST tree-sitter (если сборка с CHUI_WITH_TREE_SITTER).
    chui_skeleton
    # Роли слов для подсветки — тот же tree-sitter, разбор другого вида.
    chui_ast
    # Тот же строгий набор предупреждений, что у приложения.
    chui_warnings
)

# Вёрстка карточки вопроса проверяется живьём, а не скриншотом: те же QML-файлы
# собираются в модуль ChuiIde, который тест поднимает движком без окна
# (см. TestPromptCard). Файлы берутся из qml/ приложения — копий нет, поэтому
# разъехаться с боевой вёрсткой нечему.
find_package(Qt6 6.5 REQUIRED COMPONENTS Quick QuickControls2)
# Файлы берутся по абсолютному пути, поэтому каждому нужен alias: без него
# ресурс получает абсолютный путь и URL компонента в тесте с ним не совпадёт.
set(CHUI_TEST_QML_FILES
    ${CMAKE_SOURCE_DIR}/qml/ui/Theme.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/AppButton.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/AppScrollBar.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/PromptCard.qml
    # Карточка вызова инструмента, строка вопроса и тело ответа блоками
    # markdown: части панели чата вынесены в свои файлы (TestToolCallCard,
    # TestQuestionActions, TestMessageBody) — без них ChatPanel в тестовом
    # модуле не соберётся.
    ${CMAKE_SOURCE_DIR}/qml/chat/ToolCallCard.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/ThinkingCard.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/GroupCallCard.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/QuestionActions.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/MessageBody.qml
    # Лента снизу вверх: строки-делегаты (DelegateChooser по роли kind), их
    # оболочка, тело и мелкие части — без них ChatPanel не соберётся.
    # Сама лента — HTML-страница в WebEngine: без неё панель чата в тестовом
    # модуле не соберётся (ChatPanel ставит ChatWebFeed).
    ${CMAKE_SOURCE_DIR}/qml/chat/ChatWebFeed.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/FeedRow.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/FeedBody.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/FeedActionButton.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/FeedAttachmentChip.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/FeedUserRow.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/FeedAnswerRow.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/FeedStepRow.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/FeedPromptRow.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/FeedUsageRow.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/FeedNoticeRow.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/FeedErrorRow.qml
    # Поле ввода композера и список подсказок «/» и «@» (TestComposerInput,
    # TestComposerSuggest): тоже части панели чата.
    ${CMAKE_SOURCE_DIR}/qml/chat/ComposerInput.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/ComposerSuggest.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/Pill.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/PillIcon.qml
    ${CMAKE_SOURCE_DIR}/qml/chat/ChatTable.qml
    # Контекстное меню поля ввода: карточка подключает его своему TextArea,
    # без файлов AppMenu* модуль в тесте не соберётся.
    ${CMAKE_SOURCE_DIR}/qml/ui/AppMenu.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/AppMenuItem.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/AppMenuSeparator.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/AppTextContextMenu.qml
    # Окно настроек: разделы слева, страницы справа. Проверяется на тех же
    # файлах, что и в приложении (TestSettingsDialog): openSection, сброс на
    # первый раздел и листание стрелками/Tab — то, что иначе видно только
    # глазами по снимкам.
    ${CMAKE_SOURCE_DIR}/qml/ui/AppDialog.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/AppTextField.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/AppComboBox.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/AppSwitch.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/AppCheckBox.qml
    ${CMAKE_SOURCE_DIR}/qml/settings/SettingsDialog.qml
    ${CMAKE_SOURCE_DIR}/qml/settings/SettingsLspPage.qml
    ${CMAKE_SOURCE_DIR}/qml/settings/SettingsPythonPage.qml
    ${CMAKE_SOURCE_DIR}/qml/settings/SettingsAiPage.qml
    # Раздел «Редактор»: шаг отступа, шрифт и перенос — четвёртый лист окна.
    ${CMAKE_SOURCE_DIR}/qml/settings/SettingsEditorPage.qml
    # Панель «Проблемы»: быстрые правки к строке (TestDiagnostics). Корень
    # панели — Island, без него модуль в тесте не соберётся.
    ${CMAKE_SOURCE_DIR}/qml/ui/Island.qml
    ${CMAKE_SOURCE_DIR}/qml/panels/DiagnosticsPanel.qml
    # Панель «Ссылки» (Shift+F12): строки той же формы, что у поиска по проекту.
    ${CMAKE_SOURCE_DIR}/qml/panels/ReferencesPanel.qml
    # Иконка строки проводника: правила «расширение → значок» проверяются
    # экземпляром компонента (TestFileIcons), а не снимком дерева.
    ${CMAKE_SOURCE_DIR}/qml/ui/FileIcon.qml
    # Редактор кода: ширина таба и шаг отступа меряются у настоящего TextEdit
    # (TestCodeEditor) — ошибиться в них иначе видно только глазами. Панель
    # редактора нужна меню «Спросить об этом»: выделение и путь файла собирает она.
    ${CMAKE_SOURCE_DIR}/qml/panels/CodeEditorView.qml
    ${CMAKE_SOURCE_DIR}/qml/panels/EditorPane.qml
    # Панель чата: полоска поиска по переписке и чип выделения из меню
    # редактора (TestChatFind) — те же файлы, что в приложении.
    ${CMAKE_SOURCE_DIR}/qml/panels/ChatPanel.qml
    # Выпадающее меню окна: строки рисует MenuList (TestMenuList) — он же
    # второй уровень, подменю раздела. Угол подменю — общий Chevron.
    ${CMAKE_SOURCE_DIR}/qml/ui/Chevron.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/MenuList.qml
    # Палитра команд: строки берёт из реестра (свойство registry), поэтому
    # в тесте ей подсовывается настоящий CommandRegistry без всего окна.
    ${CMAKE_SOURCE_DIR}/qml/panels/CommandPalette.qml
    # Палитра файлов: строки — из FilePaletteModel (свойство model), так что
    # выбор строки проверяется без контроллера приложения.
    ${CMAKE_SOURCE_DIR}/qml/panels/FilePalette.qml
    # Островок карты файла (Ctrl+Shift+O): строки — из FileSymbolsModel (свойство
    # model), как у палитры файлов.
    ${CMAKE_SOURCE_DIR}/qml/panels/OutlinePanel.qml
    # Островок просмотра определения (Alt+F12): строки, отрывок и выбор цели —
    # из DefinitionPeekModel (свойство model), как у списка символов.
    ${CMAKE_SOURCE_DIR}/qml/panels/PeekPanel.qml
    # Окно «Вкладка и диск»: строки списка, подпись состояния и кнопка возврата —
    # проверяются с настоящей DiskDiffModel, как у палитры с её моделью.
    ${CMAKE_SOURCE_DIR}/qml/sheets/DiskDiffSheet.qml
    # Окно «История файла» (Local History): список версий, дифф выбранной и
    # кнопка восстановления — с настоящей LocalHistoryModel.
    ${CMAKE_SOURCE_DIR}/qml/sheets/FileHistorySheet.qml
    # Окно «Правила подтверждений»: список одобренного, кнопка «снять» и
    # форма добавления — на заглушке контроллера с теми же свойствами.
    ${CMAKE_SOURCE_DIR}/qml/sheets/ApprovalsSheet.qml
    # Панель проекта: раскрытие файла в дереве (TestRevealInTree) меряется по
    # строкам настоящего TreeView и настоящей FileTreeModel — иначе видно
    # только глазами, раскрылись ли родители.
    ${CMAKE_SOURCE_DIR}/qml/panels/ProjectPanel.qml
    # Полоса вкладок: контекстное меню копирования пути (TestCopyPath) —
    # вкладка, по которой щёлкнули, а не активная.
    ${CMAKE_SOURCE_DIR}/qml/panels/TabStrip.qml
    # Статусбар: имя вкладки с пометкой изменения и вид записи (TestStatusBar).
    # Иконки стадии хода (PhaseIcon) — его второй ряд; без них модуль не соберётся.
    ${CMAKE_SOURCE_DIR}/qml/panels/StatusBar.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/PhaseIcon.qml
    # Значок инструмента в шапке карточки вызова (ToolCallCard → ToolIcon);
    # карта «имя → файл» проверяется тестом (TestToolIcons).
    ${CMAKE_SOURCE_DIR}/qml/ui/ToolIcon.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/StepList.qml
    ${CMAKE_SOURCE_DIR}/qml/ui/StepRail.qml
)
foreach(_chui_qml IN LISTS CHUI_TEST_QML_FILES)
    get_filename_component(_chui_qml_name ${_chui_qml} NAME)
    set_source_files_properties(${_chui_qml} PROPERTIES QT_RESOURCE_ALIAS qml/${_chui_qml_name})
endforeach()
set_source_files_properties(${CMAKE_SOURCE_DIR}/qml/ui/Theme.qml
    PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(chui_tests
    URI ChuiIde
    VERSION 1.0
    QML_FILES ${CHUI_TEST_QML_FILES}
)
target_link_libraries(chui_tests PRIVATE Qt6::Quick Qt6::QuickControls2)

# Значки проводника — в тестовом ресурсе тоже: TestFileIcons сверяет, что
# каждое имя файла из карт FileIcon.qml есть в qrc. Опечатка в имени значка
# иначе видна только глазом (серый лист вместо цветного).
file(GLOB CHUI_TEST_ICONS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/qml/assets/*.svg)
qt_add_resources(chui_tests chui_icons
    PREFIX "/icons"
    BASE ${CMAKE_SOURCE_DIR}/qml/assets
    FILES ${CHUI_TEST_ICONS}
)

add_test(NAME chui_tests COMMAND chui_tests)

# Драйвер окна целиком, отдельным процессом: chui_smoke с --driver, сокет,
# клиент, сценарий и сверка кадра с эталоном. chui_tests проверяет WindowDriver
# в своём процессе, а здесь — проводку (tools/drive-run.py — тем же кодом, что
# ./run.sh --drive): сломанный сокет, клиент или сценарий иначе не поймать.
# Режим offscreen: X-дисплей для ctest не нужен (раскладка ОС и xdotool —
# ./run.sh --drive-x11, вручную).
find_program(CHUI_PYTHON3 NAMES python3)
if(TARGET chui_smoke AND CHUI_PYTHON3)
    add_test(NAME chui_drive_smoke
        COMMAND ${CHUI_PYTHON3} ${CMAKE_SOURCE_DIR}/tools/drive-run.py
                --app $<TARGET_FILE:chui_smoke>
                --root ${CMAKE_SOURCE_DIR}
                --scenario ${CMAKE_SOURCE_DIR}/tools/scenarios/smoke.jsonl
                --mode offscreen
                --log ${CMAKE_BINARY_DIR}/drive-ctest.log
                --compare smoke)
    set_tests_properties(chui_drive_smoke PROPERTIES TIMEOUT 240)

    # Отпечатки ленты чата: снимок против эталона. Это «глаза» вёрстки —
    # пиксельный дифф покажет, что именно поехало, если лента сдвинулась.
    # Эталоны снимаются тем же drive-run.py --update-baseline (см. run.sh).
    foreach(_feed_case chat-feed chat-feed-short)
        add_test(NAME chui_drive_${_feed_case}
            COMMAND ${CHUI_PYTHON3} ${CMAKE_SOURCE_DIR}/tools/drive-run.py
                    --app $<TARGET_FILE:chui_smoke>
                    --root ${CMAKE_SOURCE_DIR}
                    --scenario ${CMAKE_SOURCE_DIR}/tools/scenarios/${_feed_case}.jsonl
                    --mode offscreen
                    --log ${CMAKE_BINARY_DIR}/drive-ctest.log
                    --compare ${_feed_case})
        set_tests_properties(chui_drive_${_feed_case} PROPERTIES TIMEOUT 240)
    endforeach()

    # Флажки панелей в шапке: список, скрытие проводника и чата, возврат на
    # место. Эталона кадра нет — проверяется поведение (островки и их ширина).
    add_test(NAME chui_drive_panels
        COMMAND ${CHUI_PYTHON3} ${CMAKE_SOURCE_DIR}/tools/drive-run.py
                --app $<TARGET_FILE:chui_smoke>
                --root ${CMAKE_SOURCE_DIR}
                --scenario ${CMAKE_SOURCE_DIR}/tools/scenarios/panels.jsonl
                --mode offscreen
                --log ${CMAKE_BINARY_DIR}/drive-ctest.log)
    set_tests_properties(chui_drive_panels PROPERTIES TIMEOUT 240)
    endif()

    # «Глаза» и клиент драйвера без окна и без X: разбор сценария, эталоны по
    # режимам (offscreen/Xvfb), аргументы xdotool, ошибки без дисплея.
    if(CHUI_PYTHON3)
    add_test(NAME chui_drive_tools
        COMMAND ${CHUI_PYTHON3} ${CMAKE_SOURCE_DIR}/tests/tools/test-drive-tools.py)
    set_tests_properties(chui_drive_tools PROPERTIES TIMEOUT 60)
    endif()