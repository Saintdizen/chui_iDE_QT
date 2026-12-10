pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Нижняя панель рабочей области — «Проблемы»: диагностика языковых серверов
// (LspClient → LspManager → DiagnosticsModel). Список плоский: файл, строка,
// сообщение; Enter и двойной клик открывают файл на этой строке.
Island {
    id: panel

    // Модель диагностики приходит из контроллера (controller.diagnostics).
    property var model: null

    // Быстрые правки к строке: панель только просит и показывает, а
    // спрашивает и применяет контроллер (сигналы ниже). Так панель не знает
    // про LSP: правки приходят тем же путём, что у агента.
    property var codeActions: []
    property string codeActionsNote: ""

    signal closeRequested()
    signal activated(string path, int line)
    signal codeActionsRequested(int row)
    signal codeActionChosen(int index)
    // «Спросить об этом»: путь, строка и готовая подпись диагностики едут
    // в чат (TASKS.md, «Чат»). Связывает их Main — панель с чатом не знакома.
    signal askRequested(string path, int line, string diagnostic)

    backgroundColor: Theme.islandBg
    headerVisible: true
    headerSeparator: false

    function activateRow(row) {
        if (!model || row < 0 || row >= model.count)
            return
        const info = model.rowInfo(row)
        panel.activated(info.path, info.line)
    }

    // Меню правок открывается у своей строки: у курсора мыши его не видно,
    // если позже список пришёл на строку, выбранную стрелками.
    function rowAnchorY(row) {
        const item = list.itemAtIndex(row)
        return item ? item.mapToItem(panel, 0, item.height).y : 4
    }

    function requestFixes(row) {
        if (!model || row < 0 || row >= model.count)
            return
        list.currentIndex = row
        codeActionsRequested(row)
        // Меню открывается сразу и дописывается ответом: ждать сервер молча
        // (правки приходят сигналом) значит повесить панель без объяснения.
        fixesMenu.x = 12
        fixesMenu.y = Math.max(4, Math.min(panel.height - 60, rowAnchorY(row)))
        fixesMenu.open()
    }

    // Строка «Проблем» — в вопрос к ассистенту. Тяжесть и источник едут вместе
    // с текстом: «ошибка (clangd): …» говорит модели больше, чем голый текст,
    // а строка — с единицы (LSP считает с нуля).
    function askRow(row) {
        if (!model || row < 0 || row >= model.count)
            return
        const info = model.rowInfo(row)
        const kind = info.severity === 1 ? "ошибка"
                                         : info.severity === 2 ? "предупреждение" : "замечание"
        const source = info.source ? " (" + info.source + ")" : ""
        askRequested(info.path, info.line + 1, kind + source + ": " + info.message)
    }

    component HeaderButton: Item {
        id: headerButton

        property string glyph: ""
        property string tip: ""
        signal clicked()

        implicitWidth: 22
        implicitHeight: 20

        Rectangle {
            anchors.fill: parent
            radius: Theme.radius
            color: headerHover.hovered ? Theme.control : "transparent"
        }
        Text {
            anchors.centerIn: parent
            text: headerButton.glyph
            color: headerHover.hovered ? Theme.text : Theme.textDim
            font.pixelSize: 12
        }
        HoverHandler { id: headerHover }
        TapHandler { onTapped: headerButton.clicked() }

        ToolTip.visible: headerHover.hovered && headerButton.tip.length > 0
        ToolTip.text: headerButton.tip
        ToolTip.delay: 600
    }

    titleBar: Component {
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 4
            spacing: 4

            Text {
                text: qsTr("Проблемы")
                color: Theme.textDim
                font.pixelSize: 11
                font.bold: true
                verticalAlignment: Text.AlignVCenter
            }
            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                // Счётчики вместо «сколько всего»: ошибки и предупреждения
                // различаются цветом и числом, как в строке состояния.
                text: panel.model
                      ? qsTr("%1 ошибок · %2 предупреждений")
                        .arg(panel.model.errorCount).arg(panel.model.warningCount)
                      : ""
                color: Theme.textTertiary
                font.pixelSize: 11
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }
            HeaderButton {
                glyph: "✕"
                tip: qsTr("Скрыть панель (Ctrl+Shift+M)")
                onClicked: panel.closeRequested()
            }
        }
    }

    // Фокус — у списка: стрелки и Enter должны работать сразу после открытия
    // панели, без клика мышью.
    function focusList() {
        list.forceActiveFocus()
    }

    ListView {
        id: list
        anchors.fill: parent
        anchors.margins: 4
        clip: true
        focus: true
        model: panel.model
        currentIndex: -1
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        delegate: Item {
            id: rowItem
            width: list.width
            height: 30

            required property int index
            required property string file
            required property int line
            required property int severity
            required property string message
            required property string source
            required property string path

            readonly property bool current: ListView.isCurrentItem
            // 1 — ошибка (красный), 2 — предупреждение (жёлтый), остальное — инфо.
            readonly property color severityColor: severity === 1 ? Theme.textError
                                                                  : severity === 2 ? Theme.warning
                                                                                   : Theme.info

            Rectangle {
                anchors.fill: parent
                anchors.topMargin: 1
                anchors.bottomMargin: 1
                anchors.leftMargin: 2
                anchors.rightMargin: 2
                radius: Theme.radius
                color: rowItem.current ? Theme.selection
                                       : (rowHover.hovered ? Theme.hover : "transparent")
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                spacing: 8

                // Точка-маркер: цвет — тяжесть, читается без чтения текста.
                Rectangle {
                    Layout.preferredWidth: 6
                    Layout.preferredHeight: 6
                    radius: width / 2
                    color: rowItem.severityColor
                }

                // Файл и строка — человеку нужно знать, куда ведёт строка. LSP
                // считает с нуля, поэтому показываем +1.
                Text {
                    Layout.preferredWidth: Math.min(240, list.width * 0.4)
                    text: rowItem.file + ":" + (rowItem.line + 1)
                    color: Theme.textSecondary
                    font.pixelSize: 11
                    elide: Text.ElideMiddle
                }

                Text {
                    Layout.fillWidth: true
                    text: rowItem.message
                    color: Theme.text
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }

                Text {
                    text: rowItem.source
                    color: Theme.textDim
                    font.pixelSize: 10
                }
            }

            HoverHandler { id: rowHover }

            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                onClicked: (mouse) => {
                    // Правая кнопка — быстрые правки к этой строке: ошибка без
                    // готовой правки видна в панели, а чинят её в редакторе.
                    if (mouse.button === Qt.RightButton) {
                        panel.requestFixes(rowItem.index)
                        return
                    }
                    list.currentIndex = rowItem.index
                    panel.activateRow(rowItem.index)
                }
                onDoubleClicked: panel.activateRow(rowItem.index)
            }
        }

        Text {
            anchors.centerIn: parent
            width: parent.width - 24
            visible: list.count === 0
            text: qsTr("Проблем нет: серверы молчат или для этих файлов их нет")
            color: Theme.textDim
            font.pixelSize: 11
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
        }

        // Клавиатура: стрелки водят по списку, Enter открывает строку,
        // Ctrl+. спрашивает быстрые правки к текущей.
        Keys.onPressed: (event) => {
            if (event.key === Qt.Key_Escape) {
                panel.closeRequested()
                event.accepted = true
            } else if (event.key === Qt.Key_Down) {
                if (list.count > 0)
                    list.currentIndex = Math.min(list.currentIndex + 1, list.count - 1)
                event.accepted = true
            } else if (event.key === Qt.Key_Up) {
                if (list.count > 0)
                    list.currentIndex = Math.max(list.currentIndex - 1, 0)
                event.accepted = true
            } else if (event.key === Qt.Key_Period && (event.modifiers & Qt.ControlModifier)) {
                // Ctrl+. — как быстрая правка в IDE: то же меню без мыши.
                panel.requestFixes(list.currentIndex)
                event.accepted = true
            } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                       && (event.modifiers & Qt.ControlModifier)) {
                // Ctrl+Enter — тот же вопрос к ассистенту, без мыши.
                panel.askRow(list.currentIndex)
                event.accepted = true
            } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                panel.activateRow(list.currentIndex)
                event.accepted = true
            }
        }
    }

    // Меню быстрых правок. Открывается сразу и дописывается ответом сервера:
    // список приходит сигналом, поэтому пустое меню говорит «спрашиваем»,
    // а не «правок нет» — это разные вещи.
    Popup {
        id: fixesMenu
        parent: panel
        width: 280
        padding: 4

        background: Rectangle {
            color: Theme.popup
            radius: Theme.radius
            border.width: 1
            border.color: Theme.border
        }

        contentItem: Column {
            spacing: 1

            // Первым пунктом — не быстрая правка, а вопрос к ассистенту: он
            // есть всегда, даже когда правок сервер не предложил.
            Rectangle {
                id: askItem
                width: fixesMenu.width - 8
                height: 24
                radius: Theme.radius
                color: askHover.hovered ? Theme.control : "transparent"

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    x: 8
                    width: parent.width - 16
                    text: qsTr("Спросить об этом")
                    elide: Text.ElideRight
                    color: Theme.textSecondary
                    font.pixelSize: 11
                }

                HoverHandler { id: askHover }

                TapHandler {
                    onTapped: {
                        panel.askRow(list.currentIndex)
                        fixesMenu.close()
                    }
                }
            }

            Repeater {
                model: panel.codeActions

                delegate: Rectangle {
                    id: fixItem
                    required property var modelData

                    width: fixesMenu.width - 8
                    height: 24
                    radius: Theme.radius
                    // Недоступное действие сервер пометил сам: причина уже
                    // в списке, и цвет отличает его от рабочего.
                    readonly property bool usable: !modelData.disabled
                    color: (fixHover.hovered && fixItem.usable) ? Theme.control : "transparent"

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        x: 8
                        width: parent.width - 16
                        text: String(fixItem.modelData.title)
                        elide: Text.ElideRight
                        color: fixItem.usable ? Theme.textSecondary : Theme.textDisabled
                        font.pixelSize: 11
                    }

                    HoverHandler { id: fixHover }

                    TapHandler {
                        enabled: fixItem.usable
                        onTapped: {
                            panel.codeActionChosen(fixItem.modelData.index)
                            fixesMenu.close()
                        }
                    }
                }
            }

            Text {
                visible: panel.codeActions.length === 0
                x: 8
                width: fixesMenu.width - 16
                text: panel.codeActionsNote.length > 0
                      ? panel.codeActionsNote
                      : qsTr("спрашиваем сервер…")
                color: Theme.textDim
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }
        }
    }
}
