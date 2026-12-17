pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Тело ответа блоками markdown: абзац, заголовок, цитата, пункт списка,
// разделитель, таблица и код с горизонтальным скроллом и «копировать».
//
// Вёрстка ничего не знает ни о строке ленты (reuseItems, index), ни о
// ChatController: блоки приходят свойством, копирование уходит сигналом,
// поэтому тело поднимает тест без модели и без сети (TestMessageBody
// в tests/ChatUiTests.cpp).
Column {
    id: body

    // Имя сохранено прежним: его ищет смоук (CHUI_DEBUG_UI) по всему дереву
    // окна, и высота этого элемента — его же вердикт по телу ответа.
    objectName: "toolCardBody"

    // Блоки от Markdown::blocks: [{ kind, html, text, lang, ... }]. Пусто —
    // значит, парсер ещё не выдал ни одного видимого блока.
    property var blocks: []
    // Сырой текст ответа: единственное, что видно, пока блоков нет.
    property string text: ""
    property bool pending: false
    property bool isError: false
    property bool notice: false
    // Вывод инструмента: свёрнутый прячет блоки целиком (в списке файлов
    // шапка и есть весь ответ), развёрнутый показывает как есть — но код в нём
    // обрезается первыми 12 строками.
    property bool isTool: false
    property bool toolExpanded: false

    // Копирование делает панель: у неё буфер обмена и подпись «скопировано».
    signal copyRequested(string text)

    topPadding: isTool ? Theme.chatCardPadding : 0
    // Воздух между блоками зависит от пары соседей: перед заголовком —
    // больше, вокруг кода — больше. Раньше spacing был плоский, поэтому
    // заголовки прилипали к предыдущему абзацу. Теперь воздух добавляет сам
    // делегат блока (см. topPad ниже).
    spacing: 0

    Repeater {
        // Свёрнутый вывод (карточка инструмента) не должен держать делегаты
        // блоков: их текст всё равно невидим, а markdown в нём — самый
        // дорогой для вёрстки.
        model: body.visible ? body.blocks : []

        delegate: Item {
            id: blockRow
            required property var modelData
            required property int index

            readonly property string blockKind: modelData.kind || "text"
            readonly property string marker: modelData.marker || "•"
            readonly property string codeText: modelData.text || ""
            // Готовая подсветка от Markdown (StyledText). Пустая — рисуем
            // исходник как plain-текст.
            readonly property string codeHtml: modelData.html || ""
            readonly property bool done: modelData.done === true
            readonly property string codeLang: modelData.lang || ""
            readonly property int depth: modelData.depth || 0
            readonly property int level: modelData.level || 1
            // Таблица: ячейки приходят готовым html, ширины —
            // относительными весами (см. Markdown::blocks).
            readonly property var tableHeader: modelData.header || []
            readonly property var tableRows: modelData.rows || []
            readonly property var tableAligns: modelData.aligns || []
            readonly property var colWeights: modelData.widths || []
            // Заголовки расходятся по размеру: h1 > h2 > h3+, но остаются
            // не мельче основного текста чата.
            readonly property int fontSize: blockKind === "heading"
                                            ? ([Theme.chatFontSize + 4, Theme.chatFontSize + 2,
                                                Theme.chatFontSize][Math.min(level, 3) - 1])
                                            : Theme.chatFontSize
            readonly property color blockColor:
                blockKind === "quote" ? Theme.textSecondary
                                      : body.isError ? Theme.textError
                                                     : body.notice ? Theme.warning
                                                                   : Theme.text

            width: body.width
            height: blockColumn.implicitHeight + topPad

            // Воздух перед блоком: заголовок отделяется сильнее, код, цитата
            // и таблица — заметно, текст — слабо, пункты списка — почти слитно
            // (своего воздуха у них нет: строки идут одна за другой).
            readonly property int topPad:
                index === 0 ? 0
                            : blockKind === "heading" ? (level <= 2 ? 14 : 10)
                                                      : (blockKind === "code" || blockKind === "quote"
                                                         || blockKind === "table") ? 10
                                                                                   : blockKind === "item" ? 3 : 8

            // Акцентная черта цитаты — фоном, не элементом: Column не должна
            // считать её отдельным блоком.
            Rectangle {
                visible: blockRow.blockKind === "quote"
                x: -8
                y: 1
                width: 2
                height: Math.max(0, blockColumn.implicitHeight - 2)
                radius: width / 2
                color: Theme.accent
                opacity: 0.55
            }

            Column {
                id: blockColumn
                width: parent.width
                y: blockRow.topPad
                spacing: 4

                // Абзац, заголовок и цитата — один Label: разница только
                // в начертании.
                Label {
                    objectName: "mdText"
                    width: parent.width
                    visible: blockRow.blockKind === "text"
                             || blockRow.blockKind === "heading"
                             || blockRow.blockKind === "quote"
                    text: blockRow.modelData.html || ""
                    textFormat: Text.RichText
                    wrapMode: Text.Wrap
                    color: blockRow.blockKind === "quote" ? Theme.textSecondary : blockRow.blockColor
                    font.family: Theme.uiFont
                    font.pixelSize: blockRow.fontSize
                    font.variableAxes: blockRow.blockKind === "heading" ? Theme.boldAxes : Theme.textAxes
                    font.italic: blockRow.blockKind === "quote"
                    lineHeight: Theme.chatLineHeight
                    // Заголовок отрывается от предыдущего блока, цитата —
                    // дышит по вертикали.
                    topPadding: blockRow.blockKind === "heading" ? 4 : 0
                    bottomPadding: blockRow.blockKind === "quote" ? 2 : 0
                }

                // Пункт списка: маркер и текст в строку.
                Row {
                    objectName: "mdItem"
                    x: blockRow.depth * 12
                    width: parent.width - x
                    visible: blockRow.blockKind === "item"
                    spacing: 6

                    Label {
                        id: markerLabel
                        objectName: "mdMarker"
                        text: blockRow.marker
                        color: blockRow.done ? Theme.accent : Theme.textTertiary
                        font.family: Theme.uiFont
                        font.pixelSize: Theme.chatFontSize
                        font.variableAxes: blockRow.marker !== "•" ? Theme.boldAxes : Theme.textAxes
                    }

                    Label {
                        width: parent.width - markerLabel.width - 6
                        text: blockRow.modelData.html || ""
                        textFormat: Text.RichText
                        wrapMode: Text.Wrap
                        color: blockRow.done ? Theme.textTertiary : blockRow.blockColor
                        font.strikeout: blockRow.done
                        font.family: Theme.uiFont
                        font.pixelSize: Theme.chatFontSize
                        lineHeight: Theme.chatLineHeight
                    }
                }

                // Настоящий Rectangle, а не Label, поэтому высота 1
                // не сворачивается — для не-rule блоков прячем его упаковкой,
                // а не visible.
                Item {
                    width: parent.width
                    height: blockRow.blockKind === "rule" ? 1 : 0

                    Rectangle {
                        width: parent.width
                        height: 1
                        color: Theme.border
                    }
                }

                // Таблица: ячейки и ширины колонок собирает ChatTable —
                // компонент общий с тестами, поэтому вёрстка таблицы
                // проверяется без скриншота.
                ChatTable {
                    width: parent.width
                    visible: blockRow.blockKind === "table"
                    header: blockRow.tableHeader
                    rows: blockRow.tableRows
                    aligns: blockRow.tableAligns
                    weights: blockRow.colWeights
                    textColor: blockRow.blockColor
                }

                // Код: своя карточка, горизонтальный скролл (переносить код
                // нельзя — теряются отступы) и кнопка копирования.
                Rectangle {
                    objectName: "mdCode"
                    width: parent.width
                    visible: blockRow.blockKind === "code"
                    // В свёрнутом выводе инструмента показываем только первые
                    // 12 строк: остальное — за разворотом. Обрезка по высоте
                    // Flickable, не по Label, иначе текст продолжает рисоваться
                    // за карточкой.
                    readonly property bool clipped:
                        body.isTool && !body.toolExpanded
                        && codeLabel.implicitHeight > 12 * codeLineStep
                    readonly property int codeLineStep:
                        Math.round(codeLabel.font.pixelSize * Theme.lineHeight)
                    // Свёрнутый вывод: шапка + зазор + 12 строк. Считаем
                    // от вёрстки, а не магическим «26»: иначе высота обрезки
                    // разъезжается с полями карточки при смене шрифта.
                    readonly property real clippedHeight:
                        codeHeaderRow.implicitHeight + codeInner.spacing
                        + 12 * codeLineStep
                    height: visible ? Math.min(codeInner.implicitHeight,
                                               clipped ? clippedHeight
                                                       : codeInner.implicitHeight)
                                      + 2 * Theme.chatCardPadding : 0
                    radius: Theme.radius
                    color: Theme.codeBlockBackground
                    border.width: 1
                    border.color: Theme.border
                    clip: true

                    Column {
                        id: codeInner
                        x: Theme.chatCardPadding
                        y: Theme.chatCardPadding
                        width: parent.width - 2 * Theme.chatCardPadding
                        spacing: 4

                        // Шапка блока: язык и «копировать». Её высота нужна
                        // и обрезке свёрнутого вывода (см. clippedHeight выше).
                        RowLayout {
                            id: codeHeaderRow
                            width: parent.width
                            spacing: 6

                            Label {
                                objectName: "mdCodeLang"
                                text: blockRow.codeLang.length > 0
                                      ? blockRow.codeLang : "код"
                                color: Theme.textTertiary
                                font.family: Theme.uiFont
                                font.pixelSize: 10
                            }

                            Item { Layout.fillWidth: true }

                            Label {
                                objectName: "mdCopy"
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
                                        body.copyRequested(blockRow.codeText);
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
                                // подпись не растягивает — 0 по ширине
                                // безопасно.
                                Item {
                                    width: 0
                                    height: copyHint.implicitHeight

                                    Label {
                                        id: copyHint
                                        objectName: "mdCopied"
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

                            ScrollBar.horizontal: AppScrollBar {
                                policy: codeLabel.implicitWidth > parent.width
                                        ? ScrollBar.AlwaysOn
                                        : ScrollBar.AlwaysOff
                            }

                            Label {
                                id: codeLabel
                                objectName: "mdCodeText"
                                // Подсветку собирает Markdown, а исходник для
                                // «копировать» остаётся в codeText: разметка
                                // и буфер обмена не связаны.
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

    // Ответ ещё не пришёл (или разбирать нечего): единственное, что есть, —
    // сырой текст. Пока парсер не выдал ни одного видимого блока (например,
    // открытый ``` без содержимого), он тоже остаётся единственным.
    Label {
        objectName: "mdRaw"
        anchors.left: parent.left
        anchors.right: parent.right
        // В стриме текст растёт на глазах, а блоки markdown до конца ответа
        // не считаются: пока они пусты, показываем сырой текст, а «…» —
        // только когда текста ещё нет вовсе.
        visible: body.blocks.length === 0
                 && (body.text.length > 0 || body.pending)
        text: body.pending && body.text.length === 0 ? "…" : body.text
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: body.isError ? Theme.textError
                            : body.notice ? Theme.warning : Theme.text
        font.family: Theme.uiFont
        font.pixelSize: Theme.chatFontSize
        lineHeight: Theme.chatLineHeight
    }
}
