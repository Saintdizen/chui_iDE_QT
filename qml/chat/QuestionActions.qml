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
//
// Кнопки — пилюли, как действия под ответом (FeedActionButton в ChatPanel):
// у мелких действий ленты одна форма. Фон только на наведении — в пузыре
// вопроса подложка была бы вторым фоном, а не подсказкой «сюда можно».
Row {
    id: actions

    signal edited()
    signal retried()

    spacing: 2
    // Скрытая строка не держит высоту: у реплики пользователя она есть всегда,
    // у остальных — нет, и Column делегата не должен оставлять пустое место.
    height: visible ? implicitHeight : 0

    Rectangle {
        implicitWidth: editLabel.implicitWidth + 16
        implicitHeight: 22
        radius: Theme.radiusLarge
        color: editQuestionMouse.containsMouse ? Theme.chatActionFill : "transparent"

        Label {
            id: editLabel
            objectName: "questionEdit"
            anchors.centerIn: parent
            text: "править"
            color: editQuestionMouse.containsMouse ? Theme.text : Theme.textTertiary
            font.family: Theme.uiFont
            font.pixelSize: 10

            Behavior on color {
                ColorAnimation { duration: 120 }
            }
        }

        MouseArea {
            id: editQuestionMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: actions.edited()
        }
    }

    Rectangle {
        implicitWidth: retryLabel.implicitWidth + 16
        implicitHeight: 22
        radius: Theme.radiusLarge
        color: retryQuestionMouse.containsMouse ? Theme.chatActionFill : "transparent"

        Label {
            id: retryLabel
            objectName: "questionRetry"
            anchors.centerIn: parent
            text: "ещё раз"
            color: retryQuestionMouse.containsMouse ? Theme.text : Theme.textTertiary
            font.family: Theme.uiFont
            font.pixelSize: 10

            Behavior on color {
                ColorAnimation { duration: 120 }
            }
        }

        MouseArea {
            id: retryQuestionMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: actions.retried()
        }
    }
}
