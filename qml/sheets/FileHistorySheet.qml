pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// «История файла» (Local History): версии активного файла по времени и чем
// выбранная версия отличается от того, что лежит на диске. Восстановление
// возвращает файл к выбранной версии.
//
// Слои — те же снимки FileHistory, что у отката правок агента (один механизм):
// слева список версий с временем и происхождением («сохранение» или «правка
// агента»), справа дифф выбранной версии против диска. «−» — строки выбранной
// версии, «+» — файл сейчас: восстановление заменяет «+» на «−».
//
// Восстановление само по себе обратимо: текущее состояние перед записью уходит
// в историю, поэтому кнопка не красная — она ничего не теряет.
AppDialog {
    id: sheet
    objectName: "fileHistorySheet"

    title: qsTr("История файла")
    acceptText: qsTr("Закрыть")
    showCancel: false
    implicitWidth: 900
    implicitHeight: 560

    property var model: null
    signal restoreRequested()

    readonly property color addedFill: Qt.rgba(Theme.green.r, Theme.green.g, Theme.green.b, 0.13)
    readonly property color removedFill: Qt.rgba(Theme.red.r, Theme.red.g, Theme.red.b, 0.13)
    readonly property bool hasDiff: sheet.model !== null && sheet.model.count > 0
    readonly property bool hasVersions: sheet.model !== null && sheet.model.versions.length > 0

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        // Путь от корня проекта — моноширинным и с обрезкой по середине: имя
        // файла и проект остаются видны.
        Label {
            objectName: "historyPath"
            Layout.fillWidth: true
            text: sheet.model && sheet.model.relativePath.length > 0
                  ? sheet.model.relativePath
                  : (sheet.model && sheet.model.path.length > 0
                     ? sheet.model.path : qsTr("вкладки нет"))
            color: Theme.text
            font.family: Theme.monoFont
            font.pixelSize: 11
            elide: Text.ElideMiddle
        }

        // Сказано вслух: снимок делает не всё подряд. Правки из run_command и
        // из терминала (форматтеры, генераторы, git checkout) в историю не
        // попадают — их возвращает только сам инструмент.
        Label {
            Layout.fillWidth: true
            text: qsTr("Снимки делает агент (запись файла) и сохранение из редактора. "
                       + "Правки из run_command и из терминала в историю не попадают.")
            color: Theme.textTertiary
            font.pixelSize: 10
            wrapMode: Text.WordWrap
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 10

            // Версии от новых к старым: время, откуда слой и его размер.
            Rectangle {
                objectName: "historyVersionsPane"
                Layout.preferredWidth: 250
                Layout.fillHeight: true
                radius: Theme.radius
                color: Theme.panel
                border.width: 1
                border.color: Theme.border
                clip: true

                AppListView {
                    id: versionList
                    objectName: "historyVersionList"
                    anchors.fill: parent
                    anchors.margins: 6
                    model: sheet.model ? sheet.model.versions : []
                    clip: true
                    spacing: 2
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: AppScrollBar { }

                    delegate: Rectangle {
                        id: versionRow
                        objectName: "historyVersionRow"
                        required property var modelData
                        required property int index

                        width: versionList.width
                        height: 46
                        radius: Theme.radius
                        color: versionRow.modelData.selected ? Theme.control
                                                             : rowHover.hovered ? Theme.hover
                                                                                : "transparent"

                        ColumnLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            spacing: 1

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6

                                Label {
                                    objectName: "historyVersionTime"
                                    Layout.fillWidth: true
                                    text: versionRow.modelData.label
                                    color: Theme.text
                                    font.pixelSize: Theme.fontSize - 1
                                    elide: Text.ElideRight
                                }

                                Label {
                                    objectName: "historyVersionSize"
                                    text: versionRow.modelData.sizeLabel
                                    color: Theme.textTertiary
                                    font.family: Theme.monoFont
                                    font.pixelSize: 10
                                }
                            }

                            Label {
                                objectName: "historyVersionOrigin"
                                Layout.fillWidth: true
                                text: versionRow.modelData.originLabel
                                color: Theme.textTertiary
                                font.pixelSize: 10
                                elide: Text.ElideRight
                            }
                        }

                        HoverHandler { id: rowHover }

                        MouseArea {
                            anchors.fill: parent
                            onClicked: if (sheet.model) sheet.model.select(versionRow.index)
                        }
                    }
                }

                // Версий нет — не пустота: подпись говорит, почему их нет.
                Label {
                    objectName: "historyVersionsEmpty"
                    anchors.centerIn: parent
                    anchors.margins: 16
                    width: Math.min(implicitWidth, parent.width - 32)
                    visible: !sheet.hasVersions
                    text: sheet.model ? sheet.model.note : ""
                    color: Theme.textTertiary
                    font.pixelSize: 11
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                }
            }

            // Строки диффа выбранной версии против диска: readonly-список, те же
            // колонки номеров и знаки, что у окна «Вкладка и диск».
            Rectangle {
                objectName: "historyDiffPane"
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: Theme.radius
                color: Theme.codeBlockBackground
                border.width: 1
                border.color: Theme.border
                clip: true

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 6
                    spacing: 4

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.leftMargin: 4
                        Layout.rightMargin: 4
                        spacing: 10

                        Label {
                            objectName: "historyDiffCounts"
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
                            objectName: "historyDiffNote"
                            Layout.fillWidth: true
                            text: sheet.model ? sheet.model.note : ""
                            color: Theme.textTertiary
                            font.pixelSize: 11
                            elide: Text.ElideRight
                        }
                    }

                    AppListView {
                        id: diffList
                        objectName: "historyDiffList"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        model: sheet.model
                        clip: true
                        spacing: 1
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: AppScrollBar { }

                        delegate: Rectangle {
                            id: diffRow
                            objectName: "historyDiffRow"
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

                                // Номер в выбранной версии: «-» на этой стороне
                                // есть, «+» — нет.
                                Label {
                                    objectName: "historyDiffOldLine"
                                    Layout.preferredWidth: 40
                                    horizontalAlignment: Text.AlignRight
                                    text: diffRow.oldLine > 0 ? String(diffRow.oldLine) : ""
                                    color: Theme.textTertiary
                                    font.family: Theme.monoFont
                                    font.pixelSize: 11
                                }
                                // Номер в файле на диске сейчас.
                                Label {
                                    objectName: "historyDiffNewLine"
                                    Layout.preferredWidth: 40
                                    horizontalAlignment: Text.AlignRight
                                    text: diffRow.newLine > 0 ? String(diffRow.newLine) : ""
                                    color: Theme.textTertiary
                                    font.family: Theme.monoFont
                                    font.pixelSize: 11
                                }
                                // Знак: «-» в выбранной версии, «+» на диске.
                                Label {
                                    objectName: "historyDiffSign"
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
                                    objectName: "historyDiffText"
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

                    // Версия совпадает с диском или строк нет — подпись, а не
                    // пустое поле.
                    Label {
                        objectName: "historyDiffEmpty"
                        Layout.fillWidth: true
                        Layout.fillHeight: !sheet.hasDiff
                        visible: !sheet.hasDiff
                        text: sheet.model ? sheet.model.note : ""
                        color: Theme.textTertiary
                        font.pixelSize: 12
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        wrapMode: Text.Wrap
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Label {
                Layout.fillWidth: true
                text: qsTr("восстановление сначала запишет текущий файл в историю: вернуться к нему можно в этом же списке")
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.Wrap
            }

            AppButton {
                objectName: "historyRestore"
                text: qsTr("Восстановить версию")
                primary: true
                enabled: sheet.model !== null && sheet.model.canRestore
                onClicked: sheet.restoreRequested()
            }
        }
    }
}
