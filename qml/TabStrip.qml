import QtQuick
import QtQuick.Controls
import ChuiIde

Rectangle {
    id: strip
    // Табы живут в шапке островка, но по цвету сливаются с телом редактора.
    color: Theme.islandBg
    implicitHeight: 28
    // Полоса табов — это шапка островка: её верхние углы повторяют дугу
    // островка, иначе фон табов закрашивает скругление.
    topLeftRadius: Theme.islandRadius - 1
    topRightRadius: Theme.islandRadius - 1

    property var controller: null
    // Вкладка, которую ждёт подтверждения на закрытие с потерей правок.
    property int pendingIndex: -1

    ListView {
        id: tabList
        anchors.fill: parent
        orientation: ListView.Horizontal
        clip: true
        spacing: 4
        model: strip.controller ? strip.controller.documents : null
        currentIndex: strip.controller ? strip.controller.activeIndex : -1

        delegate: Item {
            readonly property bool current: strip.controller ? strip.controller.activeIndex === index : false

            // Ширина по тексту: зазор до крестика постоянный и маленький.
            width: Math.max(58, label.implicitWidth + 32)
            height: strip.height

            // Вкладка — пилюля: скругление по всей высоте, без обводки.
            Rectangle {
                id: pill
                anchors.fill: parent
                anchors.topMargin: 3
                anchors.bottomMargin: 3
                radius: height / 2
                color: current ? Theme.surface
                               : (tabMouse.containsMouse ? Theme.surface : "transparent")
            }

            Text {
                id: label
                anchors.left: parent.left
                anchors.leftMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 28
                elide: Text.ElideMiddle
                text: model.fileName ? (model.modified ? "\u2022 " + model.fileName : model.fileName) : ""
                color: current ? Theme.text : Theme.textDim
                font.pixelSize: Theme.fontSize
            }

            MouseArea {
                id: tabMouse
                anchors.fill: parent
                hoverEnabled: true
                onClicked: {
                    if (strip.controller)
                        strip.controller.setActiveIndex(index)
                }
            }

            Text {
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                text: "\u00d7"
                color: Theme.textDim
                font.pixelSize: Theme.fontSize + 2

                MouseArea {
                    anchors.fill: parent
                    anchors.margins: -4
                    onClicked: {
                        if (!strip.controller)
                            return
                        strip.requestClose(index)
                    }
                }
            }
        }
    }

    // Закрытие вкладки с подтверждением, если есть несохранённые правки.
    function requestClose(index) {
        if (!controller || index < 0)
            return
        const doc = controller.documentAt(index)
        if (doc && doc.modified) {
            pendingIndex = index
            closeDialog.open()
            return
        }
        controller.closeTab(index)
    }

    Shortcut { sequences: ["Ctrl+W"]; onActivated: strip.requestClose(strip.controller ? strip.controller.activeIndex : -1) }

    Dialog {
        id: closeDialog
        parent: Overlay.overlay
        anchors.centerIn: Overlay.overlay
        modal: true
        width: 360
        title: qsTr("Есть несохранённые изменения")
        standardButtons: Dialog.NoButton

        background: Rectangle {
            color: Theme.surface
            radius: 10
            border.color: Theme.border
        }

        Label {
            width: parent.width
            text: qsTr("Закрыть вкладку без сохранения?")
            wrapMode: Text.WordWrap
            color: Theme.text
        }

        footer: Row {
            anchors.right: parent.right
            spacing: 8

            Button {
                text: qsTr("Отмена")
                onClicked: closeDialog.close()
            }
            Button {
                text: qsTr("Закрыть без сохранения")
                onClicked: {
                    if (strip.controller)
                        strip.controller.closeTab(strip.pendingIndex)
                    closeDialog.close()
                }
            }
        }
    }
}
