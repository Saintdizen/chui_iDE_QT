# chui_iDE_QT

IDE для кода на **Qt 6 + QML** с ядром на C++: дерево проекта, вкладки,
подсветка синтаксиса по tree-sitter и от языковых серверов, терминал, поиск с
заменой, запуск Python и node, AI-чат с агентом, который правит файлы
инструментами.

Документации по возможностям здесь намеренно нет: источник правды — код и тесты
(`src/`, `tests/`), история решений — в коммитах. Открытые задачи — только в
[TASKS.md](TASKS.md).

## Состав

| Слой | Где |
|---|---|
| Модель документа | `src/document/CodeDocument.*` |
| Редактор кода | `qml/CodeEditorView.qml` + `src/editor/CodeEditorItem.*` |
| Подсветка синтаксиса | `src/editor/CppHighlighter.*`, `src/ast/AstTokens.*` |
| Дерево файлов и git-статус | `src/project/FileTreeModel.*`, `src/project/GitStatus.*` |
| Оркестрация (вкладки, открытие, сохранение, сессия) | `src/app/ApplicationController.*` |
| Языковые серверы | `src/lsp/*` |
| Терминал (свой VT-парсер, PTY/ConPTY) | `src/terminal/*` + `qml/TerminalPanel.qml` |
| AI-чат и агент | `src/ai/*` |
| UI | `qml/*.qml` |

## Сборка

Требования: Qt 6.5+ (проверено на 6.12), CMake 3.21+, C++20, Ninja.

```bash
sudo apt install qt6-base-dev qt6-declarative-dev qt6-quickcontrols2-dev cmake ninja-build
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build          # → build/chui_ide
```

`file_skeleton` собирается с tree-sitter: исходники ядра и грамматик (C++, C,
QML, JavaScript, Python и TypeScript/TSX) скачиваются FetchContent при первой
конфигурации в `build/_deps` — в git они не попадают, сеть нужна только на этом
шаге. Без сети:

```bash
cmake -S . -B build -DCHUI_WITH_TREE_SITTER=OFF   # скелет — прежней эвристикой
```

Локальные копии исходников подставляются переменными `FETCHCONTENT_SOURCE_DIR_TS_CORE`,
`…_TS_CPP`, `…_TS_C`, `…_TS_JS`, `…_TS_PY`, `…_TS_QMLJS` — тогда сеть не нужна.

Собрать и запустить одной командой — `./run.sh` (`--rebuild`, `--build-only`,
`--clean`, `--no-tree-sitter`, аргументы после `--` уходят приложению).

Наши исходники собираются со строгим набором предупреждений (`-Wall -Wextra
-Wpedantic -Wunused …`, `/W4` у MSVC; `CHUI_STRICT_WARNINGS=OFF` — отключить):
сборка должна быть без единого предупреждения. CI — `.github/workflows/ci.yml`,
два прогона (с tree-sitter и без); оба обязаны собираться и проходить тесты.

## Тесты

```bash
cmake --build build && ctest --test-dir build --output-on-failure
```

Один бинарник `build/tests/chui_tests` (Qt Test), экран не нужен: `QClipboard`
живёт на offscreen-платформе. Исходники тестов — по файлу на тему
(`tests/AiTests.cpp`, `tests/LspTests.cpp`, `tests/ProjectTests.cpp` и так
далее), общие include — `tests/TestCommon.h`, помощники —
`tests/TestSupport.h`, живые фикстуры языковых серверов —
`tests/LspFixtures.h`, расписание прогонов — `tests/main.cpp`. Живые прогоны и
замеры выключены по умолчанию и включаются флагами `CHUI_WEB_LIVE=1`,
`CHUI_AI_LIVE=1`, `CHUI_INDEX_BIG=<корень>`; языковые серверы в тестах
подменяются заглушками, а в приложении отключаются `CHUI_LSP_OFF=1`.

Проверка QML (ожидаемый результат — ноль предупреждений):

```bash
cmake --build build --target chui_ide_qmllint
```

## Запуск

Бинарник самодостаточный: QML и шрифты вкомпилированы в него (qrc),
`QML_IMPORT_PATH`, `install` и копирование `qml/` рядом с бинарником не нужны.
Корень проекта берётся из аргумента, а без аргумента — **из текущего каталога
(cwd)**, не из места, где лежит бинарник:

```bash
./build/chui_ide                      # корень — cwd (запуск из корня репозитория)
./build/chui_ide ~/code/myproj        # корень — указанный каталог
./build/chui_ide ~/code/myproj/a.cpp  # откроет a.cpp, корень — его каталог

cd build && ./chui_ide                # ❌ в дереве будет build/, а не проект
```

`./run.sh` подставляет корень репозитория сам.

Проверка без ручного тыканья живёт в отдельном бинарнике `chui_smoke`: в
продукте `chui_ide` отладочных путей нет вовсе (сценарии в `src/main.cpp` под
`CHUI_SMOKE`, отладочные входы моделей под `CHUI_DEBUG_HOOKS`). Собирается по
требованию — в обычную сборку не входит:

```bash
cmake --build build --target chui_smoke
CHUI_DEBUG_DUMP=1 ./build/chui_smoke src/main.cpp   # печатает диагностику и выходит
```

Остальные отладочные хуки (`CHUI_DEBUG_SHOT`, `CHUI_DEBUG_SHOT_MS`,
`CHUI_DEBUG_UI`, `CHUI_DEBUG_SEQ`, `CHUI_DEBUG_AI_*`, `CHUI_SESSION_JSON` и
прочие) читаются и объясняются в `src/main.cpp` — там же видно, что каждый
проверяет.

## Настройки

Ini-файлы, снимок сессии и состояние дерева проводника лежат в
`QStandardPaths::AppConfigLocation` (Linux: `~/.config/Saintdizen/chui_iDE`):
`ai.ini`, `lsp.ini`, `editor.ini`, `python.ini`, `terminal.ini`,
`session.json`, `tree.json`. Путь каждого подменяется переменной окружения —
`CHUI_AI_INI`, `CHUI_LSP_INI`, `CHUI_EDITOR_INI`, `CHUI_PYTHON_INI`,
`CHUI_TERMINAL_INI`, `CHUI_SESSION_JSON`, `CHUI_TREE_JSON` (так делают тесты и
портативный запуск). В `tree.json` хранится раскрытие, выбор и прокрутка
дерева — отдельно для каждого корня проекта, поэтому открытие второго проекта
не стирает первый.
