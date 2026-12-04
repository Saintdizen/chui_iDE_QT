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

    signal closeRequested()
    signal activated(string path, int line)

    backgroundColor: Theme.islandBg
    headerVisible: true
    headerSeparator: false

    function activateRow(row) {
        if (!model || row < 0 || row >= model.count)
            return
        const info = model.rowInfo(row)
        panel.activated(info.path, info.line)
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
            radius: 4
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
                    radius: 3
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
                acceptedButtons: Qt.LeftButton
                onClicked: {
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

        // Клавиатура: стрелки водят по списку, Enter открывает строку.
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
            } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                panel.activateRow(list.currentIndex)
                event.accepted = true
            }
        }
    }
}
