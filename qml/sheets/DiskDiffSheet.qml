pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// «Вкладка и диск»: чем буфер отличается от файла на диске, и «Вернуть как на
// диске».
//
// Сравнение и строки — в DiskDiffModel (src/app), сам дифф — в LineDiff
// (src/document): в разметке не остаётся ни разбора, ни чтения файла. Здесь
// только колонки номеров (диск и вкладка), знак и текст — по двум номерам
// видно, что с чем сопоставлено, а не «где-то правили».
//
// Возврат — необратимый (undo сбрасывается вместе с кареткой), поэтому кнопка
// красная и только тогда, когда есть что возвращать.
AppDialog {
    id: sheet
    objectName: "diskDiffSheet"

    title: qsTr("Вкладка и диск")
    acceptText: qsTr("Закрыть")
    showCancel: false
    implicitWidth: 780
    implicitHeight: 540

    property var model: null
    signal revertRequested()

    // Заливки строк: те же цвета, что у git-пометок темы, но с альфой —
    // сплошная плашка мешала бы читать код.
    readonly property color addedFill: Qt.rgba(Theme.green.r, Theme.green.g, Theme.green.b, 0.13)
    readonly property color removedFill: Qt.rgba(Theme.red.r, Theme.red.g, Theme.red.b, 0.13)
    readonly property bool hasDiff: sheet.model !== null && sheet.model.count > 0

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        // Путь — моноширинным и с обрезкой по середине: имя файла и проект
        // остаются видны, а длинный путь не растягивает окно.
        Label {
            objectName: "diskDiffPath"
            Layout.fillWidth: true
            text: sheet.model && sheet.model.path.length > 0 ? sheet.model.path
                                                             : qsTr("вкладки нет")
            color: Theme.text
            font.family: Theme.monoFont
            font.pixelSize: 11
            elide: Text.ElideMiddle
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            // Числа: по ним видно объём правки, не листая дифф.
            Label {
                objectName: "diskDiffCounts"
                visible: sheet.hasDiff
                text: sheet.hasDiff
                      ? qsTr("+%1 −%2 · участков %3").arg(sheet.model.added)
                        .arg(sheet.model.removed).arg(sheet.model.hunks)
                      : ""
                color: Theme.textSecondary
                font.family: Theme.monoFont
                font.pixelSize: 11
            }

            Label {
                objectName: "diskDiffNote"
                Layout.fillWidth: true
                text: sheet.model ? sheet.model.note : ""
                color: Theme.textTertiary
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }
        }

        // Строки диффа: readonly-список, а не правка. Длинные строки переносятся
        // (код в диффе нужен целиком), поэтому высота делегата — по тексту.
        Rectangle {
            objectName: "diskDiffPane"
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: Theme.radius
            color: Theme.codeBlockBackground
            border.width: 1
            border.color: Theme.border
            clip: true

            AppListView {
                id: diffList
                objectName: "diskDiffList"
                anchors.fill: parent
                anchors.margins: 6
                model: sheet.model
                clip: true
                spacing: 1
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: AppScrollBar { }

                delegate: Rectangle {
                    id: diffRow
                    required property string kind
                    required property string text
                    required property int oldLine
                    required property int newLine

                    readonly property bool changed: diffRow.kind === "added"
                                                    || diffRow.kind === "removed"

                    width: diffList.width
                    height: content.implicitHeight + 2
                    radius: 2
                    color: diffRow.kind === "added" ? sheet.addedFill
                                                    : diffRow.kind === "removed" ? sheet.removedFill
                                                                                 : "transparent"

                    RowLayout {
                        id: content
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: 4
                        anchors.rightMargin: 4
                        spacing: 8

                        // Номер на диске: «-» на этой стороне есть, «+» — нет.
                        Label {
                            objectName: "diskDiffOldLine"
                            Layout.preferredWidth: 40
                            horizontalAlignment: Text.AlignRight
                            text: diffRow.oldLine > 0 ? String(diffRow.oldLine) : ""
                            color: Theme.textTertiary
                            font.family: Theme.monoFont
                            font.pixelSize: 11
                        }
                        // Номер во вкладке.
                        Label {
                            objectName: "diskDiffNewLine"
                            Layout.preferredWidth: 40
                            horizontalAlignment: Text.AlignRight
                            text: diffRow.newLine > 0 ? String(diffRow.newLine) : ""
                            color: Theme.textTertiary
                            font.family: Theme.monoFont
                            font.pixelSize: 11
                        }
                        // Знак: «-» на диске, «+» во вкладке.
                        Label {
                            objectName: "diskDiffSign"
                            Layout.preferredWidth: 10
                            text: diffRow.kind === "added" ? "+"
                                                           : diffRow.kind === "removed" ? "−" : ""
                            color: diffRow.kind === "added" ? Theme.green
                                                            : diffRow.kind === "removed" ? Theme.red
                                                                                         : Theme.textTertiary
                            font.family: Theme.monoFont
                            font.pixelSize: 11
                            font.variableAxes: diffRow.changed ? Theme.boldAxes : Theme.textAxes
                        }
                        Label {
                            objectName: "diskDiffText"
                            Layout.fillWidth: true
                            text: diffRow.text
                            color: diffRow.kind === "hunk" ? Theme.accent
                                                           : diffRow.kind === "note" ? Theme.textTertiary
                                                                                     : Theme.text
                            font.family: Theme.monoFont
                            font.pixelSize: 11
                            font.variableAxes: diffRow.kind === "hunk" ? Theme.boldAxes : Theme.textAxes
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                        }
                    }
                }
            }

            // Пустой список — не пустота: подпись говорит, почему сравнивать
            // нечего («файла нет», «одно и то же»).
            Label {
                objectName: "diskDiffEmpty"
                anchors.centerIn: parent
                anchors.margins: 16
                width: Math.min(implicitWidth, parent.width - 32)
                visible: !sheet.hasDiff
                text: sheet.model ? sheet.model.note : ""
                color: Theme.textTertiary
                font.pixelSize: 12
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Label {
                Layout.fillWidth: true
                text: qsTr("возврат перечитывает файл: правки вкладки пропадут, undo начнётся заново")
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.Wrap
            }

            AppButton {
                objectName: "diskDiffRevert"
                text: qsTr("Вернуть как на диске")
                danger: true
                enabled: sheet.model !== null && sheet.model.canRevert
                onClicked: sheet.revertRequested()
            }
        }
    }
}
