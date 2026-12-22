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
// Группа вызовов (TASKS.md, P6): подряд идущие вызовы шага можно свернуть в
// одну сводку (GroupCallCard) — «сколько вызовов, все ли удались, сколько
// времени». Размышления в группу не входят: это отдельный раздел шага, у них
// своя ступень и в свёрнутом виде.
//
// В «Плотной» вёрстке шаг из одних удачных вызовов сворачивается целиком
// (folded) — ступени не рисуются вовсе.
FeedRow {
    id: messageRow

    // Роли строки ленты (ChatFeedModel): прокси-модель ступеней шага и
    // признак «в шаге одни удачные вызовы» (по нему «Плотная» вёрстка сворачивает
    // шаг целиком). Объявлены явно — неявный контекст модели читать неоткуда:
    // список ленты теперь HTML-страница (qml/chat/ChatWebFeed.qml), а этот
    // делегат остался жить только в тестах частей (tests/ChatUiTests.cpp).
    required property var stepModel
    required property bool stepQuiet

    // Шаг сворачивается только в «Плотной» вёрстке и только если все вызовы
    // удались: у ошибки и у размышлений своя ступень, её прятать нельзя.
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
            // Группа вызовов этой ступени (ChatFeedModel): у одиночного
            // вызова и у размышлений groupSize = 0.
            required property int groupSize
            required property int groupKey
            required property bool groupFirst
            required property bool groupExpanded
            required property bool groupOk
            required property int groupMs
            required property bool groupPending

            readonly property bool isThinking: kind === "thinking"
            // Ступень в группе: карточки прячутся у всех, кроме первой —
            // она рисует сводку и раскрывает остальные.
            readonly property bool grouped: groupSize > 1 && !isThinking
            readonly property bool groupHead: grouped && groupFirst
            readonly property bool showCard: !isThinking && (!grouped || groupExpanded)
            // Свёрнутая группа показывает исход всей пачки, раскрытая —
            // исход своей ступени: шину красит то, что видно в этот момент.
            readonly property int railOutcome: isThinking ? 3
                                                          : groupHead && !groupExpanded
                                                            ? (groupPending ? 0 : (groupOk ? 1 : 2))
                                                            : (pending ? 0 : (toolOk ? 1 : 2))

            // Невидимая ступень в Column места не занимает: свёрнутая группа
            // оставляет от себя одну строку-сводку.
            visible: !grouped || groupFirst || groupExpanded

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
                // Последняя видимая ступень: у свёрнутой группы ею становится
                // её сводка, если группа закрывает хвост шага.
                last: stepItem.index === steps.count - 1
                      || (stepItem.groupHead && !stepItem.groupExpanded
                          && stepItem.index + stepItem.groupSize - 1 === steps.count - 1)
                // Пока результат не пришёл, узел ещё «идёт»; у мыслей шина
                // серая — исхода у них нет.
                railState: stepItem.railOutcome
            }

            Column {
                id: stepBody
                anchors.left: parent.left
                anchors.right: parent.right

                // Сводка группы: одна строка вместо всех её карточек. Видна
                // и раскрытой — ею же группа сворачивается обратно.
                GroupCallCard {
                    visible: stepItem.groupHead
                    anchors.left: parent.left
                    anchors.right: parent.right
                    // Ось у ступени общая — её держит StepRail.
                    rail: false
                    count: stepItem.groupSize
                    msText: messageRow.host.formatMs(stepItem.groupMs)
                    ok: stepItem.groupOk
                    pending: stepItem.groupPending
                    expanded: stepItem.groupExpanded
                    onToggled: ChatController.toggleGroup(stepItem.groupKey)
                }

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
                    visible: stepItem.showCard
                    anchors.left: parent.left
                    anchors.right: parent.right
                    // Ось у ступени общая — её держит StepRail.
                    rail: false
                    name: stepItem.toolName
                    summary: stepItem.toolSummary
                    msText: messageRow.host.formatMs(stepItem.toolMs)
                    ok: stepItem.toolOk
                    pending: stepItem.pending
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
                    // Вывод вызова прячется вместе с его карточкой: в
                    // свёрнутой группе видна одна сводка.
                    visible: stepItem.showCard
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
