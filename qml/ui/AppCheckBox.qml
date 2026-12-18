import QtQuick
import QtQuick.Controls
import QtQuick.Effects
import ChuiIde

// Флажок в стиле приложения: квадрат 14×14 со скруглением radiusSmall,
// включённый — заливка accent с тёмной галочкой. Штатный CheckBox базового
// стиля рисовал чужую рамку и чужую галочку.
CheckBox {
    id: box

    implicitHeight: 22
    padding: 0
    spacing: 6
    // Шрифт задаётся здесь, а не в подписи: место вызова может его менять.
    font.family: Theme.uiFont
    font.pixelSize: 12
    font.variableAxes: Theme.textAxes

    indicator: Rectangle {
        x: 0
        y: (box.height - height) / 2
        implicitWidth: 14
        implicitHeight: 14
        radius: Theme.radiusSmall

        color: box.checked ? Theme.accent : Theme.surface
        border.width: 1
        border.color: box.activeFocus ? Theme.accent
                                      : box.hovered ? Theme.borderHover : Theme.border
        opacity: box.enabled ? 1 : 0.45

        Behavior on color { ColorAnimation { duration: 90 } }

        // Галочка — белый SVG на сетке 24×24: в квадрате 14×14 штрих выходит
        // теми же 1.8 px, что рисовал Canvas. Цвет ей даёт MultiEffect.
        Item {
            objectName: "checkMark"
            anchors.fill: parent
            visible: box.checked
            opacity: box.checked ? 1 : 0

            Image {
                anchors.fill: parent
                source: "qrc:/icons/ui-check.svg"
                sourceSize.width: width
                sourceSize.height: height
                fillMode: Image.PreserveAspectFit
                smooth: true
                layer.enabled: true
                layer.effect: MultiEffect {
                    colorization: 1.0
                    colorizationColor: Theme.background
                }
            }

            Behavior on opacity { NumberAnimation { duration: 90 } }
        }
    }

    contentItem: Label {
        text: box.text
        visible: box.text.length > 0
        color: box.enabled ? Theme.textSecondary : Theme.textDisabled
        font: box.font
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
}
