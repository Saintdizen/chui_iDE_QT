import QtQuick
import QtQuick.Controls
import ChuiIde

// Тумблер в стиле приложения: дорожка Theme.control, включённая — accent,
// бегунок едет к правому краю. Штатный Switch базового стиля рисовал чужую
// голубую «пилюлю», поэтому подпись стоит рядом Label'ом, а сам тумблер её
// показывает только если её задали.
Switch {
    id: sw

    implicitWidth: 34
    implicitHeight: 18
    padding: 0
    spacing: 8
    font.family: Theme.uiFont
    font.pixelSize: 12
    font.variableAxes: Theme.textAxes

    indicator: Rectangle {
        x: 0
        y: (sw.height - height) / 2
        implicitWidth: 34
        implicitHeight: 18
        radius: height / 2

        color: sw.checked ? Theme.accent : Theme.control
        border.width: 1
        border.color: sw.activeFocus ? Theme.accent
                                     : sw.hovered ? Theme.borderHover : Theme.border
        opacity: sw.enabled ? 1 : 0.45

        Behavior on color { ColorAnimation { duration: 120 } }

        Rectangle {
            width: 12
            height: 12
            radius: width / 2
            y: (parent.height - height) / 2
            // Включённый — к правому краю, выключенный — к левому.
            x: sw.checked ? parent.width - width - 3 : 3
            color: sw.checked ? Theme.background : Theme.textTertiary

            Behavior on x {
                NumberAnimation { duration: 120; easing.type: Easing.InOutQuad }
            }
        }
    }

    contentItem: Label {
        text: sw.text
        visible: sw.text.length > 0
        color: sw.enabled ? Theme.textSecondary : Theme.textDisabled
        font: sw.font
        verticalAlignment: Text.AlignVCenter
    }
}
