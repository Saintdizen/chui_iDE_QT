import QtQuick
import QtQuick.Controls

// Разделитель пунктов меню: тонкая линия цвета границы, с отступами по бокам.
MenuSeparator {
    id: control

    implicitHeight: 9

    contentItem: Rectangle {
        implicitHeight: 1
        anchors.verticalCenter: parent.verticalCenter
        x: 8
        width: parent.width - 16
        color: Theme.border
    }
}
