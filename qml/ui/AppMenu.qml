import QtQuick
import QtQuick.Controls

// Меню в стиле приложения: тёмная плашка темы вместо системного светлого
// списка. Пункты объявляются как обычно (AppMenuItem / AppMenuSeparator).
Menu {
    id: menu

    implicitWidth: 210
    padding: 4
    overlap: 0
    font.family: Theme.uiFont
    font.pixelSize: 12

    delegate: AppMenuItem {}

    background: Rectangle {
        color: Theme.popup
        radius: Theme.radius
        border.width: 1
        border.color: Theme.border
    }

    enter: Transition {
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 90 }
    }

    exit: Transition {
        NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 70 }
    }
}
