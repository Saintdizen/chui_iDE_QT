// colorizationColor читает tint снаружи, поэтому вложенный эффект объявлен
// связанным: id внешнего значка виден формально (qmllint, P1.9).
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Effects
import ChuiIde

// Значок стадии хода агента: думает → инструмент → ответ.
// Рисунок — файл phase-<kind>.svg, белый контур на сетке 24×24. У стадии
// свой цвет (акцент у текущей, тусклый у будущей), а SVG-файл цвет не
// отдаёт, поэтому перекраска идёт MultiEffect'ом, как в ToolIcon.
Item {
    id: icon
    // think | tool | answer — те же имена, что в turnPhase, кроме стадии
    // «думает»: она в контроллере называется thinking.
    property string kind: "think"
    property color tint: Theme.textDisabled

    implicitWidth: 12
    implicitHeight: 12

    Image {
        id: glyph
        objectName: "phaseIconGlyph"
        anchors.fill: parent
        source: "qrc:/icons/phase-" + icon.kind + ".svg"
        // Растр по размеру на экране: 12 px значок — те же 1.3 px штриха,
        // что были у Canvas'а, и контур не мылится.
        sourceSize.width: width
        sourceSize.height: height
        fillMode: Image.PreserveAspectFit
        smooth: true
        layer.enabled: true
        layer.effect: MultiEffect {
            colorization: 1.0
            colorizationColor: icon.tint
        }
    }
}
