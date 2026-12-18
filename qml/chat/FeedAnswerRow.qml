pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Ответ модели: плоское полотно во всю ширину ленты, тело с markdown и
// пилюля действий под ответом (кнопки — значки, подпись остаётся только у
// «продолжить»).
//
// Размышления шага живут не здесь, а своей строкой ленты (kind "thinking") и
// своей ступенью лестницы (см. FeedStepRow и ThinkingCard): они приходят
// раньше ответа и остаются в ленте всегда.
FeedRow {
    id: messageRow
    required property string text
    required property var blocks
    required property bool pending
    required property bool truncated

    // Пустая заглушка (ответ ещё не начал приходить, а «думает…» больше нет)
    // места в ленте не занимает: иначе над композером висела бы пустота.
    folded: text.length === 0 && blocks.length === 0

    FeedBody {
        text: messageRow.text
        blocks: messageRow.blocks
        pending: messageRow.pending
        host: messageRow.host
    }

    // Действия у самого ответа: абзацы рисуются Label с RichText и мышью не
    // выделяются, поэтому копируем ответ целиком (TASKS.md, «Чат»).
    // «Продолжить» — только у строки, оборванной по потолку ответа.
    // Кнопки под ответом — те же кружки 22×22, что в строке вопроса, и так
    // же без общей подложки: своя заливка у каждой.
    Loader {
        active: messageRow.text.length > 0
        sourceComponent: Component {
            Row {
                id: answerRow
                objectName: "answerActions"
                spacing: 2

                FeedActionButton {
                    labelName: "answerCopy"
                    label: answerCopyTimer.running ? "скопировано" : "копировать"
                    // Значок вместо подписи: «скопировано» — та же кнопка
                    // с галочкой.
                    icon: answerCopyTimer.running ? "check" : "copy"
                    onClicked: {
                        if (messageRow.host)
                            messageRow.host.copyToClipboard(messageRow.text)
                        answerCopyTimer.restart()
                    }
                }

                Timer {
                    id: answerCopyTimer
                    interval: 1200
                }

                FeedActionButton {
                    labelName: "answerContinue"
                    visible: messageRow.truncated
                    label: "продолжить"
                    onClicked: ChatController.continueAnswer(messageRow.sourceRow)
                }
            }
        }
    }
}
