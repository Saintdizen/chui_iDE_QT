pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Effects
import ChuiIde

// Кнопка тулбара — атом второго уровня: плоская кнопка под значок (и
// необязательную подпись). Наружу открыто только то, что не ломает стиль:
// iconSource/iconTint, text, tooltip, checked. Заливка, радиус, шрифт и
// отступы зашиты — их задаёт Theme.
Button {
    id: btn

    // Значок: SVG белого контура на сетке 24×24, цвет ему даёт iconTint.
    property url iconSource
    // Цвет значка. Прозрачный — картинка рисуется как есть.
    property color iconTint: "transparent"
    // Всплывающая подсказка; пустая — подсказки нет.
    property string tooltip: ""

    // Значок задан (сравниваем строкой: url с пустым путём — это "").
    readonly property bool hasIcon: btn.iconSource.toString().length > 0

    implicitWidth: Math.max(24, Math.ceil(content.implicitWidth) + 12)
    implicitHeight: 24
    padding: 0
    hoverEnabled: true
    focusPolicy: Qt.TabFocus

    background: Rectangle {
        radius: Theme.radius
        color: {
            if (!btn.enabled)
                return "transparent"
            if (btn.down)
                return Theme.controlHover
            if (btn.checked)
                return Theme.accentFill
            if (btn.hovered)
                return Theme.control
            return "transparent"
        }
        // Кольцо фокуса с клавиатуры — только у включённой кнопки и когда
        // заливка не спорит с акцентом.
        border.width: btn.activeFocus && !btn.checked && btn.enabled ? 1 : 0
        border.color: Theme.accent

        Behavior on color { ColorAnimation { duration: 90 } }
    }

    contentItem: Item {
        id: content
        implicitWidth: row.implicitWidth
        implicitHeight: row.implicitHeight

        Row {
            id: row
            anchors.centerIn: parent
            spacing: 4

            Image {
                id: glyph
                visible: btn.hasIcon
                anchors.verticalCenter: parent.verticalCenter
                width: 16
                height: 16
                source: btn.iconSource
                sourceSize.width: 16
                sourceSize.height: 16
                fillMode: Image.PreserveAspectFit
                smooth: true
                opacity: btn.enabled ? 1 : 0.45
                layer.enabled: btn.iconTint.a > 0
                layer.effect: MultiEffect {
                    colorization: 1.0
                    colorizationColor: btn.iconTint
                }
            }

            Text {
                visible: btn.text.length > 0
                anchors.verticalCenter: parent.verticalCenter
                text: btn.text
                color: !btn.enabled ? Theme.textDisabled
                                    : btn.checked ? Theme.textHover
                                                  : btn.hovered ? Theme.textHover : Theme.text
                font.family: Theme.uiFont
                font.pixelSize: 12
                font.variableAxes: Theme.textAxes
            }
        }
    }

    ToolTip.visible: btn.hovered && btn.tooltip.length > 0 && btn.enabled
    ToolTip.text: btn.tooltip
    ToolTip.delay: 500
}
