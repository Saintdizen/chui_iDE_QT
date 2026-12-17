import QtQuick
import QtQuick.Controls
import ChuiIde

// Кнопка в стиле приложения: либо акцентная заливка (главное действие /
// опасное действие), либо плоская с тонкой обводкой (второстепенное).
Button {
    id: btn

    // Главное действие — заливка accent.
    property bool primary: false
    // Опасное действие (удаление) — заливка dangerFill.
    property bool danger: false

    implicitHeight: 28
    implicitWidth: Math.max(76, label.implicitWidth + 28)
    padding: 0
    leftPadding: 14
    rightPadding: 14

    contentItem: Text {
        id: label
        text: btn.text
        font.pixelSize: 12
        font.variableAxes: (btn.primary || btn.danger) ? Theme.boldAxes : Theme.textAxes
        color: !btn.enabled ? Theme.textDisabled
             : (btn.primary || btn.danger) ? Theme.textHover : Theme.text
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    background: Rectangle {
        radius: Theme.radius
        color: {
            if (!btn.enabled)
                return btn.primary
                     ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.18)
                     : btn.danger
                     ? Qt.rgba(Theme.dangerFill.r, Theme.dangerFill.g, Theme.dangerFill.b, 0.2)
                     : "transparent"
            if (btn.primary)
                return btn.down ? Theme.accentFill
                     : btn.hovered ? Qt.lighter(Theme.accent, 1.15) : Theme.accent
            if (btn.danger)
                return btn.down ? Qt.darker(Theme.dangerFill, 1.15)
                     : btn.hovered ? Qt.lighter(Theme.dangerFill, 1.15) : Theme.dangerFill
            return btn.down ? Theme.controlHover
                 : btn.hovered ? Theme.control : "transparent"
        }
        border.width: (btn.primary || btn.danger) ? 0 : 1
        border.color: btn.hovered && btn.enabled ? Theme.borderHover : Theme.border
    }
}
