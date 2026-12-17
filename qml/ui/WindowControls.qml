pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Shapes
import ChuiIde

// Кнопки управления окном: три значка рисуем сами, одной толщиной штриха и
// одним цветом. Значки из темы рабочего стола (Breeze/Adwaita) пробовали
// брать раньше — но у «свернуть», «развернуть» и «закрыть» там разная толщина
// штриха и (у крестика) свой цвет, поэтому кнопки выглядели неровно и лезли
// вперёд заголовка. Свои линии 16×16 дают одинаковый вес всем трём.
Row {
    id: root

    property var target: null
    property int controlSize: 26
    readonly property bool maximized: target && target.visibility === Window.Maximized

    // Толщина штриха одна на все кнопки — ровно 2 px по целым координатам
    // сетки 16×16: штрих 1.5 с полупиксельными концами размазывался на два
    // пикселя, и горизонталь «свернуть» выглядела тоньше диагоналей крестика.
    // 2 px — та же толщина, что у полосок меню в шапке.
    readonly property real glyphWeight: 2

    height: controlSize
    spacing: 2

    // Значок — линии 16×16 из окна-примера (example src/renderer/ui/dom.ts).
    component Glyph: Item {
        id: glyphItem
        property var paths: []
        property color stroke: Theme.textDim
        property real weight: root.glyphWeight

        implicitWidth: 16
        implicitHeight: 16

        scale: width / 16
        transformOrigin: Item.TopLeft

        Repeater {
            model: glyphItem.paths
            delegate: Item {
                id: glyphPart
                // Путь штриха строкой SVG (см. glyphItem.paths).
                required property string modelData

                width: 16
                height: 16
                Shape {
                    anchors.fill: parent
                    ShapePath {
                        strokeColor: glyphItem.stroke
                        strokeWidth: glyphItem.weight
                        fillColor: "transparent"
                        capStyle: ShapePath.RoundCap
                        joinStyle: ShapePath.RoundJoin
                        PathSvg { path: glyphPart.modelData }
                    }
                }
            }
        }
    }

    component Control: Rectangle {
        id: btn
        // paths — глиф кнопки, строки SVG на сетке 16×16.
        property var paths: []
        property bool danger: false
        property string tip: ""
        signal clicked()

        // Покой — приглушённый цвет: кнопки видны, но не спорят с заголовком.
        // Наведение — светлее; «закрыть» на своей красной подсветке — белым.
        readonly property color glyphColor: btn.danger && hoverHandler.hovered
                                            ? "#ffffff"
                                            : (hoverHandler.hovered ? Theme.text : Theme.textDim)

        width: root.controlSize
        height: root.controlSize
        radius: Theme.radius
        color: hoverHandler.hovered
               ? (btn.danger ? Theme.error : Theme.control)
               : "transparent"

        Glyph {
            anchors.centerIn: parent
            paths: btn.paths
            stroke: btn.glyphColor
        }

        ToolTip.text: btn.tip
        ToolTip.visible: hoverHandler.hovered && btn.tip.length > 0
        ToolTip.delay: 500

        HoverHandler { id: hoverHandler }
        TapHandler {
            acceptedButtons: Qt.LeftButton
            onTapped: btn.clicked()
        }
    }

    Control {
        paths: ["M4 8h8"]
        tip: qsTr("Свернуть")
        onClicked: if (root.target) root.target.showMinimized()
    }
    Control {
        paths: root.maximized ? ["M6 3h7v7", "M3 6h7v7h-7z"]
                              : ["M4 4h8v8h-8z"]
        tip: root.maximized ? qsTr("Восстановить") : qsTr("Развернуть")
        onClicked: {
            if (!root.target)
                return
            if (root.target.visibility === Window.Maximized)
                root.target.showNormal()
            else
                root.target.showMaximized()
        }
    }
    Control {
        paths: ["M4 4l8 8", "M12 4l-8 8"]
        tip: qsTr("Закрыть")
        danger: true
        onClicked: if (root.target) root.target.close()
    }
}
