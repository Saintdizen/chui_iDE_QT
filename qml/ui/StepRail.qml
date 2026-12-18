import QtQuick
import ChuiIde

// Рельса шага лестницы: вертикальная шина и узел-точка на ней.
//
// Шина не свисает за край лестницы: у первого шага (сверху) она начинается
// от узла, у последнего — только доходит до него. Между шагами рельсу тянут
// соседи, поэтому на промежутке она остаётся непрерывной.
Item {
    id: rail

    // Первый сверху и последний снизу шаги лестницы.
    property bool first: false
    property bool last: false
    // Исход вызова: 0 — идёт, 1 — удачно, 2 — ошибка, 3 — мысли (серая шина).
    property int railState: 1
    // Промежуток до следующего шага: рельса заходит в него, иначе шина
    // рвалась бы на стыке шагов.
    property real gap: 0

    readonly property color tone: railState === 2 ? Theme.chatLedFail
                                                  : railState === 0 ? Theme.chatLedRun
                                                                    : railState === 3 ? Theme.textTertiary
                                                                                      : Theme.chatLedOk

    // Геометрия та же, что у светодиода карточки (ToolCallCard): шина на 1 px
    // от левого края, узел — на линии шапки (5 px от верха), точка 6 px.
    readonly property real nodeTop: 5
    readonly property real nodeSize: 6

    Rectangle {
        id: line
        objectName: "stepRailLine"
        x: 1
        width: Theme.chatRailWidth
        radius: width / 2
        color: rail.tone
        opacity: 0.85
        y: rail.first ? rail.nodeTop : 0
        height: (rail.last ? rail.height - rail.nodeTop : rail.height + rail.gap) - y
    }

    Rectangle {
        objectName: "stepRailNode"
        anchors.horizontalCenter: line.horizontalCenter
        y: rail.nodeTop
        width: rail.nodeSize
        height: rail.nodeSize
        radius: width / 2
        color: rail.tone
    }
}
