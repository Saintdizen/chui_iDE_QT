import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import ChuiIde
import QtQuick.Layouts

// Третья панель рабочей области — переписка с AI-ассистентом.
// Вид повторяет остальные островки (Island + Theme), а история и сеть живут
// в ChatController: QML только показывает и отправляет.
Island {
    id: panel

    // Документ активной вкладки — источник контекста для вопроса.
    property var activeDocument: null
    property bool useContext: true

    readonly property string contextFile: {
        const doc = panel.activeDocument;
        if (!doc || !doc.filePath)
            return "";
        const parts = String(doc.filePath).split("/");
        return parts[parts.length - 1];
    }

    // Композер не держит клавиатуру: после вопроса фокус уходит наружу
    // (в редактор), чтобы дальше работать горячими клавишами, не кликая.
    signal submitted()

    // ── Состояние композера ───────────────────────────────────────────
    // Вложения и упоминания живут в массивах, а не в тексте поля: текст
    // остаётся вопросом, файлы — отдельным payload (их читает C++).
    property var attachments: []
    property var mentions: []
    // Подсказки «/» (команды) и «@» (файлы проекта).
    property bool suggestOpen: false
    property string suggestKind: ""
    property int suggestIndex: 0
    property var suggestItems: []
    // Разовая подсказка композера: «не больше 8 файлов», «файл великоват»…
    property string composerNotice: ""
    // Секунды текущего хода — показываются рядом со статусом.
    property int busySeconds: 0

    readonly property var composerCommands: [
        { key: "/explain", title: "Объяснить код", hint: "что делает, риски" },
        { key: "/fix", title: "Найти и исправить ошибку", hint: "причина и правка" },
        { key: "/tests", title: "Тесты на изменение", hint: "что и как проверять" },
        { key: "/review", title: "Ревью кода", hint: "баги, краевые случаи" },
        { key: "/plan", title: "План шагами", hint: "без правок" }
    ]

    // Команда — первое слово вопроса, если оно из списка. Проверяет и C++,
    // здесь она нужна, чтобы подсветить и не отправить мусор.
    function composerCommand(text) {
        const first = String(text).split(/\s+/)[0].toLowerCase();
        for (let i = 0; i < composerCommands.length; ++i) {
            if (composerCommands[i].key === first)
                return first;
        }
        return "";
    }

    function notice(text) {
        composerNotice = text;
        if (text.length > 0)
            noticeTimer.restart();
    }

    function pathOfUrl(url) {
        var text = String(url);
        if (text.indexOf("file://") === 0)
            text = decodeURIComponent(text.substring(7));
        return text;
    }

    function baseName(path) {
        const parts = String(path).split("/");
        return parts[parts.length - 1] || String(path);
    }

    // Одно вложение по пути: диалог, перетаскивание и буфер обмена идут сюда,
    // поэтому путь — единственный общий вид у всех источников.
    function addAttachmentPath(path) {
        if (attachments.length >= 8) {
            notice("не больше 8 файлов на вопрос");
            return false;
        }
        const text = String(path);
        for (let i = 0; i < attachments.length; ++i) {
            if (attachments[i].path === text)
                return false;
        }
        const next = attachments.slice();
        next.push({ name: baseName(text), path: text });
        attachments = next;
        return true;
    }

    function addAttachment(url) {
        addAttachmentPath(pathOfUrl(url));
    }

    // Файлы, скопированные в файловом менеджере: QClipboard живёт в C++,
    // QML его не видит. Фокус при этом не трогаем — вложение можно добавить,
    // не забирая клавиатуру у редактора.
    function attachFromClipboard() {
        const files = ClipboardHelper.files();
        if (files.length === 0) {
            notice("в буфере нет файлов");
            return 0;
        }
        var added = 0;
        for (let i = 0; i < files.length; ++i) {
            if (attachments.length >= 8) {
                notice("не больше 8 файлов на вопрос");
                return added;
            }
            if (addAttachmentPath(files[i].path))
                ++added;
        }
        if (added > 0)
            notice("вложено из буфера: " + filesCountText(added));
        return added;
    }

    // «1 файл / 2 файла / 5 файлов» — подсказка в меню «+» и в извещении
    // композера; в QML нет ни plural, ни tr с числом.
    function filesCountText(n) {
        if (n === 0)
            return "нет файлов";
        const tail = n % 100;
        if (tail >= 11 && tail <= 14)
            return n + " файлов";
        if (n % 10 === 1)
            return n + " файл";
        if (n % 10 === 2 || n % 10 === 3 || n % 10 === 4)
            return n + " файла";
        return n + " файлов";
    }

    // Сколько файлов лежит в буфере — читаем при открытии меню «+», а не на
    // каждом кадре: обращение к QClipboard дёргает систему.
    property var clipboardFiles: []

    function refreshClipboardFiles() {
        clipboardFiles = ClipboardHelper.files();
        return clipboardFiles;
    }

    function removeAttachment(index) {
        const next = attachments.slice();
        next.splice(index, 1);
        attachments = next;
    }

    function addMention(item) {
        for (let i = 0; i < mentions.length; ++i) {
            if (mentions[i].path === item.path)
                return;
        }
        const next = mentions.slice();
        next.push({ name: item.name, path: item.path, relPath: item.relPath });
        mentions = next;
    }

    function removeMention(index) {
        const next = mentions.slice();
        next.splice(index, 1);
        mentions = next;
    }

    // Токен под курсором: «/…» в начале строки или «@…» после пробела.
    function suggestionToken() {
        const pos = input.cursorPosition;
        const head = input.text.substring(0, pos);
        const match = head.match(/(^|\s)([\/@])([^\s]*)$/);
        if (!match)
            return null;
        if (match[2] === "/" && match.index !== 0)
            return null;
        return { trigger: match[2], query: match[3],
                 start: match.index + match[1].length, end: pos };
    }

    function refreshSuggestions() {
        const token = suggestionToken();
        if (!token || !input.activeFocus) {
            suggestOpen = false;
            fileDebounce.stop();
            return;
        }
        if (token.trigger === "@") {
            // Поиск файлов обходит проект синхронно — ждём паузу в наборе,
            // чтобы не сканировать дерево на каждую букву.
            suggestKind = "file";
            fileDebounce.restart();
            return;
        }
        fileDebounce.stop();

        const query = token.query.toLowerCase();
        var items = [];
        for (let i = 0; i < composerCommands.length; ++i) {
            const command = composerCommands[i];
            // Ключ команды хранится с «/», запрос — без него.
            if (query.length === 0 || command.key.substring(1).indexOf(query) === 0)
                items.push({ key: command.key, title: command.title, hint: command.hint });
        }
        suggestKind = "command";
        suggestItems = items;
        suggestIndex = 0;
        suggestOpen = items.length > 0;
    }

    function loadFileSuggestions() {
        const token = suggestionToken();
        if (!token || token.trigger !== "@" || !input.activeFocus) {
            suggestOpen = false;
            return;
        }
        const query = token.query.toLowerCase();
        var items = [];
        // Файлы ищет дерево проекта: у него уже есть потолок и пропуск build/.
        if (typeof controller !== "undefined" && controller && controller.fileTree) {
            const files = controller.fileTree.listFiles(query, 8);
            for (let i = 0; i < files.length; ++i) {
                items.push({ path: files[i].path, relPath: files[i].relPath,
                             name: files[i].name, title: files[i].name,
                             hint: files[i].relPath });
            }
        }
        suggestItems = items;
        suggestIndex = 0;
        suggestOpen = items.length > 0;
    }

    function applySuggestion(index) {
        const token = suggestionToken();
        if (!token || index < 0 || index >= suggestItems.length)
            return;
        const item = suggestItems[index];
        var insert = "";
        if (suggestKind === "command") {
            insert = item.key + " ";
        } else {
            insert = "@" + item.relPath + " ";
            addMention(item);
        }
        input.text = input.text.substring(0, token.start) + insert
                     + input.text.substring(token.end);
        input.cursorPosition = token.start + insert.length;
        suggestOpen = false;
        input.forceActiveFocus();
    }

    function submit() {
        const text = input.text.trim();
        if (text.length === 0)
            return;

        // Один словарь на весь запрос: вопрос, команда, вложения, упоминания
        // и контекст активного файла. Что из этого уйдёт модели, решает C++.
        var payload = {
            text: text,
            command: composerCommand(text),
            attachments: attachments,
            mentions: mentions
        };
        if (panel.useContext && panel.contextFile.length > 0 && panel.activeDocument) {
            payload.contextName = panel.contextFile;
            payload.contextText = panel.activeDocument.text;
        }
        ChatController.sendRequest(payload);

        input.text = "";
        attachments = [];
        mentions = [];
        suggestOpen = false;
        composerNotice = "";
        // Композер клавиатуру не держит: гасим фокус поля, а Main.qml отдаёт
        // его редактору — дальше работают горячие клавиши, без лишнего клика.
        input.focus = false;
        panel.submitted();
    }

    // Чип файла в композере: вложение или упоминание. Крестик убирает файл
    // из запроса, текст вопроса при этом не трогается.
    component ComposerChip: Rectangle {
        id: chip
        property string label: ""
        signal removed()

        implicitWidth: chipRow.implicitWidth + 16
        implicitHeight: 22
        radius: 6
        color: Theme.control

        RowLayout {
            id: chipRow
            anchors.centerIn: parent
            spacing: 6

            Label {
                text: chip.label
                color: Theme.textSecondary
                font.family: Theme.uiFont
                font.pixelSize: 11
                elide: Text.ElideMiddle
                Layout.maximumWidth: 150
            }

            Label {
                text: "×"
                color: chipHover.hovered ? Theme.text : Theme.textTertiary
                font.pixelSize: 12

                HoverHandler { id: chipHover }
                TapHandler { onTapped: chip.removed() }
            }
        }
    }

    // Пункт меню композера: 24 px, подпись слева, подсказка справа.
    // Недоступный пункт гаснет, но остаётся на месте — меню не прыгает.
    component ComposerMenuItem: Rectangle {
        id: menuItem
        property string label: ""
        property string hint: ""
        property bool available: true
        signal tapped()

        height: 24
        radius: Theme.radius
        color: (menuItemHover.hovered && available) ? Theme.control : "transparent"

        Text {
            anchors.verticalCenter: parent.verticalCenter
            anchors.left: parent.left
            anchors.leftMargin: 8
            anchors.right: hintItem.left
            anchors.rightMargin: 8
            text: menuItem.label
            elide: Text.ElideRight
            color: menuItem.available ? Theme.textSecondary : Theme.textDisabled
            font.family: Theme.uiFont
            font.pixelSize: 12
        }

        Text {
            id: hintItem
            anchors.verticalCenter: parent.verticalCenter
            anchors.right: parent.right
            anchors.rightMargin: 8
            text: menuItem.hint
            color: Theme.textTertiary
            font.family: Theme.uiFont
            font.pixelSize: 10
        }

        HoverHandler {
            id: menuItemHover
            cursorShape: menuItem.available ? Qt.PointingHandCursor : Qt.ArrowCursor
        }

        TapHandler {
            onTapped: if (menuItem.available) menuItem.tapped()
        }
    }

    // Ctrl+Shift+V — вложить файлы из буфера, не трогая поле ввода: обычный
    // Ctrl+V остаётся за полем, он вставляет текст. В редакторе это сочетание
    // ничего не делает, поэтому конфликта нет.
    Shortcut {
        sequences: ["Ctrl+Shift+V"]
        enabled: panel.visible
        onActivated: panel.attachFromClipboard()
    }

    Timer {
        id: noticeTimer
        interval: 4000
        onTriggered: panel.composerNotice = ""
    }

    // Пауза в наборе перед поиском файлов для «@»: обход проекта не на каждую букву.
    Timer {
        id: fileDebounce
        interval: 140
        onTriggered: panel.loadFileSuggestions()
    }

    // Секунды хода: тикают, только пока агент работает.
    Timer {
        id: busyClock
        interval: 1000
        repeat: true
        running: ChatController.busy
        onRunningChanged: if (!running) panel.busySeconds = 0
        onTriggered: panel.busySeconds += 1
    }

    // QML не даёт доступа к буферу обмена напрямую: невидимый TextEdit
    // копирует выделенное — этим пользуется кнопка «копировать» в блоке кода.
    TextEdit {
        id: clipper
        visible: false
    }

    function copyToClipboard(text) {
        clipper.text = text;
        clipper.selectAll();
        clipper.copy();
    }

    // Длительности в шапках карточек: до секунды — миллисекунды, дальше —
    // секунды с одним знаком. Запятая, а не точка: интерфейс русский.
    function formatMs(ms) {
        if (ms <= 0)
            return "";
        return ms < 1000 ? ms + " мс" : (ms / 1000).toFixed(1).replace(".", ",") + " с";
    }

    // Инструменты агента (list_dir/read_file/search_text/write_file) работают только
    // внутри открытого проекта — корень отдаёт контроллер приложения.
    Binding {
        target: ChatController
        property: "projectRoot"
        value: controller && controller.projectPath ? controller.projectPath : ""
        restoreMode: Binding.RestoreNone
    }

    // Варианты пилюль композера. Ключи те же, что у ChatController.mode/access/effort.
    readonly property var modeOptions: [
        { key: "ask", title: "Вопрос" },
        { key: "agent", title: "Агент" },
        { key: "plan", title: "План" }
    ]
    readonly property var accessOptions: [
        { key: "ask", title: "Спрашивать" },
        { key: "full", title: "Полный доступ" }
    ]
    readonly property var modelOptions: {
        var list = ChatController.availableModels
        var out = []
        for (var i = 0; i < list.length; ++i)
            out.push({ key: list[i], title: list[i] })
        if (out.length === 0)
            out.push({ key: ChatController.modelName, title: ChatController.modelName })
        return out
    }
    readonly property var effortOptions: [
        { key: "auto", title: "Авто" },
        { key: "low", title: "Низкая" },
        { key: "medium", title: "Средняя" },
        { key: "high", title: "Высокая" }
    ]
    // Плотность ленты. Выбор живёт в ChatController (переживает перезапуск)
    // и настраивается в шторке AI: здесь — только правила показа, что
    // свёрнуто, а что раскрыто.
    readonly property string density: ChatController.density

    title: "AI-чат"

    // Шапки у панели нет: модель и режим выбираются пилюлями композера,
    // настройки и очистка переписки живут в меню окна.
    headerVisible: false

    function openSettings() { aiSettings.open() }
    function clearChat() { ChatController.clear() }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 6
        spacing: 6

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ListView {
                id: log
                objectName: "chatLog"
                anchors.fill: parent
                clip: true
                // Поля от краёв панели: без них текст липнет к рамке островка.
                // Слева 12 (+6 от Column) и справа 12 — под полосу прокрутки.
                anchors.leftMargin: Theme.chatPadding
                anchors.rightMargin: Theme.chatPadding
                anchors.topMargin: 4
                // Плотность меняет ритм ленты и сами делегаты. База — 12 px:
                // 16 между репликами добавляет topGap делегата.
                spacing: panel.density === "compact" ? 8 : Theme.chatSpacing
                // reuseItems: шаг агента дописывает сообщения пачками, и без
                // переиспользования каждый шаг создавал и убивал все делегаты
                // ленты. Состояние разворотов из-за этого живёт в модели.
                reuseItems: true
                cacheBuffer: 2000
                boundsBehavior: Flickable.StopAtBounds
                model: ChatController
                onCountChanged: requestStick()
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                // Автоскролл: держимся за низ, пока пользователь сам не отлистал
                // вверх. Отлистал — лента стоит, иначе читать невозможно.
                property bool autoScroll: true
                // Прилипаем, если до низа не больше этого — чтобы небольшой зазор
                // от движения колеса не считался уходом вверх.
                readonly property real stickSlack: 32
                // Если контента меньше окна — прокрутки нет, прилипание не нужно.
                readonly property bool contentFits: contentHeight <= height + stickSlack
                // Позиция ленты на прошлом событии: по её движению видно, кто
                // сдвинул ленту — пользователь или наше прилипание.
                property real lastContentY: contentY

                // Прилипание НЕ выполняется на каждое событие. Шаг агента — это
                // пачка вставок: каждая карточка поднимает contentHeight, двигает
                // contentY и создаёт делегаты. Раньше на каждое такое событие
                // звался positionViewAtEnd(), а он тут же менял contentY и заводил
                // следующий круг: десятки пересчётов вёрстки в секунду, и UI-поток
                // целиком занят прокруткой. Теперь события только взводят таймер —
                // не больше одной прокрутки на кадр.
                function requestStick() {
                    if (!autoScroll || contentFits || stickTimer.running)
                        return
                    stickTimer.start()
                }

                Timer {
                    id: stickTimer
                    interval: 16
                    repeat: false
                    onTriggered: {
                        if (!log.autoScroll)
                            return
                        log.positionViewAtEnd()
                        // Высота делегатов доезжает поэтапно (шрифты, развороты,
                        // подсветка) — догоняем низ вторым проходом, но только если
                        // первый не довёл: без этой проверки крутилась бы карусель.
                        Qt.callLater(function() {
                            if (log.autoScroll && !log.atYEnd)
                                log.positionViewAtEnd()
                        })
                    }
                }

                onContentHeightChanged: requestStick()

                // Отлипание считаем по самой ленте, а не по таймеру «тишины».
                // Пока идёт шаг агента, записи прибывают каждые 100–200 мс: прилипание
                // срабатывает постоянно, сторож простоя не успевал взвестись, и колесо
                // откатывалось назад — историю во время действий было не прочесть.
                // Прилипание двигает ленту только к низу, поэтому уменьшение contentY —
                // всегда действие пользователя (колесо или перетаскивание). Уменьшение
                // у самого низа не считается: так подтягивается лента, когда карточка
                // над окном свернулась и контент стал ниже.
                onContentYChanged: {
                    if (contentY < lastContentY - 1 && !atYEnd)
                        autoScroll = false
                    lastContentY = contentY
                }

                // Вернулся к низу — снова следим за новыми записями.
                onAtYEndChanged: if (atYEnd) autoScroll = true

                // Внизу — только «воздух», чтобы плавающая кнопка «к новым»
                // не закрывала последнее сообщение. Сама кнопка лежит поверх
                // ленты: footer уезжает вместе с контентом и был бы виден
                // только у самого низа, то есть ровно тогда, когда не нужен.
                footer: Item {
                    width: log.width
                    height: log.autoScroll ? 0 : 30
                }

                delegate: Item {
                    id: messageRow
                    required property string kind
                    required property string text
                    required property string thinking
                    required property bool pending
                    required property var blocks
                    // Роли карточки инструмента и её разворота. Состояние —
                    // в модели: делегаты переиспользуются (reuseItems), и
                    // локальный bool переехал бы на соседнее сообщение.
                    required property string toolName
                    required property string toolSummary
                    required property int toolMs
                    required property bool toolOk
                    required property bool toolExpanded
                    required property bool thinkingExpanded
                    required property int thinkingMs
                    // Карточка вопроса ask_user: варианты ответа, признак
                    // закрытия и сам ответ — тоже в модели (reuseItems).
                    required property var promptOptions
                    required property bool promptAnswered
                    required property string promptAnswer
                    required property int index

                    readonly property bool mine: kind === "user"
                    readonly property bool notice: kind === "notice"
                    // Ошибка сети/API — отдельная карточка с красной рамкой:
                    // иначе она неотличима от обычного текста ответа.
                    readonly property bool isError: kind === "error"
                    // Вывод инструмента — служебная запись: свёрнута по умолчанию,
                    // разворачивается кликом по шапке.
                    readonly property bool isTool: kind === "tool"
                    // Вопрос пользователю — не инструмент: своя карточка
                    // с кнопками вариантов и полем своего ответа.
                    readonly property bool isPrompt: kind === "prompt"
                    // «Плотная» прячет удачные вызовы инструментов: остаются
                    // ошибки и сам ответ. Ошибки не прячем никогда.
                    readonly property bool folded: isTool && panel.density === "compact" && toolOk
                    // Гибридная вёрстка: пузырь — только у реплики пользователя,
                    // ответ агента — плоское полотно во всю ширину ленты.
                    readonly property bool plain: !mine && !notice && !isError && !isPrompt
                    readonly property bool showThinking: thinking.length > 0
                                                         && panel.density !== "compact"

                    width: log.width
                    // Ритм ленты: 12 px даёт spacing самого ListView, ещё 4
                    // добавляем в начале новой «смысловой» реплики — итого 16
                    // между вопросом и ответом, но 12 внутри одной реплики.
                    readonly property int topGap: index === 0 ? 0
                                                 : (mine || notice || isError || isPrompt) ? 4 : 0
                    height: visible ? topGap + bubble.height : 0
                    visible: !folded

                    // Натуральная ширина реплики для «обнимающих» карточек
                    // (свой пузырь и notice). implicitWidth Column для этого не
                    // годится: ширина детей задаётся от родителя, поэтому
                    // колонка мерила нули (Rect → Column → Item → Label
                    // сходились в 0, пузырь сжимался до 16 px, текст
                    // пользователя не рисовался вовсе). Отдельный невидимый
                    // Label считает implicitWidth от строки, от раскладки не
                    // зависит — цикла нет.
                    readonly property real hugWidth: measurer.implicitWidth

                    Label {
                        id: measurer
                        visible: false
                        // Меряем только «обнимающие» карточки: плоскому тексту
                        // мерить нечего (он и так во всю ленту), а его строка
                        // бывает огромной (вывод инструмента).
                        text: messageRow.mine || messageRow.notice ? messageRow.text : ""
                        textFormat: Text.PlainText
                        wrapMode: Text.NoWrap
                        font.family: Theme.uiFont
                        font.pixelSize: messageRow.mine ? Theme.chatFontSize
                                                        : Theme.chatSecondaryFontSize
                    }

                    Rectangle {
                        id: bubble
                        // Ширина у всех веток — ОДНА привязка (см. width ниже).
                        // Анкоры только по вертикали и по стороне выравнивания.
                        anchors.top: parent.top
                        anchors.topMargin: messageRow.topGap
                        anchors.right: messageRow.mine ? parent.right : undefined
                        anchors.left: messageRow.mine ? undefined : parent.left

                        // Внутренние поля пузыря: 14 по горизонтали и 12 по
                        // вертикали. У плоского полотна полей нет — воздух
                        // даёт отступ самого ListView.
                        readonly property int padH: messageRow.plain || messageRow.isPrompt ? 0 : 14
                        readonly property int padV: messageRow.plain || messageRow.isPrompt ? 0 : 12

                        // Плоское полотно и карточка ошибки — во всю ленту,
                        // «обнимающие» — по измеренному тексту, но не шире
                        // 82% (иначе пузырь съедает воздух и лента читается
                        // как простыня).
                        width: messageRow.plain || messageRow.isError || messageRow.isPrompt
                               ? messageRow.width
                               : Math.min(Math.ceil(messageRow.hugWidth) + 2 + 2 * padH,
                                          Math.round(messageRow.width * 0.82))
                        height: bubbleColumn.implicitHeight + 2 * padV
                        // Радиусы: у пузыря пользователя три угла крупных,
                        // а нижний со стороны ленты поджат — читается как
                        // «хвост» и задаёт сторону реплики.
                        topLeftRadius: messageRow.mine ? Theme.chatBubbleRadius : Theme.chatCardRadius
                        topRightRadius: messageRow.mine ? Theme.chatBubbleRadius : Theme.chatCardRadius
                        bottomLeftRadius: messageRow.mine ? Theme.chatBubbleRadius : Theme.chatCardRadius
                        bottomRightRadius: messageRow.mine ? Theme.chatBubbleTailRadius
                                                           : Theme.chatCardRadius
                        color: messageRow.mine ? Theme.chatBubble
                                               : messageRow.notice ? Theme.surfacePopup
                                                                   : messageRow.isError ? Theme.chatErrorFill
                                                                                        : "transparent"
                        border.width: messageRow.notice || messageRow.isError ? 1 : 0
                        border.color: messageRow.isError ? Theme.red : Theme.warning

                        Column {
                            id: bubbleColumn
                            anchors.top: parent.top
                            anchors.topMargin: bubble.padV
                            anchors.left: parent.left
                            anchors.leftMargin: bubble.padH
                            // Ширина ОДИН раз и только здесь, и только от
                            // пузыря: дети считают ширину от Column, Column от
                            // детей, и такой цикл уходил в 0 (текст не рисовался).
                            width: Math.max(0, bubble.width - 2 * bubble.padH)
                            topPadding: 0
                            bottomPadding: 0
                            leftPadding: 0
                            rightPadding: 0
                            spacing: 6

                            // Размышления модели: свёрнутая полоска
                            // [▸] размышления · 4.2 с [показать], разворот —
                            // серый курсив 12 px. Состояние разворота живёт
                            // в модели (reuseItems), текст в API не возвращается.
                            Rectangle {
                                id: thinkingCard
                                anchors.left: parent.left
                                anchors.right: parent.right
                                visible: messageRow.showThinking
                                height: thinkingColumn.implicitHeight
                                color: Theme.chatCard
                                topLeftRadius: Theme.chatCardRadius
                                topRightRadius: Theme.chatCardRadius
                                bottomLeftRadius: Theme.chatCardRadius
                                bottomRightRadius: Theme.chatCardRadius

                                Column {
                                    id: thinkingColumn
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    topPadding: 6
                                    bottomPadding: 6
                                    leftPadding: 12
                                    rightPadding: 12
                                    spacing: 4

                                    // Шапка-хитбокс: клик по пустому месту
                                    // RowLayout не ловит, поэтому MouseArea —
                                    // в обёртке, а не в самой раскладке.
                                    Item {
                                        width: parent.width
                                        height: thinkingRow.implicitHeight

                                        RowLayout {
                                            id: thinkingRow
                                            anchors.fill: parent
                                            spacing: 6

                                            Label {
                                                text: messageRow.thinkingExpanded ? "▾" : "▸"
                                                color: thinkingMouse.containsMouse ? Theme.accent
                                                                                  : Theme.textTertiary
                                                font.family: Theme.uiFont
                                                font.pixelSize: 10
                                            }

                                            Label {
                                                text: "размышления"
                                                color: thinkingMouse.containsMouse ? Theme.text
                                                                                  : Theme.textSecondary
                                                font.family: Theme.uiFont
                                                font.pixelSize: Theme.chatMetaFontSize
                                            }

                                            Label {
                                                visible: messageRow.thinkingMs > 0
                                                text: "· " + panel.formatMs(messageRow.thinkingMs)
                                                color: Theme.textTertiary
                                                font.family: Theme.uiFont
                                                font.pixelSize: Theme.chatMetaFontSize
                                            }

                                            Item { Layout.fillWidth: true }

                                            Label {
                                                text: messageRow.thinkingExpanded ? "свернуть"
                                                                                  : "показать"
                                                color: thinkingMouse.containsMouse ? Theme.accent
                                                                                  : Theme.textTertiary
                                                font.family: Theme.uiFont
                                                font.pixelSize: Theme.chatMetaFontSize
                                            }
                                        }

                                        MouseArea {
                                            id: thinkingMouse
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: ChatController.toggleThinking(messageRow.index)
                                        }
                                    }

                                    Label {
                                        width: parent.width
                                        visible: messageRow.thinkingExpanded
                                        text: messageRow.thinking
                                        textFormat: Text.PlainText
                                        wrapMode: Text.Wrap
                                        color: Theme.textTertiary
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.chatSecondaryFontSize
                                        font.italic: true
                                        lineHeight: 1.6
                                    }
                                }
                            }

                            // Карточка вызова инструмента: шапка
                            // [✓/✗] [имя] [сводка] [время] [подробнее].
                            // Имя, длительность, статус и сводка живут в модели,
                            // поэтому пересоздание делегата ничего не теряет.
                            Rectangle {
                                id: toolCard
                                anchors.left: parent.left
                                anchors.right: parent.right
                                visible: messageRow.isTool
                                height: toolHeaderRow.implicitHeight + 12
                                color: Theme.chatCard
                                topLeftRadius: Theme.chatCardRadius
                                topRightRadius: Theme.chatCardRadius
                                bottomLeftRadius: Theme.chatCardRadius
                                bottomRightRadius: Theme.chatCardRadius
                                // Ошибку инструмента не прячем и не красим в
                                // «предупреждение»: это сбой, а не совет.
                                border.width: messageRow.toolOk ? 0 : 1
                                border.color: Theme.red

                                RowLayout {
                                    id: toolHeaderRow
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    anchors.leftMargin: 12
                                    anchors.rightMargin: 12
                                    anchors.topMargin: 6
                                    spacing: 6

                                    Label {
                                        text: messageRow.toolOk ? "✓" : "✗"
                                        color: messageRow.toolOk ? Theme.green : Theme.red
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.chatMetaFontSize
                                        font.bold: true
                                    }

                                    Label {
                                        text: messageRow.toolName.length > 0 ? messageRow.toolName
                                                                             : "инструмент"
                                        color: Theme.textSecondary
                                        font.family: Theme.monoFont
                                        font.pixelSize: Theme.chatMetaFontSize
                                    }

                                    Label {
                                        Layout.fillWidth: true
                                        visible: messageRow.toolSummary.length > 0
                                        text: messageRow.toolSummary
                                        elide: Text.ElideRight
                                        color: Theme.textTertiary
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.chatMetaFontSize
                                    }

                                    Label {
                                        visible: messageRow.toolMs > 0
                                        text: panel.formatMs(messageRow.toolMs)
                                        color: Theme.textTertiary
                                        font.family: Theme.uiFont
                                        font.pixelSize: 10
                                    }

                                    Label {
                                        text: messageRow.toolExpanded ? "▾ свернуть"
                                                                      : "▸ подробнее"
                                        color: headerMouse.containsMouse ? Theme.accent
                                                                         : Theme.textTertiary
                                        font.family: Theme.uiFont
                                        font.pixelSize: 10
                                    }
                                }

                                // Хитбокс — по всей карточке: клик по пустому
                                // месту шапки тоже разворачивает вывод.
                                MouseArea {
                                    id: headerMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: ChatController.toggleTool(messageRow.index)
                                }
                            }

                            // Карточка вопроса ask_user: агент остановил шаг
                            // и ждёт решения. Пока ответа нет — варианты
                            // кнопками и поле своего ответа; после — карточка
                            // просто показывает, что выбрал пользователь.
                            Rectangle {
                                id: promptCard
                                anchors.left: parent.left
                                anchors.right: parent.right
                                visible: messageRow.isPrompt
                                height: promptColumn.implicitHeight + 20
                                color: Theme.chatCard
                                topLeftRadius: Theme.chatCardRadius
                                topRightRadius: Theme.chatCardRadius
                                bottomLeftRadius: Theme.chatCardRadius
                                bottomRightRadius: Theme.chatCardRadius
                                border.width: 1
                                border.color: messageRow.promptAnswered ? Theme.border
                                                                        : Theme.accent

                                ColumnLayout {
                                    id: promptColumn
                                    anchors.fill: parent
                                    anchors.margins: 10
                                    spacing: 8

                                    // Шапка: вопрос — это пауза хода, и пока
                                    // ответа нет, об этом стоит сказать прямо.
                                    Label {
                                        Layout.fillWidth: true
                                        text: messageRow.promptAnswered
                                              ? "вопрос агента"
                                              : "вопрос агента · ждёт ответа"
                                        color: messageRow.promptAnswered ? Theme.textTertiary
                                                                         : Theme.accent
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.chatMetaFontSize
                                    }

                                    Label {
                                        Layout.fillWidth: true
                                        text: messageRow.text
                                        textFormat: Text.PlainText
                                        wrapMode: Text.Wrap
                                        color: Theme.text
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.chatFontSize
                                        lineHeight: 1.35
                                    }

                                    // Варианты: клик отвечает и продолжает шаг.
                                    Flow {
                                        Layout.fillWidth: true
                                        spacing: 6
                                        visible: !messageRow.promptAnswered

                                        Repeater {
                                            model: messageRow.promptOptions
                                            delegate: AppButton {
                                                required property var modelData
                                                text: String(modelData)
                                                onClicked: ChatController.answerPrompt(
                                                               messageRow.index, String(modelData))
                                            }
                                        }
                                    }

                                    // Свой ответ: Enter отправляет, пустое
                                    // поле — «пропустить», как и кнопка рядом.
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 6
                                        visible: !messageRow.promptAnswered

                                        AppTextField {
                                            id: promptAnswerField
                                            Layout.fillWidth: true
                                            placeholderText: "свой ответ…"
                                            onAccepted: {
                                                ChatController.answerPrompt(messageRow.index, text);
                                                text = "";
                                            }
                                        }

                                        AppButton {
                                            text: "Ответить"
                                            primary: true
                                            enabled: promptAnswerField.text.trim().length > 0
                                            onClicked: {
                                                ChatController.answerPrompt(messageRow.index,
                                                                            promptAnswerField.text);
                                                promptAnswerField.text = "";
                                            }
                                        }

                                        AppButton {
                                            text: "Пропустить"
                                            onClicked: ChatController.answerPrompt(messageRow.index, "")
                                        }
                                    }

                                    Label {
                                        Layout.fillWidth: true
                                        visible: messageRow.promptAnswered
                                        text: "→ " + (messageRow.promptAnswer.length > 0
                                                      ? messageRow.promptAnswer : "без ответа")
                                        wrapMode: Text.Wrap
                                        color: Theme.textSecondary
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.chatSecondaryFontSize
                                    }
                                }
                            }

                            // Тело вывода инструмента: свёрнутое — прячем целиком
                            // (в списке файлов шапка и есть весь ответ), развёрнутое —
                            // показываем блоки как есть, без обрезки по строкам.
                            Column {
                                id: messageBody
                                // Анкоры, а не `parent.width`: у плоского полотна
                                // ширина колонки не задана, и messageBody
                                // схлопывался в нулевую ширину — текст ответа
                                // агента просто не рисовался.
                                anchors.left: parent.left
                                anchors.right: parent.right
                                // Карточка вопроса рисует текст сама: второй
                                // раз (блоками markdown) он не нужен.
                                visible: (!messageRow.isTool || messageRow.toolExpanded)
                                         && !messageRow.isPrompt
                                topPadding: messageRow.isTool ? 6 : 0
                                // Воздух между блоками зависит от пары соседей:
                                // перед заголовком — больше, вокруг кода — больше.
                                // Раньше spacing был плоский, поэтому заголовки
                                // прилипали к предыдущему абзацу. Теперь воздух
                                // добавляет сам делегат (см. topPad ниже).
                                spacing: 0

                                Repeater {
                                    // Свёрнутый вывод (карточка инструмента) не
                                    // должен держать делегаты блоков: их текст всё
                                    // равно невидим, а markdown в нём — самый
                                    // дорогой для вёрстки.
                                    model: messageBody.visible ? messageRow.blocks : []

                                    delegate: Item {
                                        id: blockRow
                                        required property var modelData
                                        required property int index

                                        readonly property string blockKind: modelData.kind || "text"
                                        readonly property string marker: modelData.marker || "•"
                                        readonly property string codeText: modelData.text || ""
                                        // Готовая подсветка от Markdown (StyledText).
                                        // Пустая — рисуем исходник как plain-текст.
                                        readonly property string codeHtml: modelData.html || ""
                                        readonly property bool done: modelData.done === true
                                        readonly property string codeLang: modelData.lang || ""
                                        readonly property int depth: modelData.depth || 0
                                        readonly property int level: modelData.level || 1
                                        // Заголовки расходятся по размеру: h1 > h2 > h3+,
                                        // но остаются крупнее основного текста 14 px.
                                        readonly property int fontSize: blockKind === "heading"
                                            ? ([18, 16, 14][Math.min(level, 3) - 1]) : Theme.chatFontSize
                                        readonly property color blockColor:
                                            blockKind === "quote" ? Theme.textSecondary
                                                                  : messageRow.isError ? Theme.textError
                                                                                       : messageRow.notice ? Theme.warning
                                                                                                           : Theme.text

                                        width: messageBody.width
                                        height: blockColumn.implicitHeight + topPad

                                        // Воздух перед блоком: заголовок отделяется
                                        // сильнее, код и цитата — заметно, текст — слабо.
                                        readonly property int topPad:
                                            index === 0 ? 0
                                                        : blockKind === "heading" ? (level <= 2 ? 14 : 10)
                                                                                   : (blockKind === "code" || blockKind === "quote") ? 10
                                                                                                                                        : blockKind.indexOf("list") === 0 ? 3 : 8

                                        // Акцентная черта цитаты — фоном, не элементом:
                                        // Column не должна считать её отдельным блоком.
                                        Rectangle {
                                            visible: blockRow.blockKind === "quote"
                                            x: -8
                                            y: 1
                                            width: 2
                                            height: Math.max(0, blockColumn.implicitHeight - 2)
                                            radius: 1
                                            color: Theme.accent
                                            opacity: 0.55
                                        }

                                        Column {
                                            id: blockColumn
                                            width: parent.width
                                            y: blockRow.topPad
                                            spacing: 4

                                            // Абзац, заголовок и цитата — один Label:
                                            // разница только в начертании.
                                            Label {
                                                width: parent.width
                                                visible: blockRow.blockKind === "text"
                                                         || blockRow.blockKind === "heading"
                                                         || blockRow.blockKind === "quote"
                                                text: modelData.html || ""
                                                textFormat: Text.RichText
                                                wrapMode: Text.Wrap
                                                color: blockRow.blockKind === "quote" ? Theme.textSecondary : blockRow.blockColor
                                                font.family: Theme.uiFont
                                                font.pixelSize: blockRow.fontSize
                                                font.bold: blockRow.blockKind === "heading"
                                                font.italic: blockRow.blockKind === "quote"
                                                lineHeight: Theme.chatLineHeight
                                                // Заголовок отрывается от предыдущего блока,
                                                // цитата — дышит по вертикали.
                                                topPadding: blockRow.blockKind === "heading" ? 4 : 0
                                                bottomPadding: blockRow.blockKind === "quote" ? 2 : 0
                                            }

                                            // Пункт списка: маркер и текст в строку.
                                            Row {
                                                x: blockRow.depth * 12
                                                width: parent.width - x
                                                visible: blockRow.blockKind === "item"
                                                spacing: 6

                                                Label {
                                                    id: markerLabel
                                                    text: blockRow.marker
                                                    color: blockRow.done ? Theme.accent : Theme.textTertiary
                                                    font.family: Theme.uiFont
                                                    font.pixelSize: Theme.chatFontSize
                                                    font.bold: blockRow.marker !== "•"
                                                }

                                                Label {
                                                    width: parent.width - markerLabel.width - 6
                                                    text: modelData.html || ""
                                                    textFormat: Text.RichText
                                                    wrapMode: Text.Wrap
                                                    color: blockRow.done ? Theme.textTertiary : blockRow.blockColor
                                                    font.strikeout: blockRow.done
                                                    font.family: Theme.uiFont
                                                    font.pixelSize: Theme.chatFontSize
                                                    lineHeight: Theme.chatLineHeight
                                                }
                                            }

                                            // Настоящий Rectangle, а не Label, поэтому
                                            // высота 1 не сворачивается — для не-rule
                                            // блоков прячем его упаковкой, а не visible.
                                            Item {
                                                width: parent.width
                                                height: blockRow.blockKind === "rule" ? 1 : 0

                                                Rectangle {
                                                    width: parent.width
                                                    height: 1
                                                    color: Theme.border
                                                }
                                            }

                                            // Код: своя карточка, горизонтальный скролл
                                            // (переносить код нельзя — теряются отступы)
                                            // и кнопка копирования.
                                            Rectangle {
                                                width: parent.width
                                                visible: blockRow.blockKind === "code"
                                                // В свёрнутом выводе инструмента показываем
                                                // только первые 12 строк: остальное — за
                                                // разворотом. Обрезка по высоте Flickable,
                                                // не по Label, иначе текст продолжает
                                                // рисоваться за карточкой.
                                                readonly property bool clipped:
                                                    messageRow.isTool && !messageRow.toolExpanded
                                                    && codeLabel.implicitHeight > 12 * codeLineStep
                                                readonly property int codeLineStep:
                                                    Math.round(codeLabel.font.pixelSize * Theme.lineHeight)
                                                height: visible ? Math.min(codeInner.implicitHeight,
                                                                           clipped ? 12 * codeLineStep + 26
                                                                                   : codeInner.implicitHeight) + 12 : 0
                                                radius: 4
                                                color: Theme.codeBlockBackground
                                                border.width: 1
                                                border.color: Theme.border
                                                clip: true

                                                Column {
                                                    id: codeInner
                                                    x: 6
                                                    y: 6
                                                    width: parent.width - 12
                                                    spacing: 4

                                                    RowLayout {
                                                        width: parent.width
                                                        spacing: 6

                                                        Label {
                                                            text: blockRow.codeLang.length > 0
                                                                  ? blockRow.codeLang : "код"
                                                            color: Theme.textTertiary
                                                            font.family: Theme.uiFont
                                                            font.pixelSize: 10
                                                        }

                                                        Item { Layout.fillWidth: true }

                                                        Label {
                                                            text: "копировать"
                                                            color: copyMouse.containsMouse
                                                                   ? Theme.text : Theme.textTertiary
                                                            font.family: Theme.uiFont
                                                            font.pixelSize: 10

                                                            MouseArea {
                                                                id: copyMouse
                                                                anchors.fill: parent
                                                                anchors.margins: -4
                                                                hoverEnabled: true
                                                                cursorShape: Qt.PointingHandCursor
                                                                onClicked: {
                                                                    panel.copyToClipboard(blockRow.codeText);
                                                                    copiedTimer.restart();
                                                                }
                                                            }

                                                            // Подтверждение в ту же строку — без тоста.
                                                            Timer {
                                                                id: copiedTimer
                                                                interval: 1200
                                                            }

                                                            // Без Item-обёртки: top/bottom/verticalCenter
                                                            // внутри Column запрещены, а RowLayout эту
                                                            // подпись не растягивает — 0 по ширине безопасно.
                                                            Item {
                                                                width: 0
                                                                height: copyHint.implicitHeight

                                                                Label {
                                                                    id: copyHint
                                                                    anchors.left: parent.right
                                                                    anchors.leftMargin: 6
                                                                    anchors.verticalCenter: parent.verticalCenter
                                                                    visible: copiedTimer.running
                                                                    text: "скопировано"
                                                                    color: Theme.accent
                                                                    font.family: Theme.uiFont
                                                                    font.pixelSize: 10
                                                                }
                                                            }
                                                        }
                                                    }

                                                    Flickable {
                                                        width: parent.width
                                                        height: codeLabel.implicitHeight
                                                        contentWidth: codeLabel.implicitWidth
                                                        contentHeight: codeLabel.implicitHeight
                                                        clip: true
                                                        boundsBehavior: Flickable.StopAtBounds

                                                        ScrollBar.horizontal: ScrollBar {
                                                            policy: codeLabel.implicitWidth > parent.width
                                                                    ? ScrollBar.AlwaysOn
                                                                    : ScrollBar.AlwaysOff
                                                        }

                                                        Label {
                                                            id: codeLabel
                                                            // Подсветку собирает Markdown, а исходник
                                                            // для «копировать» остаётся в codeText:
                                                            // разметка и буфер обмена не связаны.
                                                            text: blockRow.codeHtml.length > 0
                                                                  ? blockRow.codeHtml : blockRow.codeText
                                                            textFormat: blockRow.codeHtml.length > 0
                                                                        ? Text.RichText
                                                                        : Text.PlainText
                                                            wrapMode: Text.NoWrap
                                                            color: Theme.text
                                                            font.family: Theme.monoFont
                                                            font.pixelSize: 12
                                                            lineHeight: Theme.lineHeight
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }

                                // Ответ ещё не пришёл (или разбирать нечего): единственное
                                // что есть — сырой текст. Пока парсер не выдал ни одного
                                // видимого блока (например, открытый ``` без содержимого),
                                // он тоже остаётся единственным.
                                Label {
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    visible: messageRow.pending
                                             ? messageRow.blocks.length === 0
                                             : messageRow.blocks.length === 0 && messageRow.text.length > 0
                                    text: messageRow.pending ? "…" : messageRow.text
                                    textFormat: Text.PlainText
                                    wrapMode: Text.Wrap
                                    color: messageRow.isError ? Theme.textError
                                                              : messageRow.notice ? Theme.warning : Theme.text
                                    font.family: Theme.uiFont
                                    font.pixelSize: Theme.chatFontSize
                                    lineHeight: Theme.chatLineHeight
                                }
                            }
                        }
                    }
                }
            }

            // «К новым»: плавает над лентой, пока она отлипла от низа.
            Rectangle {
                id: jumpChip
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 6
                width: jumpRow.implicitWidth + 20
                height: 28
                radius: 14
                visible: !log.autoScroll && log.count > 0
                color: jumpMouse.containsMouse ? Theme.accentFill : Theme.surfacePopup
                border.width: 1
                border.color: jumpMouse.containsMouse ? Theme.accent : Theme.border

                Label {
                    id: jumpRow
                    anchors.centerIn: parent
                    text: "↓ к новым сообщениям"
                    color: jumpMouse.containsMouse ? Theme.accent : Theme.textDim
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.chatMetaFontSize
                }

                MouseArea {
                    id: jumpMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        log.autoScroll = true
                        log.positionViewAtEnd()
                        Qt.callLater(function() { log.positionViewAtEnd() })
                    }
                }
            }

            // Пустая переписка: чем полезна панель и чем она подключена.
            Column {
                anchors.centerIn: parent
                width: parent.width - 32
                spacing: 8
                visible: log.count === 0

                Label {
                    width: parent.width
                    text: "Спросите про код: объяснить, найти ошибку, переписать участок."
                    color: Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                }

                Label {
                     width: parent.width
                     text: ChatController.configured
                           ? "Модель: " + ChatController.modelName
                           : "Ключ не задан — откройте ⚙ в шапке чата"
                    color: ChatController.configured ? Theme.textDim : Theme.warning
                    font.pixelSize: 11
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                }
            }
        }

        // ── Композер ──────────────────────────────────────────────────
        // Плавающая карточка: строка состояния, вложения, поле, пилюли и
        // отправка. Глубину даёт мягкая тень, рамка появляется только по
        // фокусу — карточка не должна читаться как ещё одно поле формы.
        Rectangle {
            id: composerCard
            Layout.fillWidth: true
            Layout.preferredHeight: composerColumn.implicitHeight + 22
            radius: 14
            color: Theme.surfacePopup
            border.width: 1
            border.color: input.activeFocus ? Theme.focusRing : "transparent"

            // Тень: тёмный ореол на 2 px шире карточки. Отдельный слой, а не
            // MultiEffect: тот держит сцену в FBO на каждый кадр.
            Rectangle {
                z: -1
                anchors.fill: parent
                anchors.margins: -2
                anchors.topMargin: 0
                radius: composerCard.radius + 2
                color: "#33000000"
            }

            ColumnLayout {
                id: composerColumn
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 14
                anchors.topMargin: 10
                anchors.bottomMargin: 12
                spacing: 8

                // Строка состояния: что делает агент и сколько это длится.
                // В покое её нет — место не занято.
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    visible: ChatController.busy

                    Item {
                        Layout.alignment: Qt.AlignVCenter
                        implicitWidth: 12
                        implicitHeight: 12

                        Canvas {
                            anchors.fill: parent
                            onPaint: {
                                const ctx = getContext("2d");
                                ctx.reset();
                                ctx.strokeStyle = Theme.accent;
                                ctx.lineWidth = 1.6;
                                ctx.lineCap = "round";
                                ctx.beginPath();
                                ctx.arc(width / 2, height / 2, width / 2 - 1.4,
                                        0, Math.PI * 1.4);
                                ctx.stroke();
                            }
                        }

                        RotationAnimator on rotation {
                            from: 0
                            to: 360
                            duration: 900
                            loops: Animation.Infinite
                            running: ChatController.busy
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        text: ChatController.statusText
                              + (panel.busySeconds > 0 ? " · " + panel.busySeconds + " с" : "")
                        elide: Text.ElideRight
                        color: Theme.textTertiary
                        font.family: Theme.uiFont
                        font.pixelSize: 11
                    }
                }

                // Агент ждёт ответа на ask_user: вопрос живёт в ленте, а не
                // в композере, поэтому подсказываем, где именно ответить.
                Label {
                    Layout.fillWidth: true
                    visible: ChatController.promptPending
                    text: "агент ждёт ответа — ответьте в карточке вопроса в ленте"
                    color: Theme.warning
                    font.family: Theme.uiFont
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }

                // Вложения и упоминания — чипами над полем: видно, что уйдёт
                // вместе с вопросом, и можно убрать до отправки.
                Flow {
                    Layout.fillWidth: true
                    spacing: 5
                    visible: panel.attachments.length > 0 || panel.mentions.length > 0

                    Repeater {
                        model: panel.attachments
                        delegate: ComposerChip {
                            label: modelData.name
                            onRemoved: panel.removeAttachment(index)
                        }
                    }

                    Repeater {
                        model: panel.mentions
                        delegate: ComposerChip {
                            label: "@" + modelData.relPath
                            onRemoved: panel.removeMention(index)
                        }
                    }
                }

                // Поле растёт от двух строк до десяти, дальше — вертикальный
                // скролл: композер не должен съедать ленту.
                ScrollView {
                    id: inputScroll
                    Layout.fillWidth: true
                    readonly property int lineHeight: Math.ceil(input.font.pixelSize * 1.45)
                    Layout.preferredHeight: Math.min(Math.max(input.contentHeight,
                                                             lineHeight * 2),
                                                     lineHeight * 10)
                    clip: true
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    ScrollBar.vertical.policy: ScrollBar.AsNeeded

                    TextArea {
                        id: input
                        objectName: "chatInput"
                        // Tab из редактора не должен уводить клавиатуру в чат:
                        // в композер попадают только кликом.
                        activeFocusOnTab: false
                        width: parent.width
                        placeholderText: "Спросите про код…  Enter — отправить, "
                                         + "Shift+Enter — новая строка"
                        placeholderTextColor: Theme.placeholderText
                        color: Theme.text
                        font.family: Theme.uiFont
                        font.pixelSize: 13
                        wrapMode: TextEdit.Wrap
                        padding: 0
                        background: null
                        selectByMouse: true

                        Keys.onPressed: function (event) {
                            // Открытые подсказки забирают стрелки, Enter и Esc.
                            if (panel.suggestOpen) {
                                if (event.key === Qt.Key_Down) {
                                    panel.suggestIndex = Math.min(panel.suggestIndex + 1,
                                                                  panel.suggestItems.length - 1);
                                    event.accepted = true;
                                    return;
                                }
                                if (event.key === Qt.Key_Up) {
                                    panel.suggestIndex = Math.max(panel.suggestIndex - 1, 0);
                                    event.accepted = true;
                                    return;
                                }
                                if (event.key === Qt.Key_Escape) {
                                    panel.suggestOpen = false;
                                    event.accepted = true;
                                    return;
                                }
                                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                                        || event.key === Qt.Key_Tab) {
                                    if (!(event.modifiers & Qt.ShiftModifier)) {
                                        panel.applySuggestion(panel.suggestIndex);
                                        event.accepted = true;
                                        return;
                                    }
                                }
                            }

                            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                // Enter — отправить, Shift+Enter — новая строка.
                                if (event.modifiers & Qt.ShiftModifier)
                                    return;
                                panel.submit();
                                event.accepted = true;
                            }
                        }

                        onTextChanged: if (activeFocus) panel.refreshSuggestions()
                        onCursorPositionChanged: if (activeFocus) panel.refreshSuggestions()
                    }
                }

                // Разовая подсказка композера и предупреждение о настройках.
                // Отдельной строкой: полосу с пилюлями и отправкой не сдвигает.
                Label {
                    Layout.fillWidth: true
                    visible: text.length > 0
                    text: panel.composerNotice.length > 0
                          ? panel.composerNotice
                          : (ChatController.configured ? "" : "ключ не задан")
                    elide: Text.ElideRight
                    color: panel.composerNotice.length > 0 ? Theme.textTertiary
                                                           : Theme.warning
                    font.family: Theme.uiFont
                    font.pixelSize: 11
                }

                // Нижняя полоса: пилюли режима, доступа, модели и размышлений
                // слева, «+» и отправка справа — всё на одной линии.
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 5

                    Flow {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        spacing: 5

                        Pill {
                            objectName: "pillMode"
                            options: panel.modeOptions
                            currentKey: ChatController.mode
                            onPicked: function (key) { ChatController.mode = key; }
                        }
                        Pill {
                            objectName: "pillAccess"
                            options: panel.accessOptions
                            currentKey: ChatController.access
                            onPicked: function (key) { ChatController.access = key; }
                        }
                        Pill {
                            objectName: "pillModel"
                            options: panel.modelOptions
                            currentKey: ChatController.modelName
                            onPicked: function (key) { ChatController.modelName = key; }
                        }
                        Pill {
                            objectName: "pillEffort"
                            caption: "Размышления"
                            options: panel.effortOptions
                            currentKey: ChatController.effort
                            onPicked: function (key) { ChatController.effort = key; }
                        }
                    }

                    // «+» — прикрепить файл. Перетаскивание работает на всю панель.
                    Rectangle {
                        id: attachButton
                        Layout.alignment: Qt.AlignVCenter
                        implicitWidth: 22
                        implicitHeight: 22
                        radius: 6
                        color: attachHover.hovered ? Theme.controlHover : "transparent"
                        border.width: 1
                        border.color: Theme.border

                        Label {
                            anchors.centerIn: parent
                            text: "+"
                            color: Theme.textSecondary
                            font.pixelSize: 15
                        }

                        HoverHandler {
                            id: attachHover
                            cursorShape: Qt.PointingHandCursor
                        }

                        TapHandler {
                            onTapped: {
                                panel.refreshClipboardFiles();
                                attachMenu.visible ? attachMenu.close() : attachMenu.open();
                            }
                        }
                    }

                    // Акцентная отправка: стрелка вверх / стоп.
                    Rectangle {
                        id: sendButton
                        Layout.alignment: Qt.AlignVCenter
                        implicitWidth: 26
                        implicitHeight: 26
                        radius: 7
                        color: !ChatController.busy
                               ? (sendMouse.containsMouse ? Qt.lighter(Theme.accent, 1.15)
                                                          : Theme.accent)
                               : (sendMouse.containsMouse ? Qt.lighter(Theme.dangerFill, 1.1)
                                                          : Theme.dangerFill)
                        opacity: ChatController.busy || input.text.trim().length > 0 ? 1 : 0.55

                        Label {
                            anchors.centerIn: parent
                            text: ChatController.busy ? "■" : "↑"
                            color: Theme.textHover
                            font.pixelSize: ChatController.busy ? 9 : 14
                            font.bold: true
                        }

                        MouseArea {
                            id: sendMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: ChatController.busy ? ChatController.cancel() : panel.submit()
                        }
                    }
                }
            }

            // Меню «+»: у вложения два источника — диск и буфер обмена.
            // Пункт про буфер гаснет, если файлов там нет: молчащий клик хуже.
            Popup {
                id: attachMenu
                parent: composerCard
                x: composerCard.width - width - 14
                y: -height - 6
                width: 216
                padding: 4
                z: 11

                background: Rectangle {
                    color: Theme.popup
                    radius: Theme.radius
                    border.width: 1
                    border.color: Theme.border
                }

                contentItem: Column {
                    spacing: 1

                    ComposerMenuItem {
                        width: attachMenu.width - 8
                        label: "Файлы на диске…"
                        onTapped: {
                            attachMenu.close();
                            attachDialog.open();
                        }
                    }

                    ComposerMenuItem {
                        width: attachMenu.width - 8
                        label: "Из буфера обмена"
                        hint: panel.filesCountText(panel.clipboardFiles.length)
                        available: panel.clipboardFiles.length > 0
                        onTapped: {
                            attachMenu.close();
                            panel.attachFromClipboard();
                        }
                    }
                }
            }

            // Подсказки «/» и «@»: всплывают над карточкой, не отнимая места
            // у поля. Enter/Tab или клик — выбрать, Esc — закрыть.
            Rectangle {
                id: suggestPopup
                visible: panel.suggestOpen && panel.suggestItems.length > 0
                x: 12
                y: -height - 6
                width: composerCard.width - 24
                height: Math.min(panel.suggestItems.length, 6) * 26 + 8
                radius: 8
                color: Theme.surfacePopup
                border.width: 1
                border.color: Theme.border
                z: 10

                ListView {
                    id: suggestList
                    anchors.fill: parent
                    anchors.margins: 4
                    clip: true
                    model: panel.suggestItems
                    currentIndex: panel.suggestIndex
                    boundsBehavior: Flickable.StopAtBounds
                    onCurrentIndexChanged: positionViewAtIndex(currentIndex, ListView.Contain)

                    delegate: Rectangle {
                        required property var modelData
                        required property int index

                        width: suggestList.width
                        height: 26
                        radius: 4
                        color: index === panel.suggestIndex ? Theme.control
                               : (rowHover.hovered ? Theme.hover : "transparent")

                        HoverHandler { id: rowHover }

                        TapHandler {
                            onTapped: panel.applySuggestion(index)
                        }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            spacing: 8

                            Label {
                                text: modelData.title
                                elide: Text.ElideRight
                                color: Theme.text
                                font.family: Theme.uiFont
                                font.pixelSize: 12
                            }

                            Label {
                                Layout.fillWidth: true
                                text: modelData.hint
                                elide: Text.ElideMiddle
                                horizontalAlignment: Text.AlignRight
                                color: Theme.textTertiary
                                font.family: Theme.uiFont
                                font.pixelSize: 10
                            }
                        }
                    }
                }
            }
        }
    }

    // Файлы можно перетащить в панель — они станут вложениями вопроса.
    // DropArea прозрачен для кликов: мышь и клавиатура работают как раньше.
    DropArea {
        id: dropZone
        anchors.fill: parent
        onEntered: (drag) => drag.accept(Qt.CopyAction)
        onDropped: (drop) => {
            drop.accept(Qt.CopyAction);
            for (let i = 0; i < drop.urls.length; ++i)
                panel.addAttachment(drop.urls[i]);
        }
    }

    Rectangle {
        anchors.fill: parent
        visible: dropZone.containsDrag
        enabled: false
        color: Theme.accent
        opacity: 0.10
        radius: Theme.islandRadius
    }

    FileDialog {
        id: attachDialog
        title: "Прикрепить файлы"
        fileMode: FileDialog.OpenFiles
        onAccepted: {
            for (let i = 0; i < selectedFiles.length; ++i)
                panel.addAttachment(selectedFiles[i]);
        }
    }

    // Настройки живут в отдельной шторке: ключ, база, модель, размышления,
    // пределы. Здесь только экземпляр — открывается из шапки (шестерёнка) или
    // кликом по статусу.
    AiSettingsSheet {
        id: aiSettings
        objectName: "aiSettingsSheet"
    }
}
