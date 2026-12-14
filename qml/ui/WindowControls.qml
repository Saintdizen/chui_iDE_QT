pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Shapes
import ChuiIde

// Кнопки управления окном: значок берётся из темы иконок системы (Breeze у
// Plasma, Adwaita у GNOME) — так кнопки выглядят как у соседних окон рабочего
// стола. Если темы иконок нет (минимальная тема, Windows/macOS без XDG-темы),
// рисуем резервный глиф теми же линиями 16×16, что были раньше.
Row {
    id: root

    property var target: null
    property int controlSize: 26
    readonly property bool maximized: target && target.visibility === Window.Maximized

    height: controlSize
    spacing: 2

    // Запасной значок — линии 16×16 из окна-примера (example src/renderer/ui/dom.ts).
    component Glyph: Item {
        id: glyphItem
        property var paths: []
        property color stroke: Theme.textSecondary
        property real weight: 1.4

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
        // iconNames — имена в теме иконок, первое найденное и берётся;
        // paths — резервный глиф, если в теме ничего нет.
        property var iconNames: []
        property var paths: []
        property bool danger: false
        property string tip: ""
        signal clicked()

        readonly property bool themeIcon: iconNames.length > 0 && SystemIcons.hasThemeIcon(iconNames)
        readonly property color glyphColor: btn.danger && hoverHandler.hovered ? "#ffffff" : Theme.text

        width: root.controlSize
        height: root.controlSize
        radius: Theme.radius
        color: hoverHandler.hovered
               ? (btn.danger ? Theme.error : Theme.control)
               : "transparent"

        // Значок из темы: у обычных кнопок он тонируется в цвет палитры, у
        // «закрыть» цвета остаются системные (в Breeze крестик красный),
        // а на красной подсветке — белый.
        Image {
            anchors.centerIn: parent
            visible: btn.themeIcon
            sourceSize: Qt.size(16, 16)
            fillMode: Image.PreserveAspectFit
            smooth: true
            source: {
                if (!btn.themeIcon)
                    return "";
                if (btn.danger && !hoverHandler.hovered)
                    return SystemIcons.themeIconUrl(btn.iconNames, 16);
                return SystemIcons.iconUrl(btn.iconNames, 16, btn.glyphColor);
            }
        }

        Glyph {
            anchors.centerIn: parent
            visible: !btn.themeIcon
            paths: btn.paths
            weight: 1.6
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
        iconNames: ["window-minimize", "go-down"]
        paths: ["M4 6.5l4 4 4-4"]
        tip: qsTr("Свернуть")
        onClicked: if (root.target) root.target.showMinimized()
    }
    Control {
        iconNames: root.maximized ? ["window-restore", "view-restore", "go-up"]
                                  : ["window-maximize", "go-up"]
        paths: root.maximized ? ["M4 9.5l4-4 4 4", "M4 13l4-4 4 4"]
                              : ["M4 9.5l4-4 4 4"]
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
        iconNames: ["window-close", "dialog-close"]
        paths: ["M4.6 4.6l6.8 6.8", "M11.4 4.6l-6.8 6.8"]
        tip: qsTr("Закрыть")
        danger: true
        onClicked: if (root.target) root.target.close()
    }
}
