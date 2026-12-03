import QtQuick
import QtQuick.Controls
import ChuiIde

Rectangle {
    id: strip
    // Табы живут в шапке островка: фон шапки, без своего отступа.
    color: "transparent"
    implicitHeight: 28

    property var controller: null

    ListView {
        id: tabList
        anchors.fill: parent
        orientation: ListView.Horizontal
        clip: true
        spacing: 2
        model: strip.controller ? strip.controller.tabCount : 0
        currentIndex: strip.controller ? strip.controller.activeIndex : -1

        delegate: Rectangle {
            width: Math.max(110, label.implicitWidth + 44)
            height: strip.height
            color: ListView.isCurrentItem ? Theme.surface : "transparent"

            Text {
                id: label
                anchors.left: parent.left
                anchors.leftMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 36
                elide: Text.ElideMiddle
                text: strip.controller ? strip.controller.fileNameAt(index) : ""
                color: ListView.isCurrentItem ? Theme.text : Theme.textDim
                font.pixelSize: Theme.fontSize
            }

            MouseArea {
                anchors.fill: parent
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
                        if (strip.controller)
                            strip.controller.closeTab(index)
                    }
                }
            }
        }
    }
}
