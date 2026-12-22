cmake_minimum_required(VERSION 3.21)

project(chui_ide
    VERSION 0.1.0
    DESCRIPTION "chui_iDE — Qt/QML code editor"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# clangd без флагов компиляции не видит ни Qt, ни STL: build/compile_commands.json
# он находит сам (вверх по дереву и в подкаталоге build/), а вот создаёт его CMake.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

# Предупреждения компилятора для наших исходников. Грамматики tree-sitter
# глушатся отдельно (-w): это мегабайты сгенерированного кода, и их шум
# заслонял бы вывод сборки. Строгий набор держит в чистоте src/ и tests/:
# замечено, что -Wall -Wextra в одиночку ловит и мёртвые функции, и
# «// … \» в конце строки (такая строка склеивает следующий комментарий),
# и поля структуры, забытые в агрегатном инициализаторе.
option(CHUI_STRICT_WARNINGS "Строгий набор предупреждений компилятора" ON)
add_library(chui_warnings INTERFACE)
if(CHUI_STRICT_WARNINGS)
    if(MSVC)
        target_compile_options(chui_warnings INTERFACE /W4)
    else()
        target_compile_options(chui_warnings INTERFACE
            -Wall
            -Wextra
            -Wpedantic
            # Свои вызовы не должны молча терять результат: [[nodiscard]] и
            # функции без побочных эффектов иначе правятся «на глаз».
            -Wunused
            -Wmissing-field-initializers
            # Многострочный комментарий через «\» в конце строки — невидимая
            # ошибка: следующий // оказывается внутри предыдущего.
            -Wcomment
        )
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

# Шрифты набора переменные (ось wght), а вес текста задаётся именно ею:
# QFont::setVariableAxis появился в Qt 6.7, font.variableAxes в QML — в 6.9.
# На более старом Qt жирный и тело рисовались бы одним Regular.
find_package(Qt6 6.9 REQUIRED COMPONENTS
    Core Gui Widgets Qml Quick QuickControls2 Concurrent Network
)

# Только для отладочной проверки кликов (CHUI_DEBUG_CLICK).
find_package(Qt6 6.9 QUIET COMPONENTS Test)

# Уведомления ОС: на Linux QSystemTrayIcon молчит без трея (GNOME), а
# org.freedesktop.Notifications есть почти всегда — поэтому спрашиваем его
# через D-Bus. Модуль необязательный: без него остаётся трей (Windows, macOS,
# Linux с треем), и поведение то же, только другим путём.
find_package(Qt6 6.5 QUIET COMPONENTS DBus)

qt_standard_project_setup()

# file_skeleton: разбор через tree-sitter вместо эвристики по отступам.
# Зависимость необязательная: исходники ядра и грамматик скачиваются
# FetchContent при первой конфигурации в build/_deps (в git их нет). Без сети
# конфигурация делается с -DCHUI_WITH_TREE_SITTER=OFF — тогда остаётся прежняя
# эвристика. Локальные копии можно подсунуть стандартными переменными
# FETCHCONTENT_SOURCE_DIR_TS_CORE/TS_CPP/... — тогда сеть не нужна вовсе.
option(CHUI_WITH_TREE_SITTER "Разбирать file_skeleton через tree-sitter" ON)

add_library(chui_skeleton STATIC
    src/ai/Skeleton.h
    src/ai/Skeleton.cpp
)
# Таблица языков и грамматики — в chui_ast (src/ast/TsLanguages.*): она нужна
# и скелету, и подсветке по AST, поэтому список расширений один на двоих.
# Цель объявлена ниже по файлу: CMake разрешает такую ссылку.
target_link_libraries(chui_skeleton PUBLIC Qt6::Core chui_ast PRIVATE chui_warnings)
target_include_directories(chui_skeleton PUBLIC src)

if(CHUI_WITH_TREE_SITTER)
    include(FetchContent)
    # Грамматики собираем своими таргетами: их CMakeLists зовёт tree-sitter CLI
    # и ставит install-правила, а нам нужны только parser.c/scanner.c.
    if(POLICY CMP0169)
        cmake_policy(SET CMP0169 OLD)
    endif()

    set(_ts_url https://codeload.github.com)
    FetchContent_Declare(ts_core
        URL ${_ts_url}/tree-sitter/tree-sitter/tar.gz/refs/tags/v0.25.10
        URL_HASH SHA256=ad5040537537012b16ef6e1210a572b927c7cdc2b99d1ee88d44a7dcdc3ff44c
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(ts_cpp
        URL ${_ts_url}/tree-sitter/tree-sitter-cpp/tar.gz/refs/tags/v0.23.4
        URL_HASH SHA256=7a2c55afe3028f4105f25762ea58cc16537d1f5a1dcd9cca90410b3cd5d46051
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(ts_c
        URL ${_ts_url}/tree-sitter/tree-sitter-c/tar.gz/refs/tags/v0.24.1
        URL_HASH SHA256=25dd4bb3dec770769a407e0fc803f424ce02c494a56ce95fedc525316dcf9b48
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(ts_js
        URL ${_ts_url}/tree-sitter/tree-sitter-javascript/tar.gz/refs/tags/v0.25.0
        URL_HASH SHA256=9712fc283d3dc01d996d20b6392143445d05867a7aad76fdd723824468428b86
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(ts_py
        URL ${_ts_url}/tree-sitter/tree-sitter-python/tar.gz/refs/tags/v0.25.0
        URL_HASH SHA256=4609a3665a620e117acf795ff01b9e965880f81745f287a16336f4ca86cf270c
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(ts_qmljs
        URL ${_ts_url}/yuja/tree-sitter-qmljs/tar.gz/refs/tags/0.3.1
        URL_HASH SHA256=a2ec4c64bc60ced57a8c8b527949b873803b64b74e3d524d1197ab853bd1d890
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    # TypeScript: в одном тарболе два парсера — typescript/ и tsx/
    # (без JSX-узлов разбор .tsx даёт ошибки). Скачивается один архив.
    FetchContent_Declare(ts_typescript
        URL ${_ts_url}/tree-sitter/tree-sitter-typescript/tar.gz/refs/tags/v0.23.2
        URL_HASH SHA256=2c4ce711ae8d1218a3b2f899189298159d672870b5b34dff5d937bed2f3e8983
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)

    foreach(_dep ts_core ts_cpp ts_c ts_js ts_py ts_qmljs ts_typescript)
        FetchContent_GetProperties(${_dep})
        if(NOT ${_dep}_POPULATED)
            FetchContent_Populate(${_dep})
        endif()
    endforeach()

    # tsx — подкаталог того же тарбола: второй раз качать нечего. chui_ts_grammar
    # ждёт корень грамматики (внутри — src/parser.c), а у этого тарбола корень
    # общий для двух парсеров, поэтому SOURCE_DIR указывает на подкаталог.
    # Тесты (корпус .txt) убираем до переопределения: qmlimportscanner иначе
    # обходит их вместе с деревом build.
    file(REMOVE_RECURSE ${ts_typescript_SOURCE_DIR}/typescript/test)
    file(REMOVE_RECURSE ${ts_typescript_SOURCE_DIR}/tsx/test)
    set(ts_tsx_SOURCE_DIR "${ts_typescript_SOURCE_DIR}/tsx")
    set(ts_typescript_SOURCE_DIR "${ts_typescript_SOURCE_DIR}/typescript")

    # qmlimportscanner (шаг qt_add_qml_module) обходит -rootPath рекурсивно, а
    # build/ лежит внутри корня проекта — он добирался до QML-файлов тестов
    # зависимостей в build/_deps и сыпал «Unexpected token `}`»: это фрагменты
    # кода для проверок подсветки, а не настоящие компоненты. Для сборки
    # грамматик нужен только src/parser.c, поэтому test/ у зависимостей убираем.
    foreach(_dep ts_core ts_cpp ts_c ts_js ts_py ts_qmljs)
        file(REMOVE_RECURSE ${${_dep}_SOURCE_DIR}/test)
    endforeach()

    # Сгенерированные парсеры — мегабайты кода: предупреждения компилятора
    # здесь бесполезны и только заслоняют вывод сборки проекта.
    if(MSVC)
        set(_ts_quiet /w)
    else()
        set(_ts_quiet -w)
    endif()

    add_library(ts_core STATIC ${ts_core_SOURCE_DIR}/lib/src/lib.c)
    target_include_directories(ts_core PUBLIC ${ts_core_SOURCE_DIR}/lib/include)
    target_include_directories(ts_core PRIVATE ${ts_core_SOURCE_DIR}/lib/src)
    target_compile_definitions(ts_core PRIVATE
        _POSIX_C_SOURCE=200112L _DEFAULT_SOURCE _DARWIN_C_SOURCE)
    target_compile_options(ts_core PRIVATE ${_ts_quiet})
    set_target_properties(ts_core PROPERTIES
        C_STANDARD 11
        POSITION_INDEPENDENT_CODE ON
        AUTOMOC OFF
        AUTORCC OFF
        AUTOUIC OFF
    )

    function(chui_ts_grammar name)
        set(_src "${${name}_SOURCE_DIR}/src")
        set(_sources "${_src}/parser.c")
        if(EXISTS "${_src}/scanner.c")
            list(APPEND _sources "${_src}/scanner.c")
        endif()
        if(EXISTS "${_src}/scanner.cc")
            list(APPEND _sources "${_src}/scanner.cc")
            enable_language(CXX)
        endif()
        add_library(${name} STATIC ${_sources})
        target_include_directories(${name} PRIVATE "${_src}")
        target_compile_options(${name} PRIVATE ${_ts_quiet})
        set_target_properties(${name} PROPERTIES
            C_STANDARD 11
            POSITION_INDEPENDENT_CODE ON
            AUTOMOC OFF
            AUTORCC OFF
            AUTOUIC OFF
        )
    endfunction()

    chui_ts_grammar(ts_cpp)
    chui_ts_grammar(ts_c)
    chui_ts_grammar(ts_js)
    chui_ts_grammar(ts_py)
    chui_ts_grammar(ts_qmljs)
    chui_ts_grammar(ts_typescript)
    chui_ts_grammar(ts_tsx)

    target_compile_definitions(chui_skeleton PRIVATE CHUI_HAVE_TREE_SITTER=1)
    target_link_libraries(chui_skeleton PRIVATE
        ts_core ts_cpp ts_c ts_js ts_py ts_qmljs ts_typescript ts_tsx)
endif()

# Подсветка по дереву разбора: тот же движок и те же грамматики, что у скелета,
# но отдельной библиотекой — токены нужны и приложению (редактор), и тестам.
# Без CHUI_WITH_TREE_SITTER библиотека собирается, но supports() всегда false
# и подсветка остаётся на правилах-регексах.
add_library(chui_ast STATIC
    src/ast/AstTokens.h
    src/ast/AstTokens.cpp
    # Таблица языков и грамматика по расширению — одна на скелет и подсветку.
    src/ast/TsLanguages.h
    src/ast/TsLanguages.cpp
)
target_link_libraries(chui_ast PUBLIC Qt6::Core PRIVATE chui_warnings)
target_include_directories(chui_ast PUBLIC src)
if(CHUI_WITH_TREE_SITTER)
    target_compile_definitions(chui_ast PRIVATE CHUI_HAVE_TREE_SITTER=1)
    target_link_libraries(chui_ast PRIVATE
        ts_core ts_cpp ts_c ts_js ts_py ts_qmljs ts_typescript ts_tsx)
endif()

# Список исходников приложения — один на два бинарника: продукт и смоук
# (см. chui_app_target ниже). Разница между ними только в CHUI_SMOKE.
set(CHUI_APP_SOURCES
    src/main.cpp
    # Контроллер окна целиком (2760 строк в одном файле до P2.6): класс один,
    # части разложены по темам — как у ChatController. Указатели и модель
    # документа общие, поэтому «вкладки», «язык», «правки», «прогон» и
    # «настройки» — отдельные TU, а не отдельные классы.
    src/app/ApplicationController.h
    src/app/ApplicationController.cpp
    src/app/ApplicationControllerTabs.cpp
    src/app/ApplicationControllerSession.cpp
    src/app/ApplicationControllerLsp.cpp
    src/app/ApplicationControllerEdits.cpp
    src/app/ApplicationControllerRun.cpp
    src/app/ApplicationControllerSettings.cpp
    # Сторожа форматирования: их ставят в конструкторе контроллера
    # (ApplicationController.cpp) и ждут в правках (ApplicationControllerEdits.cpp).
    src/app/FormatWaits.h
    src/app/ClipboardHelper.h
    src/app/ClipboardHelper.cpp
    # Права «только владелец» (каталог 0700, файл 0600) на переписку, снимки
    # правок и скриншоты буфера: одно правило на те места, где пишется чужой
    # текст, — разные копии его уже разошлись (у ai.ini права были, у истории нет).
    src/app/PrivateFiles.h
    src/app/PrivateFiles.cpp
    src/app/SystemIcons.h
    src/app/SystemIcons.cpp
    # Список команд приложения — данные для гамбургер-меню и палитры
    # Ctrl+Shift+P: обе берут строки отсюда, а не из разметки QML.
    src/app/CommandRegistry.h
    src/app/CommandRegistry.cpp
    # Ярлыки при русской раскладке: Ctrl+а — это Ctrl+F. Переводятся не
    # сочетания, а событие клавиши (ЙЦУКЕН → QWERTY по физической позиции),
    # поэтому одной таблицей живут все ярлыки сразу — и QML Shortcut, и меню,
    # и Keys.onPressed. Таблица и правила проверяются тестом без окна.
    src/app/KeyboardLayout.h
    src/app/KeyboardLayout.cpp
    # Палитра файлов Ctrl+P с префиксами `:`, `@`, `#`: разбор запроса и
    # строки живут здесь, а не в QML — проверяются тестом без окна.
    src/app/FilePaletteModel.h
    src/app/FilePaletteModel.cpp
    # Карта активного файла — одна на островок символов (Ctrl+Shift+O), крошки
    # под вкладками и закреплённую строку: крошки и переходи по строке
    # проверяются тестом без окна.
    src/app/FileSymbolsModel.h
    src/app/FileSymbolsModel.cpp
    # «Вкладка против диска»: строки readonly-диффа и ответ «есть что
    # возвращать» — сравниваются без окна.
    src/app/DiskDiffModel.h
    src/app/DiskDiffModel.cpp
    # Правка агента в самом редакторе: участки против снимка, приёмка по
    # кускам и «было/стало» — проверяются тестом без окна.
    src/app/EditReviewModel.h
    src/app/EditReviewModel.cpp
    # Буфер правок из поиска и «Проблем» (MultiBuffer): участки файлов рядом,
    # правка на месте и запись по файлам — проверяются тестом без окна.
    src/app/MultiBufferModel.h
    src/app/MultiBufferModel.cpp
    # «История файла» (Local History): версии файла по времени на снимках
    # FileHistory — список, дифф и восстановление проверяются без окна.
    src/app/LocalHistoryModel.h
    src/app/LocalHistoryModel.cpp
    # История сессии: «недавние файлы» (Ctrl+E) и стек закрытых вкладок с
    # местом каретки (Ctrl+Shift+U) — потолки и строки проверяются без окна.
    src/app/RecentFilesModel.h
    src/app/RecentFilesModel.cpp
    # Недавние проекты (recent-projects.json): правило MRU, потолок и запись
    # файла — строки подменю «Проект», проверяются без окна.
    src/app/RecentProjects.h
    src/app/RecentProjects.cpp
    # Стартовое окно (StartWindow.qml): история проектов, клон репозитория и
    # новая папка проекта — до IDE, своим движком; логика проверяется без окна.
    src/app/StartScreen.h
    src/app/StartScreen.cpp
    # Снимок сессии (hot exit): вкладки, несохранённые буферы и вид записи
    # (BOM/CRLF) — формат, потолки и запись файла проверяются без окна.
    src/app/SessionSnapshot.h
    src/app/SessionSnapshot.cpp
    # Состояние дерева проводника (раскрытие, выбор, прокрутка) — своё для
    # каждого корня, в tree.json: формат и потолки проверяются без окна.
    src/app/TreeState.h
    src/app/TreeState.cpp
    # История поиска по файлу (Ctrl+F): строки запросов в find.json — порядок,
    # потолки и запись проверяются без окна.
    src/app/FindHistory.h
    src/app/FindHistory.cpp
    # Видимость панелей окна (проводник, редактор, чат) в layout.ini: флажки в
    # шапке должны помнить выбор после перезапуска — проверяется без окна.
    src/app/LayoutState.h
    src/app/LayoutState.cpp
    # Системное уведомление о конце хода и о вопросе ask_user (см. TASKS.md).
    src/app/Notifier.h
    src/app/Notifier.cpp
    # Текст пути для буфера: «копировать путь/относительный путь/имя» из
    # дерева, из вкладки и из палитры команд — чистые строки, без окна.
    src/app/PathText.h
    src/app/PathText.cpp
    # Командная строка процесса одной строкой (аргументы из ini с сервера,
    # шапка панели «Вывод» и лог): правило квотирования одно — им же
    # разбирается строка обратно QProcess::splitCommand.
    src/app/CommandText.h
    src/app/CommandText.cpp
    # Файл настроек узла (editor.ini, lsp.ini, python.ini, ai.ini, terminal.ini,
    # tree.json, find.json, session.json): путь в каталоге конфигурации с
    # переопределением из окружения, создание каталога и проверенная запись ini —
    # одно правило на все восемь файлов.
    src/app/SettingsFile.h
    src/app/SettingsFile.cpp
    # Общий предок прогонов в панели «Вывод» (PythonRunner и NodeRunner):
    # процесс, вывод с потолком, «стоп», свойства и сигналы панели — один код
    # на два раннера.
    src/app/ProcessRunner.h
    src/app/ProcessRunner.cpp
    # Ссылки «файл:строка» в выводе (панель «Вывод» и терминал): разбор
    # строк компиляторов и инструментов — чистые строки, без окна.
    src/app/OutputLinks.h
    src/app/OutputLinks.cpp
    # «Глаза» без дисплея: обход сцены и проверка геометрии по objectName
    # (CHUI_DEBUG_UI: сценарии и ключи — в src/main.cpp).
    src/app/UiProbe.h
    src/app/UiProbe.cpp
    src/document/CodeDocument.h
    src/document/CodeDocument.cpp
    # Построчный дифф двух версий текста (patience): вкладка против диска.
    # Чистые функции — проверяются тестом без файлов и окна.
    src/document/LineDiff.h
    src/document/LineDiff.cpp
    src/document/DocumentModel.h
    src/document/DocumentModel.cpp
    src/editor/CodeEditorItem.h
    src/editor/CodeEditorItem.cpp
    src/editor/CppHighlighter.h
    src/editor/CppHighlighter.cpp
    # Граница слова в коде ([A-Za-z0-9_]): одно правило для подсветки и для
    # редактора — слово под кареткой, Ctrl+D, правка во всех каретках.
    src/editor/WordChars.h
    src/editor/EditorSettings.h
    src/editor/EditorSettings.cpp
    # Выделение → диапазон строк для rangeFormatting: целые строки, конец в
    # нулевой колонке строку под курсором не забирает — проверяется без окна.
    src/editor/FormatRange.h
    src/editor/FormatRange.cpp
    # Правки сервера в буфер (formatOnSave): диапазоны LSP → смещения документа,
    # замена с конца, один шаг отмены — проверяется без окна и без сервера.
    src/editor/DocumentEdits.h
    src/editor/DocumentEdits.cpp
    src/project/FileTreeModel.h
    src/project/FileTreeModel.cpp
    src/project/ProjectSearchModel.h
    src/project/ProjectSearchModel.cpp
    src/project/ProjectReplace.h
    src/project/ProjectReplace.cpp
    src/project/ProjectPath.h
    src/project/ProjectPath.cpp
    # Правила .gitignore проекта: шаблоны, отрицание, вложенные файлы — один
    # снимок для дерева, индекса, поиска и агента.
    src/project/IgnoreRules.h
    src/project/IgnoreRules.cpp
    src/project/GitStatus.h
    src/project/GitStatus.cpp
    # Языковой клиент: ядро (процесс, транспорт, разводка), запросы, разбор
    # ответов и JSON протокола — четыре единицы трансляции вместо одного файла
    # на 2,7 тыс. строк.
    src/lsp/LspClient.h
    src/lsp/LspClient.cpp
    src/lsp/LspClientRequests.cpp
    src/lsp/LspClientResponses.cpp
    src/lsp/LspJson.h
    src/lsp/LspJson.cpp
    src/lsp/LspManager.h
    src/lsp/LspManager.cpp
    src/lsp/LspSettings.h
    src/lsp/LspSettings.cpp
    src/lsp/DiagnosticsModel.h
    src/lsp/DiagnosticsModel.cpp
    # Панель «Проблемы» деревом (папка → файл): строки показа, фильтр и шаг
    # F8 по видимым проблемам — проверяется тестом без окна.
    src/lsp/DiagnosticsGroupsModel.h
    src/lsp/DiagnosticsGroupsModel.cpp
    # «Кто это использует» (Shift+F12): ответ references строками того же
    # вида, что у поиска по проекту, — проверяется тестом без окна.
    src/lsp/ReferencesModel.h
    src/lsp/ReferencesModel.cpp
    # «Определение в просмотре» (Alt+F12): цели ответа definition, отрывок
    # вокруг объявления и причина, по которой показа нет — без окна и сервера.
    src/lsp/DefinitionPeekModel.h
    src/lsp/DefinitionPeekModel.cpp
    src/python/PythonSettings.h
    src/python/PythonSettings.cpp
    src/python/PythonRunner.h
    src/python/PythonRunner.cpp
    src/node/NodeRunner.h
    src/node/NodeRunner.cpp
    src/ai/AiSettings.h
    src/ai/AiSettings.cpp
    src/ai/AiBalance.h
    src/ai/AiBalance.cpp
    # Ghost-text: предсказание продолжения строки моделью — свой поток сети
    # (не шаг чата), пауза набора и отмена по вводу.
    src/ai/GhostTextClient.h
    src/ai/GhostTextClient.cpp
    src/ai/ChatImages.h
    src/ai/ChatImages.cpp
    src/ai/ChatUsage.h
    src/ai/ChatUsage.cpp
    src/ai/ContextBudget.h
    src/ai/ContextBudget.cpp
    src/ai/ModelCaps.h
    src/ai/ModelCaps.cpp
    src/ai/FileTools.h
    src/ai/FileTools.cpp
    # Снимки файла перед правкой агента: последняя версия живёт в каталоге
    # приложения, поэтому откат есть и в дереве без git.
    src/ai/FileHistory.h
    src/ai/FileHistory.cpp
    src/ai/ProjectIndex.h
    src/ai/ProjectIndex.cpp
    src/ai/PromptOptions.h
    src/ai/PromptOptions.cpp
    # Правила проекта (AGENTS.md) и файлы разговоров: текст правил уходит в
    # system, а разговор живёт в своём файле в каталоге истории.
    src/ai/ProjectRules.h
    src/ai/ProjectRules.cpp
    src/ai/ChatThreads.h
    src/ai/ChatThreads.cpp
    src/ai/Markdown.h
    src/ai/Markdown.cpp
    src/ai/ToolSchema.h
    src/ai/ToolSchema.cpp
    # Правила подтверждений агента: виды совпадения, сверка с вызовом и
    # хранение «всегда» в ai.ini рядом с остальными настройками.
    src/ai/ApprovalRules.h
    src/ai/ApprovalRules.cpp
    src/ai/WebTools.h
    src/ai/WebTools.cpp
    # Браузер агента: Chrome без окна по Chrome DevTools Protocol. Клиент
    # WebSocket свой: CDP говорит только по нему, а dev-пакет Qt WebSockets
    # в системе не обязателен (хватает и рантайма — но линковать нечего).
    src/ai/WebSocket.h
    src/ai/WebSocket.cpp
    src/ai/BrowserTools.h
    src/ai/BrowserTools.cpp
    src/ai/BrowserSession.h
    src/ai/BrowserSession.cpp
    # ChatController распилен по темам: ядро — настройки и композер, дальше
    # лента, ход агента со стримом, контекст и бюджет, инструменты LSP,
    # файловые инструменты и команды, web и браузер, разговоры, вопросы
    # человеку. Общие помощники — ChatControllerPrivate.h (один заголовок,
    # inline: отдельного .cpp у него нет).
    src/ai/ChatController.h
    # Записи ленты и шага (ChatMessage, ChatToolFeed, ChatUndoInfo, ChatBatchCall):
    # чистые данные, вынесенные из заголовка контроллера — он один держал их
    # описания, хотя части контроллера видят их одинаково.
    src/ai/ChatMessage.h
    # Лента снизу вверх: перевёрнутая модель контроллера для ListView с
    # verticalLayoutDirection: BottomToTop (строка 0 — у нижней кромки).
    src/ai/ChatFeedModel.h
    src/ai/ChatFeedModel.cpp
    # Лента одной HTML-страницей для WebEngine (qml/chat/ChatWebFeed.qml):
    # разметка записей собирается из тех же блоков, что рисовали делегаты.
    src/ai/ChatFeedHtml.h
    src/ai/ChatFeedHtml.cpp
    src/ai/ChatControllerPrivate.h
    src/ai/ChatController.cpp
    src/ai/ChatControllerFeed.cpp
    src/ai/ChatControllerTurn.cpp
    src/ai/ChatControllerContext.cpp
    src/ai/ChatControllerLsp.cpp
    src/ai/ChatControllerTools.cpp
    src/ai/ChatControllerWeb.cpp
    src/ai/ChatControllerThreads.cpp
    src/ai/ChatControllerPrompt.cpp
    src/ai/ChatControllerDebug.cpp
    src/terminal/VtScreen.h
    src/terminal/VtScreen.cpp
    src/terminal/TerminalProcess.h
    src/terminal/TerminalProcess.cpp
    src/terminal/CommandLineTracker.h
    src/terminal/CommandLineTracker.cpp
    src/terminal/TerminalHistory.h
    src/terminal/TerminalHistory.cpp
    src/terminal/TerminalSession.h
    src/terminal/TerminalSession.cpp
    src/terminal/TerminalTabs.h
    src/terminal/TerminalTabs.cpp
    src/terminal/TerminalItem.h
    src/terminal/TerminalItem.cpp
    src/terminal/TerminalSearch.h
    src/terminal/TerminalSearch.cpp
)

# Общие настройки приложения: продукты двух сборок — chui_ide и chui_smoke —
# отличаются только определением CHUI_SMOKE. В src/main.cpp под ним живут все
# сценарии CHUI_DEBUG_*, поэтому в боевом бинарнике нет ни одной отладочной
# ветки и не линкуется Qt6::Test. Держать это функцией, а не двумя копиями
# списков, — чтобы новое свойство проекта не появлялось только у одного.
function(chui_app_target target)
    add_executable(${target} ${ARGN} ${CHUI_APP_SOURCES})

    target_include_directories(${target} PRIVATE
        src
        src/app
        src/document
        src/editor
        src/project
        src/lsp
        src/python
        src/ai
        src/terminal
        ${CMAKE_CURRENT_BINARY_DIR}
    )

    target_link_libraries(${target} PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        # QtConcurrent::run — файловые инструменты агента считаются вне UI-потока.
        Qt6::Concurrent
        Qt6::Network
        chui_skeleton
        # Роли слов для подсветки: дерево разбора tree-sitter.
        chui_ast
        # -Wall -Wextra для src/: см. option(CHUI_STRICT_WARNINGS) выше.
        chui_warnings
    )

    if(TARGET Qt6::DBus)
        target_link_libraries(${target} PRIVATE Qt6::DBus)
        target_compile_definitions(${target} PRIVATE CHUI_HAVE_DBUS=1)
    endif()

    qt_add_qml_module(${target}
        URI ChuiIde
        VERSION 1.0
        QML_FILES
            ${CHUI_QML_FILES}
    )

    # Значки и шрифты — обычные qrc, отданные AUTORCC (CMAKE_AUTORCC ON).
    # В RESOURCES модуля их класть нельзя: qt_add_qml_module не компилирует
    # .qrc, а кладёт сам файл ресурсом под префикс модуля
    # (/ChuiIde/qml/assets/icons.qrc), и объявленных в нём /icons и /fonts в
    # бинарнике не оказывается вовсе — FileIcon молча рисовал пустоту, а
    # QFontDatabase не находил Inter и JetBrains Mono. Префиксы берутся из
    # самих .qrc: правка списка файлов — только там, не в CMake.
    target_sources(${target} PRIVATE ${CHUI_QML_RESOURCES})

    set_target_properties(${target} PROPERTIES
        WIN32_EXECUTABLE TRUE
        MACOSX_BUNDLE TRUE
    )
endfunction()

set_source_files_properties(qml/ui/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

# Файлы модуля — один список на оба бинарника: модуль у них общий (ChuiIde),
# и расходиться списку незачем: новый экран сразу виден и продукту, и смоуку.
#
# Раскладка по каталогам — про чтение исходников, не про имена типов: модуль
# один, а qt_add_qml_module пишет в qmldir путь к файлу («Chevron 1.0
# qml/ui/Chevron.qml»), поэтому тип по-прежнему зовётся Chevron и import
# ChuiIde в QML не меняется. Новый файл — в свой раздел, в конец его группы.
set(CHUI_QML_FILES
        # Точка входа окна: стартовое окно выбора проекта, затем IDE.
        qml/StartWindow.qml
        qml/Main.qml
        # ui/ — примитивы и оформление: то, из чего собраны панели.
        qml/ui/Theme.qml
        qml/ui/AppButton.qml
        qml/ui/AppTextField.qml
        qml/ui/AppComboBox.qml
        qml/ui/AppSwitch.qml
        qml/ui/AppCheckBox.qml
        qml/ui/AppDialog.qml
        qml/ui/AppMenu.qml
        qml/ui/AppMenuItem.qml
        qml/ui/AppMenuSeparator.qml
        qml/ui/AppTextContextMenu.qml
        qml/ui/MenuList.qml
        qml/ui/Pill.qml
        qml/ui/PillIcon.qml
        qml/ui/Chevron.qml
        qml/ui/FileIcon.qml
        qml/ui/PhaseIcon.qml
        qml/ui/ToolIcon.qml
        qml/ui/StepList.qml
        qml/ui/StepRail.qml
        qml/ui/Island.qml
        qml/ui/WindowControls.qml
        qml/ui/AppScrollBar.qml
        # panels/ — панели и хром окна.
        qml/panels/CodeEditorView.qml
        qml/panels/EditorPane.qml
        qml/panels/ProjectPanel.qml
        qml/panels/ProjectSearchPanel.qml
        qml/panels/DiagnosticsPanel.qml
        qml/panels/ReferencesPanel.qml
        qml/panels/ChatPanel.qml
        qml/panels/TerminalPanel.qml
        qml/panels/RunPanel.qml
        qml/panels/OutlinePanel.qml
        qml/panels/PeekPanel.qml
        qml/panels/TabStrip.qml
        qml/panels/StatusBar.qml
        qml/panels/CommandPalette.qml
        qml/panels/FilePalette.qml
        # chat/ — лента чата: карточки хода, тело ответа, композер и его шиты.
        # Строки ленты: вид выбирает DelegateChooser по роли kind (см. ChatPanel),
        # оболочка у всех одна — FeedRow, тело — FeedBody.
        qml/chat/ChatWebFeed.qml
        qml/chat/FeedRow.qml
        qml/chat/FeedBody.qml
        qml/chat/FeedActionButton.qml
        qml/chat/FeedAttachmentChip.qml
        qml/chat/QuestionActions.qml
        qml/chat/FeedUserRow.qml
        qml/chat/FeedAnswerRow.qml
        qml/chat/FeedStepRow.qml
        qml/chat/FeedPromptRow.qml
        qml/chat/FeedUsageRow.qml
        qml/chat/FeedNoticeRow.qml
        qml/chat/FeedErrorRow.qml
        qml/chat/PromptCard.qml
        qml/chat/ToolCallCard.qml
        qml/chat/ThinkingCard.qml
        qml/chat/GroupCallCard.qml
        qml/chat/MessageBody.qml
        qml/chat/ChatTable.qml
        qml/chat/ComposerInput.qml
        qml/chat/ComposerSuggest.qml
        qml/chat/ChatThreadsSheet.qml
        qml/chat/TurnWritesSheet.qml
        # sheets/ — окна поверх окна, не привязанные к одной панели.
        qml/sheets/SessionInfoSheet.qml
        qml/sheets/DiskDiffSheet.qml
        qml/sheets/FileHistorySheet.qml
        qml/sheets/ApprovalsSheet.qml
        # settings/ — окно настроек и его страницы.
        qml/settings/SettingsDialog.qml
        qml/settings/SettingsLspPage.qml
        qml/settings/SettingsPythonPage.qml
        qml/settings/SettingsAiPage.qml
        qml/settings/SettingsEditorPage.qml
)
set(CHUI_QML_RESOURCES
    qml/assets/icons.qrc
    qml/assets/fonts.qrc
    # Свой стиль Qt Quick Controls (модуль ChuiStyle): пока в нём один тултип —
    # qml/style/ToolTip.qml. Отдельным qrc, а не файлом в ChuiIde: стиль ищется
    # по имени модуля (QQuickStyle::setStyle), а не среди типов окна.
    qml/style/style.qrc
)

# Продукт: без CHUI_SMOKE, то есть без единой отладочной ветки.
chui_app_target(chui_ide)

# Смоук: тот же редактор плюс сценарии CHUI_DEBUG_*. Отдельным бинарником, а не
# режимом продукта: отладочные пути не уезжают в релиз, а в продукте не висят
# двадцать хуков Main.qml и Qt6::Test. В обычную сборку не входит — только по
# требованию:
#   cmake --build build --target chui_smoke
# Запуск — как раньше, только другим бинарником: CHUI_DEBUG_UI=1 ./build/chui_smoke
if(TARGET Qt6::Test)
    # Свой каталог модуля (build/smoke/ChuiIde): qt_add_qml_module раскладывает
    # файлы модуля в каталог сборки и не разрешает двум таргетам один путь.
    # На запуск это не влияет: QML читается из ресурсов по URI, а не с диска.
    set(QT_QML_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/smoke)
    chui_app_target(chui_smoke EXCLUDE_FROM_ALL)
    unset(QT_QML_OUTPUT_DIRECTORY)
    # Драйвер окна — только у смоука и у тестов: сокет, повелевающий окном,
    # в продукте был бы отладочным входом и дырой сразу.
    target_sources(chui_smoke PRIVATE
        src/app/WindowDriver.h
        src/app/WindowDriver.cpp
    )
    # CHUI_SMOKE — сценарии в src/main.cpp, CHUI_DEBUG_HOOKS — отладочные входы
    # моделей (ChatController::debug*, пропуск боевой сессии в смоуке): их зовут
    # и смоук, и тесты, а продукт собирается без них.
    target_compile_definitions(chui_smoke PRIVATE
        CHUI_SMOKE=1
        CHUI_DEBUG_HOOKS=1
        CHUI_HAVE_QTTEST=1)
    target_link_libraries(chui_smoke PRIVATE Qt6::Test)
endif()

# Копии qml/ в каталоге модуля (build/ChuiIde/qml) делает сам Qt: сгенерированный
# qmldir ссылается на файлы относительно каталога модуля («Main 1.0
# qml/Main.qml»), поэтому qt_add_qml_module держит правило «Copying chui_ide
# qml sources into build dir». Они нужны и сборке (qmlimportscanner,
# qmlcachegen читают модуль через qmldir), и линту: без копий qmllint не
# разрешает ни типы модуля, ни свойства Theme — сотни ложных [import] и
# [missing-property].
#
# Своё зеркало (rm -rf + copy_directory, было здесь раньше) оказалось лишним и
# вредным: ninja запускал его одновременно с копированием и импорт-сканером, и
# на каждой правке QML сборка падала с «Cannot open input file .../ChuiIde/
# qml/X.qml» — файл удаляли на середине чтения. Чего Qt не делает — не убирает
# мусор от удалённых из qml/ файлов (AiSettingsSheet.qml линтовался как живой);
# это снимаем на конфигурации, когда список файлов модуля всё равно перечитан.
# Каталогов модуля два — продукт (build/ChuiIde) и смоук (build/smoke/ChuiIde),
# поэтому мусор снимаем с обоих: иначе удалённый экран оставался бы в линте
# смоука как живой. Обход рекурсивный: файлы модуля разложены по разделам
# (qml/ui, qml/panels, ...), и мусор после переноса файла из раздела в раздел
# лежит не в корне qml/ — нерекурсивный glob его не видел.
foreach(_chui_qml_dir IN ITEMS ${CMAKE_CURRENT_BINARY_DIR}/ChuiIde/qml
                             ${CMAKE_CURRENT_BINARY_DIR}/smoke/ChuiIde/qml)
    file(GLOB_RECURSE _chui_qml_copied RELATIVE ${_chui_qml_dir} ${_chui_qml_dir}/*.qml)
    foreach(_chui_qml_file IN LISTS _chui_qml_copied)
        if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/qml/${_chui_qml_file})
            message(STATUS "qml/: убираю из каталога модуля ${_chui_qml_file}")
            file(REMOVE ${_chui_qml_dir}/${_chui_qml_file})
        endif()
    endforeach()
endforeach()

install(TARGETS chui_ide
    BUNDLE DESTINATION .
    RUNTIME DESTINATION bin
)

# Тесты: машинная проверка того, что раньше смотрели глазами — разбор буфера
# обмена, ужатие картинок, потолки и части content для vision. Собираются,
# только если есть Qt6::Test и включён BUILD_TESTING (по умолчанию включён:
# ctest в каталоге сборки). Обычной сборке приложения они не мешают.
include(CTest)
if(BUILD_TESTING AND TARGET Qt6::Test)
    enable_testing()
    add_subdirectory(tests)
endif()
