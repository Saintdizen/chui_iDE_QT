import QtQuick
import QtQuick.Controls

// Пункт меню в стиле приложения. Механика (наведение, нажатие, trigger,
// enabled) остаётся у MenuItem — переопределены только фон и текст.
MenuItem {
    id: control

    leftPadding: 10
    rightPadding: 10
    implicitHeight: 26
    font.family: Theme.uiFont
    font.pixelSize: 12

    contentItem: Text {
        text: control.text
        font: control.font
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
        color: !control.enabled ? Theme.textDisabled
             : control.highlighted ? Theme.text
             : Theme.textSecondary
    }

    background: Rectangle {
        radius: Theme.radius
        color: control.highlighted ? Theme.control : "transparent"
    }
}
