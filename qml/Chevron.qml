import QtQuick
import QtQuick.Shapes
import ChuiIde

// Раскрывашка — один значок на всё приложение (шапка карточки вызова,
// проводник). Раньше это были текстовые глифы «▸»/«▾»: в UI-шрифте они
// разной ширины, садятся на базовую линию по-своему и в мелком кегле
// выглядят либо жирной кляксой, либо точкой. Поэтому угол рисуется двумя
// линиями одной толщины: свёрнуто — смотрит вправо, раскрыто — вниз.
Item {
    id: root

    // Состояние разворота: угол поворачивается, а не подменяется другим глифом.
    property bool expanded: false
    property color color: Theme.textTertiary
    // Толщина линии в пикселях (до масштаба): 1.4 читается и в 10 px, и в 12 px.
    property real weight: 1.4
    // Длительность поворота, мс; 0 — без анимации (списки с переиспользованием).
    property int duration: 120

    implicitWidth: 10
    implicitHeight: 10

    // Геометрия нарисована в сетке 10×10, поэтому мелкий значок
    // (проводник) — это тот же рисунок, а не другая иконка.
    readonly property real glyphScale: Math.min(width, height) / 10

    rotation: root.expanded ? 0 : -90
    transformOrigin: Item.Center

    Behavior on rotation {
        NumberAnimation {
            duration: root.duration
            easing.type: Easing.OutCubic
        }
    }

    Shape {
        width: 10
        height: 10
        anchors.centerIn: parent
        scale: root.glyphScale
        // Линии без заливки: сглаживание обязательно, иначе угол
        // на дробном масштабе распадается на ступеньки.
        antialiasing: true
        preferredRendererType: Shape.CurveRenderer

        ShapePath {
            strokeColor: root.color
            strokeWidth: root.weight
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin

            // Вершина угла внизу по центру, плечи — на одной высоте.
            startX: 2
            startY: 3.4
            PathLine { x: 5; y: 6.6 }
            PathLine { x: 8; y: 3.4 }
        }
    }
}
