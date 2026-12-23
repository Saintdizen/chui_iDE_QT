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
Без аргумента сначала открывается **стартовое окно** (`qml/StartWindow.qml`):
недавние проекты, «Открыть папку…», «Клонировать репозиторий…» (`git clone`)
и «Новый проект…». Выбранный корень поднимает IDE следом; закрыли стартовое
окно — приложение вышло. «Закрыть проект» в меню возвращает к тому же
стартовому окну (главное прячется, выбор проекта — снова), а не оставляет
пустую IDE; закрыли стартовое окно — приложение вышло. С аргументом
стартового окна нет — IDE открывается
сразу на указанном проекте (или каталоге файла):

```bash
./build/chui_ide                      # стартовое окно: выбрать проект
./build/chui_ide ~/code/myproj        # корень — указанный каталог
./build/chui_ide ~/code/myproj/a.cpp  # откроет a.cpp, корень — его каталог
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

Стартовое окно смоук показывает по заказу: `CHUI_DEBUG_START=1` (с ним —
`CHUI_DEBUG_START_MODE=clone|new`, `CHUI_DEBUG_START_PICK=<папка>`,
`CHUI_DEBUG_START_CLONE=<адрес>,<папка>`, `CHUI_DEBUG_START_SHOT=<файл.png>`).
С ним же `CHUI_DEBUG_CLOSE_PROJECT=<мс>` — зовёт «Закрыть проект» без мыши:
окно прячется и стартовое окно показывается заново.

Остальные отладочные хуки (`CHUI_DEBUG_SHOT`, `CHUI_DEBUG_SHOT_MS`,
`CHUI_DEBUG_UI`, `CHUI_DEBUG_SEQ`, `CHUI_DEBUG_AI_*`, `CHUI_SESSION_JSON` и
прочие) читаются и объясняются в `src/main.cpp` — там же видно, что каждый
проверяет.

### Драйвер окна

Чтобы потыкать окно и осмотреть его без человека, смоук поднимает локальный
сокет (`--driver <путь>`): одна JSON-команда на строку, ответ —
`{ok, value, error}`. Действия: `click`, `doubleclick`, `rightclick` (по
`objectName` или `x`/`y`), `key` (`Ctrl+Shift+P`, `Enter`), `type`,
`drag`, `wheel`, `hover` (наведение без кнопок — подсказки и подсветка), `wait`,
`waitFor`, `set`. У `click`/`doubleclick`/`rightclick`/`drag`/`wheel` есть `index`
— какой по счёту из одноимённых видимых элементов (сверху вниз), так
нажимается нужная строка списка, у которой делегаты одного имени. Состояние без окружения: `open`
(хук корня QML, напр. `openApprovalsSheet`), `seed` (`feed` — лента без сети,
`thread` — разговор из файла, `approval` — правило, `profile` — профиль
провайдера, `message`/`tool` — строки ленты, `replies` — подмена ответа
модели), `chat` (вопрос через
композер, как у человека; `fake` — подменённый ответ модели: `text`,
`approval` — карточка подтверждения вызова, `tool`). Осмотр: `expect`, `dump`,
`find`, `overlaps`, `fits`, `shot` (PNG; с `name` — кадр одного элемента, `pad`
— запас вокруг), `inspect`. У `overlaps`/`fits`/`find`/`inspect` есть `max` —
сколько допустимо (у `fits` обрезанный и перенесённый текст — не дефект, у
`find` — число совпадений), а у `find` есть `visible` — только то, что видит
человек (скрытая строка в дереве есть, на экране её нет). С `max` шаг падает
сам, и сценарий проверяет вид без человека. У числового свойства в `expect`
вместо точного `value` бывают `min`/`max` — «поле не сжалось до щепки»,
«стрелка не шире значка»: точное число тут зависело бы от шрифта и ширины окна.
У `expect`/`waitFor` есть `index` — какая по счёту из одноимённых видимых:
строки списка (делегаты ListView) зовутся одинаково, и «первая строка» — та,
что сверху (той же нумерацией, что у `click`).
У кнопок окон есть имена `dialogAccept`/`dialogCancel` — у самих окон имена
свои (`turnWritesSheet`, `approvalsSheet`). У
`expect`/`waitFor` есть условие `ocr`: снимок
делает окно, текст с него читает tesseract — для того, что нарисовано, а в
дерево не попало (подсказка при наведении — попап в overlay); `absent: true`
переворачивает условие — этого текста на снимке быть не должно (спрятанная
сворачиванием строка: в TextEdit текст цел, а глазом её нет). Команды и поля — в
`src/app/WindowDriver.cpp` (только `chui_smoke` и тесты — в продукте этого
входа нет). Клиент — `tools/drive-client.py`, сценарий целиком:

```bash
./run.sh --drive tools/scenarios/smoke.jsonl          # offscreen
./run.sh --drive-x11 :99 tools/scenarios/layout-ru.jsonl   # свой Xvfb: X-мышь/клавиатура, раскладка ОС
./run.sh --drive-display tools/scenarios/smoke.jsonl  # то же, что --drive-x11 с дисплеем :99
./run.sh --drive tools/scenarios/approvals-sheet.jsonl  # окно «Правила подтверждений»
./run.sh --drive tools/scenarios/ai-profiles.jsonl     # профили провайдеров в разделе AI
./run.sh --drive tools/scenarios/folding.jsonl         # сворачивание по отступу и направляющие
CHUI_DRIVE_ROOT=/tmp/chui-drive-review/project \
    ./run.sh --drive tools/scenarios/edit-review.jsonl     # дифф правки агента в редакторе
