pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// Строка действий у своего вопроса в ленте: «править» и «ещё раз».
//
// Строка вопроса — точка отката хода, поэтому кнопки есть у любого вопроса
// (TASKS.md: «ещё раз» не должен плодить вторую пару «вопрос-ответ» в ленте).
// Как и ToolCallCard, строка ничего не знает о модели: номер строки ленты
// знает делегат, а щелчок уходит сигналом.
Row {
    id: actions

    signal edited()
    signal retried()

    spacing: 10
    // Скрытая строка не держит высоту: у реплики пользователя она есть всегда,
    // у остальных — нет, и Column делегата не должен оставлять пустое место.
    height: visible ? implicitHeight : 0

    Label {
        objectName: "questionEdit"
        text: "править"
        color: editQuestionMouse.containsMouse ? Theme.accent : Theme.textTertiary
        font.family: Theme.uiFont
        font.pixelSize: 10

        MouseArea {
            id: editQuestionMouse
            anchors.fill: parent
            anchors.margins: -3
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: actions.edited()
        }
    }

    Label {
        objectName: "questionRetry"
        text: "ещё раз"
        color: retryQuestionMouse.containsMouse ? Theme.accent : Theme.textTertiary
        font.family: Theme.uiFont
        font.pixelSize: 10

        MouseArea {
            id: retryQuestionMouse
            anchors.fill: parent
            anchors.margins: -3
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: actions.retried()
        }
    }
}
