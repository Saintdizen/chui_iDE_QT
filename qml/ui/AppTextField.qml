import QtQuick
import QtQuick.Controls
import ChuiIde

// Поле ввода в стиле приложения: поверхность surface, тонкая рамка,
// акцентная рамка в фокусе — вместо чёрного фона базового стиля.
TextField {
    id: field

    implicitHeight: 24
    font.pixelSize: 12
    color: Theme.text
    placeholderTextColor: Theme.placeholderText
    selectByMouse: true
    leftPadding: 10
    rightPadding: 10
    topPadding: 0
    bottomPadding: 0
    verticalAlignment: TextInput.AlignVCenter
    hoverEnabled: true

    // Контекстное меню — своё, в стиле окна: штатное базового стиля
    // открывается системным попапом с иконками темы.
    ContextMenu.menu: AppTextContextMenu { editor: field }

    background: Rectangle {
        radius: Theme.radius
        color: Theme.surface
        border.width: 1
        border.color: field.activeFocus ? Theme.accent
                    : field.hovered ? Theme.borderHover : Theme.border

        Behavior on border.color { ColorAnimation { duration: 90 } }
    }
}
