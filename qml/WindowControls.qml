import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Shapes

// Кнопки управления окном в стиле Plasma: шевроны вниз/вверх/двойной вверх
// и красный крестик закрытия — как у соседних окон рабочего стола.
Row {
    id: root

    property var target: null
    property int controlSize: 26
    readonly property bool maximized: target && target.visibility === Window.Maximized

    height: controlSize
    spacing: 2

    // Значок — те же линии 16×16, что в окне-примере (example src/renderer/ui/dom.ts).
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
                        PathSvg { path: modelData }
                    }
                }
            }
        }
    }

    component Control: Rectangle {
        id: btn
        property var paths: []
        property bool danger: false
        property string tip: ""
        signal clicked()

        width: root.controlSize
        height: root.controlSize
        radius: Theme.radius
        color: hoverHandler.hovered
               ? (btn.danger ? Theme.error : Theme.control)
               : "transparent"

        Glyph {
            anchors.centerIn: parent
            paths: btn.paths
            weight: 1.6
            stroke: btn.danger && hoverHandler.hovered ? "#ffffff" : Theme.text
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

    // Глифы чуть крупнее эталонных: на панели 30×30 линия 1.4 при масштабе
    // 0.875 уходила в субпиксель, поэтому 1.6 — минимум для чёткости.
    Control {
        paths: ["M4 6.5l4 4 4-4"]
        tip: qsTr("Свернуть")
        onClicked: if (root.target) root.target.showMinimized()
    }
    Control {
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
        paths: ["M4.6 4.6l6.8 6.8", "M11.4 4.6l-6.8 6.8"]
        tip: qsTr("Закрыть")
        danger: true
        onClicked: if (root.target) root.target.close()
    }
}
