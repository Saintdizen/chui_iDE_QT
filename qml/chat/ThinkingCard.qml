pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Карточка размышлений шага: та же форма, что у карточки вызова (радиус,
// поля, шапка с лампой и временем, шеврон), только шина слева серая —
// мысли не вызов инструмента, исхода у них нет.
//
// Вёрстка ничего не знает ни о ленте, ни о ChatController: развёрнутость,
// время и текст приходят свойствами, решение уходит сигналом — поэтому
// карточку поднимает тест без модели и без сети.
Column {
    id: card

    property string thinking: ""
    property string msText: ""
    property bool expanded: false
    property bool pending: false
    // Своя шина нужна, только когда карточка стоит одна; в лестнице её
    // держит StepRail (см. FeedStepRow).
    property bool rail: true

    signal toggled()

    spacing: 6

    Rectangle {
        id: thinkingCard
        width: parent.width
        // Высота — как у карточки вызова: рядок шапки плюс поля сверху и
        // снизу. Одна формула на обе карточки, иначе ступени шага прыгают по
        // высоте.
        height: column.implicitHeight + 2 * Theme.chatCardPadding
        // Фон прозрачный: карточка живёт на полотне ленты, её держат серая
        // шина и подложка наведения — как у карточки вызова.
        color: "transparent"

        // Подложка наведения — под текстом карточки, а не под всей строкой:
        // от левого края она заезжала на шину и читалась кривой плашкой со
        // срезанным углом. Тот же отступ, что у текста шапки.
        Rectangle {
            objectName: "thinkingCardHover"
            anchors.fill: parent
            anchors.leftMargin: Theme.chatCardTextIndent
            radius: Theme.chatCardRadius
            color: headerMouse.containsMouse ? Theme.chatCardHover : "transparent"

            Behavior on color {
                ColorAnimation { duration: 120 }
            }
        }

        // Своя ось: серая шина и узел. В лестнице её рисует StepRail.
        StepRail {
            visible: card.rail
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.leftMargin: 1
            anchors.topMargin: 5
            anchors.bottomMargin: 5
            width: Theme.chatRailWidth
            first: true
            last: true
            // Мысли: серая шина, а не цвет исхода вызова.
            railState: 3
        }

        // Хитбокс — по шапке без левой рельсы: там шина шага, и клик по ней
        // карточку не разворачивает. Тело мыслей под хитбокс не попадает:
        // по нему тянут выделение текста.
        MouseArea {
            id: headerMouse
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.leftMargin: Theme.chatCardTextIndent
            anchors.rightMargin: Theme.chatCardPadding
            anchors.topMargin: Theme.chatCardPadding
            height: headerRow.implicitHeight
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: card.toggled()
        }

        ColumnLayout {
            id: column
            // Столбец выше хитбокса карточки, как у карточки вызова.
            z: 1
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.leftMargin: Theme.chatCardTextIndent
            anchors.rightMargin: Theme.chatCardPadding
            anchors.topMargin: Theme.chatCardPadding
            spacing: 2

            // Шапка: [лампа] [Размышления] [время] [шеврон]. Рядок тот же, что
            // у шапки карточки вызова: значок 12, кегль меты, зазоры 6,
            // шеврон 10 у правого края — карточки шага совпадают по метрике.
            RowLayout {
                id: headerRow
                Layout.fillWidth: true
                spacing: 6

                PillIcon {
                    kind: "bulb"
                    Layout.preferredWidth: 12
                    Layout.preferredHeight: 12
                    tint: card.pending ? Theme.accent : Theme.textTertiary
                }

                Label {
                    text: qsTr("Размышления")
                    color: Theme.textSecondary
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.chatMetaFontSize
                }

                Label {
                    visible: card.msText.length > 0
                    text: card.msText
                    color: Theme.textTertiary
                    font.family: Theme.monoFont
                    font.pixelSize: 10
                    font.letterSpacing: Theme.chatMetaLetterSpacing
                }

                Item { Layout.fillWidth: true }

                Chevron {
                    Layout.preferredWidth: 10
                    Layout.preferredHeight: 10
                    expanded: card.expanded
                    duration: 150
                    color: headerMouse.containsMouse ? Theme.accent : Theme.textTertiary
                }
            }

            // Тело: сами мысли. Свёрнуто — не занимает места, развёрнуто —
            // идёт под шапкой тем же отступом, что и текст ответа.
            Label {
                Layout.fillWidth: true
                Layout.topMargin: 2
                visible: card.expanded
                text: card.thinking
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: Theme.textTertiary
                font.family: Theme.uiFont
                font.pixelSize: 12
                font.italic: true
                lineHeight: 1.25
            }
        }
    }
}
