import QtQuick
import QtQuick.Controls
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

    function submit() {
        const text = input.text.trim();
        if (text.length === 0)
            return;

        if (panel.useContext && panel.contextFile.length > 0 && panel.activeDocument)
            ChatController.send(text, panel.contextFile, panel.activeDocument.text);
        else
            ChatController.send(text);

        input.text = "";
        input.forceActiveFocus();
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
    // Плотность ленты. Выбор живёт в ChatController (переживает перезапуск),
    // здесь — только правила показа: что свёрнуто, а что раскрыто.
    readonly property var densityOptions: [
        { key: "compact", title: "Плотная" },
        { key: "balanced", title: "Обычная" },
        { key: "detailed", title: "Подробная" }
    ]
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
                    required property int index

                    readonly property bool mine: kind === "user"
                    readonly property bool notice: kind === "notice"
                    // Ошибка сети/API — отдельная карточка с красной рамкой:
                    // иначе она неотличима от обычного текста ответа.
                    readonly property bool isError: kind === "error"
                    // Вывод инструмента — служебная запись: свёрнута по умолчанию,
                    // разворачивается кликом по шапке.
                    readonly property bool isTool: kind === "tool"
                    // «Плотная» прячет удачные вызовы инструментов: остаются
                    // ошибки и сам ответ. Ошибки не прячем никогда.
                    readonly property bool folded: isTool && panel.density === "compact" && toolOk
                    // Гибридная вёрстка: пузырь — только у реплики пользователя,
                    // ответ агента — плоское полотно во всю ширину ленты.
                    readonly property bool plain: !mine && !notice && !isError
                    readonly property bool showThinking: thinking.length > 0
                                                         && panel.density !== "compact"

                    width: log.width
                    // Ритм ленты: 12 px даёт spacing самого ListView, ещё 4
                    // добавляем в начале новой «смысловой» реплики — итого 16
                    // между вопросом и ответом, но 12 внутри одной реплики.
                    readonly property int topGap: index === 0 ? 0
                                                 : (mine || notice || isError) ? 4 : 0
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
                        readonly property int padH: messageRow.plain ? 0 : 14
                        readonly property int padV: messageRow.plain ? 0 : 12

                        // Плоское полотно и карточка ошибки — во всю ленту,
                        // «обнимающие» — по измеренному тексту, но не шире
                        // 82% (иначе пузырь съедает воздух и лента читается
                        // как простыня).
                        width: messageRow.plain || messageRow.isError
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
                                visible: !messageRow.isTool || messageRow.toolExpanded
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

        // Композер одной карточкой: поле, снизу чипы и акцентная отправка —
        // в том же стиле, что панель настроек, без лишних рамок.
        Rectangle {
            id: composerCard
            Layout.fillWidth: true
            Layout.preferredHeight: composerColumn.implicitHeight + 24
            radius: 12
            color: Theme.surfacePopup
            border.width: 1
            border.color: input.activeFocus ? Theme.focusRing : Theme.border

            // Внутренние поля карточки — 14 по горизонтали, 12 по вертикали:
            // поле ввода не должно липнуть к рамке.
            ColumnLayout {
                id: composerColumn
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 14
                anchors.topMargin: 12
                anchors.bottomMargin: 12
                spacing: 8

                // Поле растёт до четырёх строк, дальше — вертикальный скролл.
                ScrollView {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(Math.max(input.contentHeight, 17), 72)
                    clip: true
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    ScrollBar.vertical.policy: ScrollBar.AsNeeded

                    TextArea {
                        id: input
                        objectName: "chatInput"
                        width: parent.width
                        placeholderText: "Спросите про код…  Ctrl+Enter — отправить"
                        placeholderTextColor: Theme.placeholderText
                        color: Theme.text
                        font.family: Theme.uiFont
                        font.pixelSize: 13
                        wrapMode: TextEdit.Wrap
                        padding: 0
                        background: null
                        selectByMouse: true

                        Keys.onPressed: function (event) {
                            if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                                    && (event.modifiers & Qt.ControlModifier)) {
                                panel.submit();
                                event.accepted = true;
                            }
                        }
                    }
                }

                // Пилюли: режим, доступ, модель, степень размышлений.
                Flow {
                    Layout.fillWidth: true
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
                    Pill {
                        objectName: "pillDensity"
                        caption: "Плотность"
                        options: panel.densityOptions
                        currentKey: ChatController.density
                        onPicked: function (key) { ChatController.density = key; }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 5

                    // Чип контекста: активный файл уходит вместе с вопросом.
                    Rectangle {
                        implicitWidth: contextLabel.implicitWidth + 16
                        implicitHeight: 22
                        radius: 6
                        color: panel.useContext && panel.contextFile.length > 0
                               ? Theme.control : "transparent"
                        border.width: 1
                        border.color: panel.useContext && panel.contextFile.length > 0
                                      ? Theme.accent : Theme.border
                        opacity: panel.contextFile.length > 0 ? 1 : 0.45

                        Label {
                            id: contextLabel
                            anchors.centerIn: parent
                            text: panel.contextFile.length > 0
                                  ? "файл: " + panel.contextFile : "без контекста"
                            color: panel.useContext ? Theme.text : Theme.textTertiary
                            font.family: Theme.uiFont
                            font.pixelSize: 11
                        }

                        TapHandler {
                            onTapped: panel.useContext = !panel.useContext
                        }
                    }

                    // Состояние вместо чипа модели: модель выбирается пилюлей выше.
                    Row {
                        id: stateRow
                        spacing: 5
                        Rectangle {
                            width: 5
                            height: 5
                            radius: 2.5
                            anchors.verticalCenter: parent.verticalCenter
                            color: ChatController.busy ? Theme.accent : Theme.green
                        }

                        Label {
                            anchors.verticalCenter: parent.verticalCenter
                            width: Math.min(implicitWidth, 220)
                            height: implicitHeight
                            text: ChatController.statusText
                            elide: Text.ElideRight
                            color: ChatController.configured ? Theme.textSecondary : Theme.warning
                            font.family: Theme.uiFont
                            font.pixelSize: 11
                        }
                    }

                    Item { Layout.fillWidth: true }

                    // Акцентная отправка: стрелка вверх / стоп.
                    Rectangle {
                        id: sendButton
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
