pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

Rectangle {
    id: strip
    // Табы живут в шапке островка, но по цвету сливаются с телом редактора.
    color: Theme.islandBg
    implicitHeight: Theme.headerHeight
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
        // Отступ полосы от левого края островка — как у чипа сверху (3 px):
        // первая вкладка не липнет к скруглению шапки.
        anchors.leftMargin: 3
        orientation: ListView.Horizontal
        clip: true
        spacing: 4
        model: strip.controller ? strip.controller.documents : null
        currentIndex: strip.controller ? strip.controller.activeIndex : -1

        delegate: Item {
            id: tabItem
            required property int index
            // Роли DocumentModel: имя и несохранённые правки.
            required property string fileName
            required property bool modified

            readonly property bool current: strip.controller
                                             ? strip.controller.activeIndex === tabItem.index
                                             : false

            // Ширина по тексту, как у чипа композера: подпись не шире 150,
            // поля по 8 px и зазор 6 px до крестика.
            width: Math.max(58, Math.min(label.implicitWidth, 150) + 32)
            height: strip.height

            // Вкладка — чип композера: скругление 6, заливка Theme.control
            // у активной и под курсором, без обводки.
            Rectangle {
                id: pill
                anchors.fill: parent
                anchors.topMargin: 3
                anchors.bottomMargin: 3
                radius: Theme.radiusLarge
                color: tabItem.current || tabMouse.containsMouse ? Theme.control
                                                               : "transparent"
            }

            Text {
                id: label
                anchors.left: parent.left
                anchors.leftMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 32
                elide: Text.ElideMiddle
                text: tabItem.fileName
                      ? (tabItem.modified ? "\u2022 " + tabItem.fileName : tabItem.fileName)
                      : ""
                color: tabItem.current ? Theme.text : Theme.textSecondary
                font.family: Theme.uiFont
                font.pixelSize: 11
            }

            MouseArea {
                id: tabMouse
                anchors.fill: parent
                hoverEnabled: true
                onClicked: {
                    if (strip.controller)
                        strip.controller.setActiveIndex(tabItem.index)
                }
            }

            // Крестик как у чипа: 12 px, гаснет до textTertiary и светлеет
            // до Theme.text под своим курсором.
            Text {
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                text: "\u00d7"
                color: crossMouse.containsMouse ? Theme.text : Theme.textTertiary
                font.pixelSize: 12

                MouseArea {
                    id: crossMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    anchors.margins: -4
                    onClicked: {
                        if (!strip.controller)
                            return
                        strip.requestClose(tabItem.index)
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
            radius: Theme.popupRadius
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
