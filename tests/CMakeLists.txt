# Тесты chui_iDE. Один бинарник на все проверки: `ctest` в каталоге сборки
# запускает его целиком. Источники приложения линкуются напрямую, без
# библиотеки: тестам нужны ClipboardHelper и ChatImages, а не GUI.
add_executable(chui_tests
    chui_tests.cpp
    ${CMAKE_SOURCE_DIR}/src/app/ClipboardHelper.cpp
    # Уведомления о ходе агента: правила «когда звонить» проверяются тестом,
    # показ подменяется — трей и D-Bus в тесте не нужны.
    ${CMAKE_SOURCE_DIR}/src/app/Notifier.cpp
    # Контроллер чата целиком: ask_user (карточка вопроса, ответ, таймаут)
    # проверяется на подменённом транспорте, без сети и без QML.
    ${CMAKE_SOURCE_DIR}/src/ai/ChatController.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/AiSettings.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/Markdown.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatImages.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatUsage.cpp
    # Бюджет контекста: окно модели, оценка токенов сообщений, сжатие вывода
    # команды и границы групп tool_call/tool_result — без сети и без модели.
    ${CMAKE_SOURCE_DIR}/src/ai/ContextBudget.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/AiBalance.cpp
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
    # Языковые серверы: протокол проверяется на заглушке, которая говорит с
    # клиентом теми же рамками Content-Length (бинарник тестов сам себя
    # перезапускает с CHUI_LSP_STUB=1).
    ${CMAKE_SOURCE_DIR}/src/lsp/LspClient.cpp
    ${CMAKE_SOURCE_DIR}/src/lsp/LspManager.cpp
    # Настройки серверов (lsp.ini): реестр языков, чтение и запись файла.
    ${CMAKE_SOURCE_DIR}/src/lsp/LspSettings.cpp
    ${CMAKE_SOURCE_DIR}/src/lsp/DiagnosticsModel.cpp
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
    # Шаг отступа редактора: один на Enter в C++, сдвиг выделения в QML и ширину
    # таба при рисовании. Раньше «4» стояло четырьмя копиями, а таб в файле
    # рисовался шириной Qt по умолчанию — проверяется без окна.
    ${CMAKE_SOURCE_DIR}/src/editor/CodeEditorItem.cpp
    # editor.ini: загрузка и запись с границами — через CHUI_EDITOR_INI, без окна.
    ${CMAKE_SOURCE_DIR}/src/editor/EditorSettings.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/PromptOptions.cpp
    # Схема инструментов и правила к ней: цена в токенах замеряется тестом.
    ${CMAKE_SOURCE_DIR}/src/ai/ToolSchema.cpp
    # Сетевые инструменты: проверки адреса, разбор HTML/кодировки и формат
    # Instant Answer — чистые функции, проверяются без сети.
    ${CMAKE_SOURCE_DIR}/src/ai/WebTools.cpp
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
    ${CMAKE_SOURCE_DIR}/qml/Theme.qml
    ${CMAKE_SOURCE_DIR}/qml/AppButton.qml
    ${CMAKE_SOURCE_DIR}/qml/PromptCard.qml
    ${CMAKE_SOURCE_DIR}/qml/Pill.qml
    ${CMAKE_SOURCE_DIR}/qml/PillIcon.qml
    ${CMAKE_SOURCE_DIR}/qml/ChatTable.qml
    # Контекстное меню поля ввода: карточка подключает его своему TextArea,
    # без файлов AppMenu* модуль в тесте не соберётся.
    ${CMAKE_SOURCE_DIR}/qml/AppMenu.qml
    ${CMAKE_SOURCE_DIR}/qml/AppMenuItem.qml
    ${CMAKE_SOURCE_DIR}/qml/AppMenuSeparator.qml
    ${CMAKE_SOURCE_DIR}/qml/AppTextContextMenu.qml
    # Окно настроек: разделы слева, страницы справа. Проверяется на тех же
    # файлах, что и в приложении (TestSettingsDialog): openSection, сброс на
    # первый раздел и листание стрелками/Tab — то, что иначе видно только
    # глазами по снимкам.
    ${CMAKE_SOURCE_DIR}/qml/AppDialog.qml
    ${CMAKE_SOURCE_DIR}/qml/AppTextField.qml
    ${CMAKE_SOURCE_DIR}/qml/SettingsDialog.qml
    ${CMAKE_SOURCE_DIR}/qml/SettingsLspPage.qml
    ${CMAKE_SOURCE_DIR}/qml/SettingsPythonPage.qml
    ${CMAKE_SOURCE_DIR}/qml/SettingsAiPage.qml
    # Раздел «Редактор»: шаг отступа, шрифт и перенос — четвёртый лист окна.
    ${CMAKE_SOURCE_DIR}/qml/SettingsEditorPage.qml
    # Панель «Проблемы»: быстрые правки к строке (TestDiagnostics). Корень
    # панели — Island, без него модуль в тесте не соберётся.
    ${CMAKE_SOURCE_DIR}/qml/Island.qml
    ${CMAKE_SOURCE_DIR}/qml/DiagnosticsPanel.qml
    # Иконка строки проводника: правила «расширение → значок» проверяются
    # экземпляром компонента (TestFileIcons), а не снимком дерева.
    ${CMAKE_SOURCE_DIR}/qml/FileIcon.qml
    # Редактор кода: ширина таба и шаг отступа меряются у настоящего TextEdit
    # (TestCodeEditor) — ошибиться в них иначе видно только глазами. Панель
    # редактора нужна меню «Спросить об этом»: выделение и путь файла собирает она.
    ${CMAKE_SOURCE_DIR}/qml/CodeEditorView.qml
    ${CMAKE_SOURCE_DIR}/qml/EditorPane.qml
    # Панель чата: полоска поиска по переписке и чип выделения из меню
    # редактора (TestChatFind) — те же файлы, что в приложении.
    ${CMAKE_SOURCE_DIR}/qml/ChatPanel.qml
    # Выпадающее меню окна: строки рисует MenuList (TestMenuList) — он же
    # второй уровень, подменю раздела. Угол подменю — общий Chevron.
    ${CMAKE_SOURCE_DIR}/qml/Chevron.qml
    ${CMAKE_SOURCE_DIR}/qml/MenuList.qml
)
foreach(_chui_qml IN LISTS CHUI_TEST_QML_FILES)
    get_filename_component(_chui_qml_name ${_chui_qml} NAME)
    set_source_files_properties(${_chui_qml} PROPERTIES QT_RESOURCE_ALIAS qml/${_chui_qml_name})
endforeach()
set_source_files_properties(${CMAKE_SOURCE_DIR}/qml/Theme.qml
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
