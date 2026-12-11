pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Нижняя панель «Ссылки» (Shift+F12): ответ textDocument/references списком
// того же вида, что результаты поиска по проекту, — «файл:строка» и сама строка
// файла. Enter и клик открывают место; Esc и крестик закрывают панель.
Island {
    id: panel

    // Модель приходит из контроллера (controller.referencesModel).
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

    function selectRow(row) {
        list.currentIndex = row
        if (row >= 0)
            list.positionViewAtIndex(row, ListView.Contain)
    }

    // Фокус — у списка: стрелки и Enter работают сразу после открытия панели,
    // без клика мышью.
    function focusList() {
        list.forceActiveFocus()
    }

    titleBar: Component {
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 4
            spacing: 6

            Text {
                text: qsTr("Ссылки")
                color: Theme.textDim
                font.pixelSize: 11
                font.bold: true
                verticalAlignment: Text.AlignVCenter
            }

            // Имя символа: по нему видно, что именно спросили, — панель живёт
            // ниже редактора, и без подписи список читался бы сам по себе.
            Text {
                Layout.maximumWidth: 220
                text: panel.model && panel.model.symbol.length > 0
                      ? panel.model.symbol : ""
                color: Theme.textSecondary
                font.family: Theme.monoFont
                font.pixelSize: 11
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }

            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: {
                    if (!panel.model)
                        return ""
                    // Пустая заметка — ответа ещё нет: молчание не выдаём ни за
                    // «никто не использует», ни за «сервер не умеет».
                    return panel.model.note.length > 0 ? panel.model.note : qsTr("спрашиваю сервер…")
                }
                color: Theme.textTertiary
                font.pixelSize: 11
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }

            Item {
                implicitWidth: 22
                implicitHeight: 20

                Rectangle {
                    anchors.fill: parent
                    radius: Theme.radius
                    color: closeHover.hovered ? Theme.control : "transparent"
                }

                Text {
                    anchors.centerIn: parent
                    text: "\u00d7"
                    color: closeHover.hovered ? Theme.text : Theme.textDim
                    font.pixelSize: 14
                }

                HoverHandler { id: closeHover }
                TapHandler { onTapped: panel.closeRequested() }
            }
        }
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
            height: 34

            required property int index
            required property string file
            required property int line
            required property string text
            required property string path

            readonly property bool current: ListView.isCurrentItem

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

            ColumnLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                spacing: 0

                Label {
                    Layout.fillWidth: true
                    Layout.topMargin: 2
                    text: rowItem.file + ":" + rowItem.line
                    color: rowItem.current ? Theme.textHover : Theme.textSecondary
                    font.pixelSize: 10
                    elide: Text.ElideMiddle
                }

                Label {
                    Layout.fillWidth: true
                    text: rowItem.text
                    color: rowItem.current ? Theme.textHover : Theme.text
                    font.family: Theme.monoFont
                    font.pixelSize: 11
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                }
            }

            HoverHandler { id: rowHover }

            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton
                onClicked: {
                    panel.selectRow(rowItem.index)
                    panel.activateRow(rowItem.index)
                }
                onDoubleClicked: panel.activateRow(rowItem.index)
            }
        }

        // Пустой список: причина уже в шапке (note), здесь только «куда смотреть».
        Text {
            anchors.centerIn: parent
            width: parent.width - 24
            visible: list.count === 0
            text: qsTr("Shift+F12 — ссылки на слово под кареткой")
            color: Theme.textDim
            font.pixelSize: 11
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
        }

        Keys.onPressed: (event) => {
            if (event.key === Qt.Key_Escape) {
                panel.closeRequested()
                event.accepted = true
            } else if (event.key === Qt.Key_Down) {
                if (list.count > 0)
                    panel.selectRow(Math.min(list.currentIndex + 1, list.count - 1))
                event.accepted = true
            } else if (event.key === Qt.Key_Up) {
                if (list.count > 0)
                    panel.selectRow(Math.max(list.currentIndex - 1, 0))
                event.accepted = true
            } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                panel.activateRow(list.currentIndex)
                event.accepted = true
            }
        }
    }
}
