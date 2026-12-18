pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Цена шага агентского хода — служебная строка: одна серая строка, без
// пузыря и без markdown. Владелец формата — C++ (ChatUsage::formatStep),
// QML только выводит строку.
//
// По бокам — тонкие черты, гаснущие к краям: строка читается как табло
// пульта, а не как ещё одна карточка.
FeedRow {
    id: messageRow
    required property string text

    folded: ChatController.density === "compact"

    // Волосок черты не короче этого: на длинной подписи черты схлопывались
    // бы в точки, и строка перестала бы читаться как табло.
    readonly property int hairMin: 12

    RowLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 10

        Rectangle {
            Layout.fillWidth: true
            Layout.minimumWidth: messageRow.hairMin
            Layout.preferredHeight: 1
            Layout.alignment: Qt.AlignVCenter
            color: Theme.chatDivider
        }

        Rectangle {
            id: usageChip
            Layout.alignment: Qt.AlignVCenter
            radius: height / 2
            color: Theme.chatChipFill
            // Обводки нет: чип держится одной заливкой, как остальные
            // элементы ленты.
            border.width: 0
            implicitHeight: chipRow.implicitHeight + 8
            // Чип не шире ленты: подпись шага бывает длиннее узкой панели, и
            // раньше чип распирал строку — текст уезжал за кромку вместе с
            // чертами по бокам.
            implicitWidth: Math.min(chipRow.implicitWidth + 20,
                                    Math.max(0, messageRow.width - 2 * (messageRow.hairMin + 10)))

            RowLayout {
                id: chipRow
                anchors.centerIn: parent
                // Уже своего текста — значит подпись обрезается многоточием
                // (см. elide у usageText), а не вылезает за чип.
                width: Math.min(implicitWidth, usageChip.width - 20)
                spacing: 6

                // Светодиод шага: он завершён, а не в работе.
                Rectangle {
                    Layout.alignment: Qt.AlignVCenter
                    implicitWidth: 5
                    implicitHeight: 5
                    radius: 2.5
                    color: Theme.chatLedOk
                }

                Label {
                    objectName: "usageText"
                    Layout.fillWidth: true
                    text: messageRow.text
                    elide: Text.ElideRight
                    color: Theme.textSecondary
                    font.family: Theme.monoFont
                    font.pixelSize: Theme.chatMetaFontSize
                    font.letterSpacing: Theme.chatMetaLetterSpacing
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.minimumWidth: messageRow.hairMin
            Layout.preferredHeight: 1
            Layout.alignment: Qt.AlignVCenter
            color: Theme.chatDivider
        }
    }
}
