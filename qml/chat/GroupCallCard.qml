pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Карточка-сводка группы вызовов шага (TASKS.md, P6): вместо трёх карточек
// подряд — одна строка «сколько вызовов, все ли удались, сколько времени».
// Раскрытая группа показывает под сводкой свои карточки — их рисует лестница
// шага (FeedStepRow); сама сводка только переключает.
//
// Вёрстка ничего не знает ни о ленте, ни о ChatController: число вызовов,
// время, исход и раскрытость приходят свойствами, решение — сигналом.
Column {
    id: card

    // Сколько вызовов в группе (меньше двух сводку не показывают).
    property int count: 0
    // Суммарное время вызовов строкой (ChatPanel::formatMs), карточка его не
    // пересчитывает.
    property string msText: ""
    property bool ok: true
    property bool pending: false
    property bool expanded: false
    // Своя шина нужна, только когда карточка стоит одна; в лестнице её
    // держит StepRail (см. FeedStepRow).
    property bool rail: true

    signal toggled()

    spacing: 6

    Rectangle {
        id: groupCard
        width: parent.width
        // Высота — как у карточки вызова: рядок шапки плюс поля сверху и
        // снизу. Одна формула на все карточки шага, иначе ступени прыгают.
        height: column.implicitHeight + 2 * Theme.chatCardPadding
        color: "transparent"

        // Подложка наведения — под текстом карточки, а не под всей строкой.
        Rectangle {
            objectName: "groupCardHover"
            anchors.fill: parent
            anchors.leftMargin: Theme.chatCardTextIndent
            radius: Theme.chatCardRadius
            color: headerMouse.containsMouse ? Theme.chatCardHover : "transparent"

            Behavior on color {
                ColorAnimation { duration: 120 }
            }
        }

        // Своя ось: шина и узел цвета исхода. В лестнице её рисует StepRail.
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
            railState: card.pending ? 0 : (card.ok ? 1 : 2)
        }

        // Хитбокс — по шапке без левой рельсы: там шина шага.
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
            z: 1
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.leftMargin: Theme.chatCardTextIndent
            anchors.rightMargin: Theme.chatCardPadding
            anchors.topMargin: Theme.chatCardPadding
            spacing: 2

            // Шапка: [шеврон] [сколько вызовов] [время]. Рядок тот же, что у
            // шапки карточки вызова: зазоры 6, кегль меты, шеврон 10.
            RowLayout {
                id: headerRow
                Layout.fillWidth: true
                spacing: 6

                Chevron {
                    Layout.preferredWidth: 10
                    Layout.preferredHeight: 10
                    expanded: card.expanded
                    color: headerMouse.containsMouse ? Theme.accent : Theme.textTertiary
                }

                Label {
                    objectName: "groupCardTitle"
                    text: card.countText(card.count)
                    color: Theme.textSecondary
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.chatMetaFontSize
                }

                Label {
                    objectName: "groupCardDuration"
                    visible: card.msText.length > 0
                    text: card.msText
                    color: Theme.textTertiary
                    font.family: Theme.monoFont
                    font.pixelSize: 10
                    font.letterSpacing: Theme.chatMetaLetterSpacing
                }

                Item { Layout.fillWidth: true }

                // Исход группы: зелёная точка — все вызовы удались, красная —
                // хоть один с ошибкой, жёлтая — ещё идёт.
                Rectangle {
                    Layout.preferredWidth: 6
                    Layout.preferredHeight: 6
                    radius: 3
                    color: card.pending ? Theme.chatLedRun
                                        : (card.ok ? Theme.chatLedOk : Theme.chatLedFail)
                }
            }
        }
    }

    // Русское склонение: 1 вызов, 2 вызова, 5 вызовов.
    function countText(n) {
        const tens = Math.floor(n / 10) % 10;
        const ones = n % 10;
        let word = "вызовов";
        if (tens !== 1) {
            if (ones === 1)
                word = "вызов";
            else if (ones >= 2 && ones <= 4)
                word = "вызова";
        }
        return n + " " + word;
    }
}