CHUI_DRIVE_ROOT=/tmp/chui-drive-multibuf/project \
    ./run.sh --drive tools/scenarios/multi-buffer.jsonl    # мультибуфер: поиск и «Проблемы»
CHUI_DRIVE_ROOT=/tmp/chui-drive-history/project \
    ./run.sh --drive tools/scenarios/file-history.jsonl    # окно «История файла»
CHUI_DRIVE_ROOT=/tmp/chui-drive-undo/project \
    ./run.sh --drive tools/scenarios/undo-step-back.jsonl   # «шаг назад» в стеке снимков
CHUI_DRIVE_ROOT=/tmp/chui-drive-threads/project \
    ./run.sh --drive tools/scenarios/chat-threads.jsonl      # «Разговоры»: отбор по проекту, переименование
CHUI_DRIVE_ROOT=/tmp/chui-drive-notes/project \
    ./run.sh --drive tools/scenarios/settings-notes.jsonl    # заметки о настройках (композер и раздел AI)
CHUI_DRIVE_ROOT=/tmp/chui-drive-lsp/project \
    ./run.sh --drive tools/scenarios/lsp-init-hint.jsonl     # подсказка initHint в настройках LSP
CHUI_DRIVE_ROOT=/tmp/chui-drive-find/project \
    ./run.sh --drive tools/scenarios/find-history.jsonl      # история замены (find.json)

./run.sh --drive-x11 :99 tools/scenarios/hover-ocr.jsonl   # подсказка, прочитанная OCR'ом
CHUI_DRIVE_ROOT=/tmp/chui-drive-drag/project \
    ./run.sh --drive-x11 :99 tools/scenarios/drag-outside.jsonl  # бросок из чужого окна
