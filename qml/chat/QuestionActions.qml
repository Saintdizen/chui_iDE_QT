pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// Строка действий у своего вопроса в ленте: «копировать», «править» и «ещё раз».
//
// Строка вопроса — точка отката хода, поэтому кнопки есть у любого вопроса
// (TASKS.md: «ещё раз» не должен плодить вторую пару «вопрос-ответ» в ленте).
// Как и ToolCallCard, строка ничего не знает о модели: номер строки ленты
// знает делегат, а щелчок уходит сигналом.
//
// Все три кнопки — иконки (лист, карандаш, круговая стрелка): слов у строки
// вопроса и без того много, а значки читаются с одного взгляда. Подписи у
// всех трёх кнопок остались (Label с objectName): по ним кнопку находит
// драйвер окна, поэтому у иконок Label прозрачный, но живой —
// геометрию и текст он держит.
//
// Обводки нет: пилюля видна подложкой, а на наведении заливается сильнее.
Row {
    id: actions

    signal edited()
    signal retried()
    signal copied()

    spacing: 2
    // Скрытая строка не держит высоту: у реплики пользователя она есть всегда,
    // у остальных — нет, и Column делегата не должен оставлять пустое место.
    height: visible ? implicitHeight : 0

    // «Копировать» — иконка: слов у строки вопроса и без того много. Щелчок
    // уходит сигналом (буфер знает панель), а на 1200 мс значок меняется на
    // галочку — иначе нажатие выглядит как несработавшее.
    Rectangle {
        implicitWidth: 22
        implicitHeight: 22
        radius: height / 2
        color: copyQuestionMouse.containsMouse ? Theme.chatActionFill : Theme.chatChipFill

        PillIcon {
            anchors.centerIn: parent
            width: 12
            height: 12
            kind: copyTimer.running ? "check" : "copy"
            tint: copyTimer.running || copyQuestionMouse.containsMouse ? Theme.text
                                                                       : Theme.textSecondary
        }

        // Подпись — для драйвера и тестов: щелчок по её центру попадает в
        // MouseArea под иконкой.
        Label {
            id: copyLabel
            objectName: "questionCopy"
            anchors.centerIn: parent
            text: "копировать"
            opacity: 0
            font.family: Theme.monoFont
            font.pixelSize: Theme.chatMetaFontSize
            font.letterSpacing: Theme.chatMetaLetterSpacing
        }

        Timer {
            id: copyTimer
            interval: 1200
        }

        MouseArea {
            id: copyQuestionMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                copyTimer.restart()
                actions.copied()
            }
        }
    }

    // «Править» — карандаш: та же круглая кнопка 22×22, что у соседей, иначе
    // ряд разной высоты и «править» вылезало бы из ритма строки.
    Rectangle {
        implicitWidth: 22
        implicitHeight: 22
        radius: height / 2
        color: editQuestionMouse.containsMouse ? Theme.chatActionFill : Theme.chatChipFill

        PillIcon {
            anchors.centerIn: parent
            width: 12
            height: 12
            kind: "edit"
            tint: editQuestionMouse.containsMouse ? Theme.text : Theme.textSecondary
        }

        // Подпись — для драйвера и тестов: щелчок по её центру попадает в
        // MouseArea под иконкой.
        Label {
            id: editLabel
            objectName: "questionEdit"
            anchors.centerIn: parent
            text: "править"
            opacity: 0
            font.family: Theme.monoFont
            font.pixelSize: Theme.chatMetaFontSize
            font.letterSpacing: Theme.chatMetaLetterSpacing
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
        // Квадратная пилюля под иконку: у подписи полей нет, у значка — поля
        // по 5 px с боков, иначе стрелка липла бы к скруглению.
        implicitWidth: 22
        implicitHeight: 22
        radius: height / 2
        color: retryQuestionMouse.containsMouse ? Theme.chatActionFill : Theme.chatChipFill

        PillIcon {
            anchors.centerIn: parent
            width: 12
            height: 12
            kind: "retry"
            tint: retryQuestionMouse.containsMouse ? Theme.text : Theme.textSecondary
        }

        // Подпись — для драйвера и тестов: щелчок по её центру попадает в
        // MouseArea под иконкой.
        Label {
            id: retryLabel
            objectName: "questionRetry"
            anchors.centerIn: parent
            text: "ещё раз"
            opacity: 0
            font.family: Theme.monoFont
            font.pixelSize: Theme.chatMetaFontSize
            font.letterSpacing: Theme.chatMetaLetterSpacing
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
