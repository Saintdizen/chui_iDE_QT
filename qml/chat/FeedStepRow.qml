pragma ComponentBehavior: Bound

import QtQuick
import ChuiIde

// Шаг ленты: подряд идущие ступени одного шага агента одной «лестницей»
// (StepList). Строкой ленты идёт весь шаг — его отдаёт ChatFeedModel (роли
// stepModel и stepCount), — а каждая ступень становится отдельной: карточка
// размышлений (ThinkingCard) или карточка вызова (ToolCallCard) с выводом,
// свой узел на общей рельсе (StepRail).
//
// Размышления — такая же ступень, как вызов: они приходят раньше ответа и
// живут в ленте всегда, поэтому у них серая шина и своя карточка.
//
// В «Плотной» вёрстке шаг из одних удачных вызовов прячется целиком: остаются
// ошибки и размышления. Решение принимается по шагу (stepQuiet), а не по
// вызову: рельса одна, и выпавший из неё вызов порвал бы её на части.
FeedRow {
    id: messageRow
    required property bool stepOk
    // Только удачные вызовы, без размышлений: такой шаг в «Плотной» сворачивается.
    required property bool stepQuiet
    required property var stepModel

    blockStart: false
    folded: ChatController.density === "compact" && stepQuiet

    StepList {
        id: steps
        anchors.left: parent.left
        anchors.right: parent.right
        model: messageRow.stepModel
        delegate: stepDelegate
    }

    Component {
        id: stepDelegate

        // Ступень лестницы: рельса слева, карточка и её вывод — во всю ширину,
        // как у одиночной строки инструмента. Рельса ложится в левое поле
        // карточки, поэтому ширина и отступы не меняются.
        Item {
            id: stepItem
            required property int index
            required property string kind
            required property string text
            required property var blocks
            required property bool pending
            required property string thinking
            required property int thinkingMs
            required property bool thinkingExpanded
            required property string toolName
            required property string toolSummary
            required property bool toolOk
            required property int toolMs
            required property string toolUndo
            required property string toolDiff
            required property bool toolExpanded
            required property var toolTargets
            required property int sourceRow

            readonly property bool isThinking: kind === "thinking"

            width: steps.width
            height: stepBody.height

            StepRail {
                id: stepRail
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: Theme.chatCardTextIndent
                // Ступени идут сверху вниз в порядке вызова (старые первыми).
                first: stepItem.index === 0
                last: stepItem.index === steps.count - 1
                // Пока результат не пришёл, узел ещё «идёт»; у размышлений
                // шина серая всегда — исхода у мыслей нет.
                railState: stepItem.isThinking ? 3 : stepItem.pending ? 0
                                                                      : (stepItem.toolOk ? 1 : 2)
                gap: steps.spacing
            }

            Column {
                id: stepBody
                anchors.left: parent.left
                anchors.right: parent.right

                ThinkingCard {
                    visible: stepItem.isThinking
                    anchors.left: parent.left
                    anchors.right: parent.right
                    // Ось у ступени общая — её держит StepRail.
                    rail: false
                    thinking: stepItem.thinking
                    msText: messageRow.host.formatMs(stepItem.thinkingMs)
                    expanded: stepItem.thinkingExpanded
                    pending: stepItem.pending
                    onToggled: ChatController.toggleThinking(stepItem.sourceRow)
                }

                ToolCallCard {
                    visible: !stepItem.isThinking
                    anchors.left: parent.left
                    anchors.right: parent.right
                    // Ось у ступени общая — её держит StepRail.
                    rail: false
                    name: stepItem.toolName
                    summary: stepItem.toolSummary
                    ok: stepItem.toolOk
                    // Вызов ещё идёт — значок инструмента горит акцентом, как
                    // лампа размышлений.
                    pending: stepItem.pending
                    // Формат длительности — один на всю ленту.
                    msText: messageRow.host.formatMs(stepItem.toolMs)
                    undo: stepItem.toolUndo
                    diff: stepItem.toolDiff
                    expanded: stepItem.toolExpanded
                    targets: stepItem.toolTargets
                    onToggled: ChatController.toggleTool(stepItem.sourceRow)
                    onDiffToggled: ChatController.toggleToolDiff(stepItem.sourceRow)
                    onReverted: ChatController.revertToolWrite(stepItem.sourceRow)
                    onAccepted: ChatController.acceptToolWrite(stepItem.sourceRow)
                    // Переход делает Main: у контроллера нет ни вкладок, ни
                    // редактора (см. EditorPane.gotoLine).
                    onGotoRequested: function (path, line) {
                        messageRow.host.gotoRequested(path, line)
                    }
                }

                FeedBody {
                    visible: !stepItem.isThinking
                    anchors.left: parent.left
                    anchors.right: parent.right
                    text: stepItem.text
                    blocks: stepItem.blocks
                    pending: stepItem.pending
                    isTool: true
                    toolExpanded: stepItem.toolExpanded
                    host: messageRow.host
                }
            }
        }
    }
}
