pragma ComponentBehavior: Bound

import QtQuick
import ChuiIde

// Вопрос агента пользователю (ask_user) и подтверждение вызова: карточка с
// вариантами и полем своего ответа. Текст рисует сама карточка, блоками
// markdown он не дублируется.
FeedRow {
    id: messageRow
    required property string text
    required property var promptOptions
    required property bool promptAnswered
    required property string promptAnswer
    required property string promptCountdown
    required property bool promptApproval

    blockStart: true

    PromptCard {
        anchors.left: parent.left
        anchors.right: parent.right
        question: messageRow.text
        options: messageRow.promptOptions
        answered: messageRow.promptAnswered
        answer: messageRow.promptAnswer
        countdown: messageRow.promptCountdown
        // Та же карточка служит подтверждением вызова: меняется только
        // шапка (см. startApproval).
        kindText: messageRow.promptApproval
                  ? "подтверждение вызова" : "вопрос агента"
        onChosen: function (text) {
            ChatController.answerPrompt(messageRow.sourceRow, text)
        }
        onSkipped: ChatController.answerPrompt(messageRow.sourceRow, "")
    }
}
