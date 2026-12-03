import QtQuick
import QtQuick.Controls

// Пилюля композера: показывает выбранное значение и раскрывает меню вариантов.
// options: [{ key, title }], выбор уходит наружу сигналом picked(key).
Rectangle {
    id: root

    property var options: []
    property string currentKey: ""
    property string caption: "" // необязательная подпись перед значением

    signal picked(string key)

    readonly property var current: {
        for (let i = 0; i < options.length; ++i) {
            if (options[i].key === currentKey)
                return options[i];
        }
        return null;
    }
    readonly property string valueText: current ? String(current.title) : (currentKey || "—")
    readonly property string label: caption.length ? caption + ": " + valueText : valueText

    implicitWidth: labelItem.implicitWidth + 18
    implicitHeight: 22
    radius: height / 2
    color: (hover.hovered || menu.visible) ? Theme.controlHover : Theme.control
    border.width: 1
    border.color: menu.visible ? Theme.accent : "transparent"

    Text {
        id: labelItem
        anchors.centerIn: parent
        text: root.label
        color: Theme.textSecondary
        font.family: Theme.uiFont
        font.pixelSize: 11
    }

    HoverHandler {
        id: hover
        cursorShape: Qt.PointingHandCursor
    }

    TapHandler {
        onTapped: menu.visible ? menu.close() : menu.open()
    }

    Popup {
        id: menu
        parent: root
        x: 0
        y: -height - 4
        width: Math.max(root.width, 168)
        padding: 4

        background: Rectangle {
            color: Theme.popup
            radius: Theme.radius
            border.width: 1
            border.color: Theme.border
        }

        contentItem: Column {
            spacing: 1

            Repeater {
                model: root.options

                delegate: Rectangle {
                    id: item
                    required property var modelData

                    width: menu.width - 8
                    height: 24
                    radius: Theme.radius
                    color: (itemHover.hovered || modelData.key === root.currentKey)
                           ? Theme.control : "transparent"

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        x: 8
                        width: parent.width - 16
                        text: String(modelData.title)
                        elide: Text.ElideRight
                        color: modelData.key === root.currentKey ? Theme.text : Theme.textSecondary
                        font.family: Theme.uiFont
                        font.pixelSize: 12
                    }

                    HoverHandler {
                        id: itemHover
                        cursorShape: Qt.PointingHandCursor
                    }

                    TapHandler {
                        onTapped: {
                            menu.close();
                            root.picked(String(modelData.key));
                        }
                    }
                }
            }
        }
    }
}