python3 tools/drive-client.py --socket /tmp/chui.sock '{"cmd":"dump"}'
```

Режим `--drive-x11` (и `--drive-display`) поднимает свой Xvfb (если дисплея
ещё нет) и запускает окно на `QT_QPA_PLATFORM=xcb` — Wayland из окружения
выключается, иначе Qt уйдёт в wayland и окна в X не будет. Зачем: только
настоящий X даёт то, чего не может `QTest` — раскладку ОС, живая клавиатура и
мышь. Шаги сценария, которые выполняет сам клиент на стороне X:
`{"cmd":"layout","set":"ru"}` (setxkbmap) и `{"cmd":"xdotool",...}`
(`key` — имя или hex-keysym, `type`, `move`, `click`, `drag`, `wheel`,
`focus`, `window`). Нужны `xvfb` (Xvfb), `xdotool`, `x11-xkb-utils`
(setxkbmap); без них шаг — ошибка словами, offscreen-режиму они не нужны.

Два шага клиента смотрят на готовый кадр (`shot`), а не на дерево (Pillow,
`python3-pil`): `{"cmd":"pixels","path":"…png","color":"#2f2f34","min":200}`
— сколько пикселей цвета `color` на снимке (допуск `tolerance`, по умолчанию 8;
`min`/`max` — сколько ждём), так спрашивается то, что рисует Canvas
(направляющие отступов: в дереве свойств их нет);
`{"cmd":"diff","before":"a.png","after":"b.png","allow":40}` — кадр до и
кадр после, сдвинулось ли (тот же попиксельный дифф, что у эталонов).
Третий смотрит в файл на диске: `{"cmd":"file","path":"…","contains":"…",
"absent":true}` — что приложение записало (снимок сессии, файл после Ctrl+S
в буфере правок); без `path` — снимок сессии сценария (CHUI_SESSION_JSON),
а с `which` — файл состояния прогона по имени: `find`, `ai`, `lsp`, `editor`,
`python`, `terminal`, `tree`, `session` (путь к нему — во временном каталоге
проводки, сценарию его знать неоткуда).

Чужое окно в том же X — это ещё три шага клиента: `prepare` (папки, файлы и
`generate` — файл из повторов строки `text` `lines` раз: мегабайтный файл на
диске, но не в JSON сценария), `spawn`/`kill` (программа помощника по имени; ей нужен дисплей, а
в offscreen `DISPLAY` из окружения шагов снимается). У `xdotool drag` есть
`fromWindow` — заголовок/класс окна-источника (точка старта в нём) и
`to: {"name": "treeDropArea"}` — цель в окне приложения: его центр берётся из
`dump`, к нему прибавляется положение окна. Так работает
`tools/scenarios/drag-outside.jsonl`: `tools/scenarios/drag-source.qml` под
`qml6` — отдельный процесс со своим окном, тянет файл настоящим `QDrag`
(на X11 — XDND). Корень проекта у такого сценария свой — `CHUI_DRIVE_ROOT`
(бросок копирует файл в проект, а не в репозиторий).

Проводка у `run.sh` и ctest одна — `tools/drive-run.py`: он поднимает окно,
ждёт сокет, гоняет сценарий, гасит окно и (по `--compare`) сверяет последний
кадр `shot` с эталоном `tools/baselines/<режим>/<имя>.png`:

```bash
CHUI_DRIVE_BASELINE=smoke ./run.sh --drive tools/scenarios/smoke.jsonl             # сверка
CHUI_DRIVE_BASELINE_UPDATE=smoke ./run.sh --drive tools/scenarios/smoke.jsonl      # новый эталон
```

Состояние окна (история, `ai.ini`, снимок сессии, дерево) на каждый прогон
— своё, во временном каталоге: иначе вкладки одного сценария всплывают в
кадре следующего. Ручной `chui_smoke --driver` без этих переменных пишет в
`/tmp/chui_ide_debug/` — боевых файлов не трогает. В кадр попадает всё окно,
включая строку git в статусбаре («изменено N / не отслеживается M»): эталон
такого сценария показывает и состояние репозитория на момент записи.

«Глаза» на снимке окна — в `tools/`: `screenshot-ocr.py` читает текст
(tesseract, `rus+eng`; без tesseract в PATH — ошибка и код 2),
`screenshot-diff.py` показывает, что сдвинулось: доля и прямоугольник
изменённых пикселей, `--out` — карта изменений. Эталон привязан к режиму
отрисовки (offscreen и Xvfb рисуют по-разному: один и тот же кадр расходится
на 9% пикселей), а допуск на пиксели (мигающий курсор — 16 px в полоске 1×16)
пишется рядом с кадром в сценарии: `"allow": 40`.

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

Софтверный композитинг ленты чата (WebEngine) включён по умолчанию:
`--disable-gpu-compositing` дописывается к `QTWEBENGINE_CHROMIUM_FLAGS`.
Он нужен, потому что на быстром перетаскивании ручки панели чата правый
край ленты дрожит (Chromium не успевает пересоздать GPU-текстуру под новую
ширину). `CHUI_SOFT_WEB=0` возвращает GPU-композитинг — он выгоднее, если
в ленте тяжёлые CSS-анимации и видео: на CPU это дороже.

Значки ленты (знак инструмента в шапке карточки вызова, лампа размышлений,
кнопки действий) — те же файлы `qml/assets/*.svg`, что у остального
интерфейса, но рисует их страница: `ChatFeedHtml` кладёт содержимое SVG в
CSS-маску (`data:`-URL в base64), а цвет даёт `currentColor`, поэтому значок
красится тем же токеном, что и подпись рядом, и обходится без MultiEffect.
Правило «имя инструмента → файл значка» живёт в
`ChatFeedHtml::iconFileForTool` и проверяется `TestFeedIcons` в
`tests/ChatFeedTests.cpp` по списку инструментов из схемы: новый инструмент
без своего значка — красный тест.

Ширина и высота страницы ленты (`ChatWebFeed.pageWidth/pageHeight`) уходят в
WebEngine сразу вслед за ручкой сплита, без задержки. Цена — на ходу, пока
Chromium отдаёт кадр нового размера (на круг-два позже геометрии
QML-элемента), Qt коротко растягивает прежнюю текстуру под новый размер.

## Открытый проект считается доверенным кодом

Каталог проекта — не данные, а чужие программы, которые IDE запускает сама:

- `.venv/bin/python` (и другие интерпретаторы из проекта) — Python-плагины и
  проверки идут выбранным интерпретатором, а он лежит в дереве и приезжает
  вместе с архивом;
- git-хуки и `git` из `PATH` с рабочим каталогом проекта; `core.fsmonitor` и
  `core.pager` из `.git/config` — это командные строки, поэтому статус
  вызывается как `git -c core.fsmonitor=false -c core.pager=cat status …`;
- задачи сборки, тесты и всё, что запускает раздел «Терминал».

Сеть при этом закрыта отдельно: `web_fetch` и браузер агента не ходят на
localhost, в RFC1918 и к метаданным облака (в том числе через IPv4-mapped
IPv6), ключ API уходит только по `https` (исключение — `http` на loopback),
профиль браузера — временный каталог 0700, а `CHUI_BROWSER_BIN` принимается
только как обычный исполняемый файл владельца. Если репозиторий не вызывает
доверия — не открывайте его (или отключите Python-плагины и git в настройках).
