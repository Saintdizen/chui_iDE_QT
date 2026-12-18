pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// Кнопка под ответом — тот же кружок 22×22, что в строке вопроса: своя
// подложка, на наведении заливается сильнее. Общей пилюли у ряда нет,
// поэтому кнопки не спорят с текстом ответа.
//
// Две формы одной кнопки: с подписью (label) и со значком (icon — вид
// PillIcon: copy / check / retry / edit). У значка подпись остаётся в дереве
// невидимой: драйвер окна и тесты читают её text по objectName (labelName),
// а не у прямоугольника.
//
// Вынесена из ChatPanel вместе с разделением строк ленты по видам
// (Feed*Row.qml): inline-компонент виден только своему файлу.
Rectangle {
    id: actionButton
    property string label: ""
    property string labelName: ""
    // Вид значка PillIcon: "copy", "check", "edit". Пусто — кнопка с
    // подписью.
    property string icon: ""
    // Подсказка при наведении: у кнопки-значка нет видимой подписи, и без
    // неё не понять, что нажмёшь.
    property string hint: ""
    // Хвост справа от значка: у «перейти» это «файл:строка». Пока он есть,
    // кнопка — пилюля «значок + подпись», а не кружок 22×22.
    property string cap: ""
    // objectName хвоста: по нему его находят драйвер окна и тесты.
    property string capName: ""
    signal clicked()

    readonly property bool iconic: icon.length > 0
    readonly property bool hasCap: cap.length > 0
    readonly property int capGap: 4
    readonly property int capIcon: 12

    implicitWidth: hasCap
                   ? capIcon + capGap + capLabel.implicitWidth + 16
                   : iconic ? 22 : actionLabel.implicitWidth + 16
    implicitHeight: 22
    radius: height / 2
    color: actionMouse.containsMouse ? Theme.chatActionFill : Theme.chatChipFill

    PillIcon {
        anchors.centerIn: parent
        width: 12
        height: 12
        visible: actionButton.iconic && !actionButton.hasCap
        kind: actionButton.icon
        tint: actionMouse.containsMouse ? Theme.text : Theme.textSecondary

        Behavior on tint {
            ColorAnimation { duration: 120 }
        }
    }

    Label {
        id: actionLabel
        objectName: actionButton.labelName
        anchors.centerIn: parent
        text: actionButton.label
        // Значок подписи не показывает, но она остаётся в дереве: по ней
        // кнопку находят драйвер и тесты.
        opacity: actionButton.iconic || actionButton.hasCap ? 0 : 1
        color: actionMouse.containsMouse ? Theme.text : Theme.textSecondary
        font.family: Theme.monoFont
        font.pixelSize: Theme.chatMetaFontSize
        font.letterSpacing: Theme.chatMetaLetterSpacing

        Behavior on color {
            ColorAnimation { duration: 120 }
        }
    }

    // Пилюля с хвостом: значок и подпись рядом, обе центруются вместе.
    Row {
        anchors.centerIn: parent
        visible: actionButton.hasCap
        spacing: actionButton.capGap

        PillIcon {
            anchors.verticalCenter: parent.verticalCenter
            width: actionButton.capIcon
            height: actionButton.capIcon
            visible: actionButton.iconic
            kind: actionButton.icon
            tint: actionMouse.containsMouse ? Theme.text : Theme.textSecondary

            Behavior on tint {
                ColorAnimation { duration: 120 }
            }
        }

        Label {
            id: capLabel
            objectName: actionButton.capName
            anchors.verticalCenter: parent.verticalCenter
            text: actionButton.cap
            // Хвост режется, а не растягивает шапку: ширину задаёт кнопка.
            width: Math.min(implicitWidth,
                            Math.max(0, actionButton.width - 16
                                     - (actionButton.iconic
                                        ? actionButton.capIcon + actionButton.capGap : 0)))
            elide: Text.ElideRight
            color: actionMouse.containsMouse ? Theme.text : Theme.textSecondary
            font.family: Theme.monoFont
            font.pixelSize: Theme.chatMetaFontSize
            font.letterSpacing: Theme.chatMetaLetterSpacing

            Behavior on color {
                ColorAnimation { duration: 120 }
            }
        }
    }

    ToolTip.visible: actionMouse.containsMouse && actionButton.hint.length > 0
    ToolTip.text: actionButton.hint
    ToolTip.delay: 600

    MouseArea {
        id: actionMouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: actionButton.clicked()
    }
}
