import QtQuick
import QtQuick.Controls

// Разделитель пунктов меню: тонкая линия цвета границы, с отступами по бокам.
MenuSeparator {
    id: control

    implicitHeight: 9

    // Контрол растягивает contentItem по своей высоте, поэтому implicitHeight
    // у самого прямоугольника не спасает — линия выходит полосой в 7 px.
    // Держим её отдельным элементом с заданной высотой: растянется обёртка,
    // а линия останется в 1 px.
    contentItem: Item {
        Rectangle {
            height: 1
            anchors.verticalCenter: parent.verticalCenter
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            color: Theme.border
        }
    }
}
