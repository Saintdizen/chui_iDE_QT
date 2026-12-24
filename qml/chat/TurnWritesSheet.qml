pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// «Правки этого хода»: что тронул последний ход агента, дифф «на диске сейчас»
// против снимка (ai/FileHistory) и «вернуть весь ход».
//
// Честная граница, о которой окно и говорит: снимки файла лежат стеком
// (ai/FileHistory), поэтому правки одного файла откатываются по одной, сверху,
// а файл, изменённый после агента, не вернётся вовсе. «Вернуть весь ход» — это
// откат по одному файлу, а не обещание исходного состояния всего дерева.
AppDialog {
    id: sheet
    // Имя для «глаз» без дисплея (CHUI_DEBUG_UI): по нему смоук находит окно,
    // чтобы закрыть его и перейти к следующему шагу.
    objectName: "turnWritesSheet"

    title: qsTr("Правки хода")
    acceptText: qsTr("Закрыть")
    showCancel: false
    implicitWidth: 720
    implicitHeight: 520

    property var chat: ChatController
    property var rows: []
    // Строка ленты выбранного файла (−1 — выбранного нет): по ней контроллер
    // считает дифф против снимка.
    property int current: -1
    property string diff: ""

    function refresh() {
        rows = sheet.chat ? sheet.chat.turnWrites() : []
        if (sheet.rows.length === 0)
            sheet.current = -1
        else if (!sheet.hasCurrent())
            sheet.current = sheet.rows[0].row
        sheet.reloadDiff()
    }

    function hasCurrent() {
        for (let i = 0; i < sheet.rows.length; ++i) {
            if (sheet.rows[i].row === sheet.current)
                return true
        }
        return false
    }

    function reloadDiff() {
        diff = sheet.chat && sheet.current >= 0 ? sheet.chat.turnWriteDiff(sheet.current)
                                                : ""
    }

    onOpened: refresh()

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        Label {
            Layout.fillWidth: true
            text: sheet.rows.length === 0
                  ? qsTr("этот ход файлов не трогал")
                  : qsTr("файлов затронуто: ") + sheet.rows.length
            color: Theme.textTertiary
            font.pixelSize: 11
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 10

            // Список файлов хода: строка = карточка инструмента, поэтому один
            // файл, правленный дважды, стоит здесь два раза — так и видно предел.
            Rectangle {
                Layout.preferredWidth: 240
                Layout.fillHeight: true
                radius: Theme.radius
                color: Theme.panel
                border.width: 1
                border.color: Theme.border
                clip: true

                AppListView {
                    id: fileList
                    objectName: "turnWritesList"
                    anchors.fill: parent
                    anchors.margins: 6
                    model: sheet.rows
                    spacing: 2
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: AppScrollBar { policy: ScrollBar.AsNeeded }

                    delegate: Rectangle {
                        id: fileRow
                        required property var modelData
                        width: fileList.width
                        height: 28
                        radius: Theme.radius
                        color: sheet.current === fileRow.modelData.row ? Theme.control
                                                                       : fileHover.hovered ? Theme.hover
                                                                                           : "transparent"

                        Label {
                            objectName: "turnWritesPathLabel"
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            verticalAlignment: Text.AlignVCenter
                            text: fileRow.modelData.path
                            color: Theme.text
                            font.family: Theme.monoFont
                            font.pixelSize: 11
                            elide: Text.ElideRight
                        }

                        MouseArea {
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                sheet.current = fileRow.modelData.row
                                sheet.reloadDiff()
                            }
                        }

                        HoverHandler { id: fileHover }
                    }
                }
            }

            // Дифф — readonly: это просмотр, а не правка. Формат собирает
            // FileTools::changedDiff и отдаёт строкой, как карточке замены.
            Rectangle {
                objectName: "turnWritesDiffPane"
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: Theme.radius
                color: Theme.codeBlockBackground
                border.width: 1
                border.color: Theme.border
                clip: true

                AppScrollView {
                    id: diffScroll
                    anchors.fill: parent
                    anchors.margins: 8
                    // Место полос — сами: у ScrollView внутри свой Flickable,
                    // и якоря полосе он не ставит (см. AppScrollBar).
                    ScrollBar.horizontal: AppScrollBar {
                        parent: diffScroll
                        x: diffScroll.leftPadding
                        y: diffScroll.height - height
                        width: diffScroll.availableWidth
                    }
                    ScrollBar.vertical: AppScrollBar {
                        parent: diffScroll
                        x: diffScroll.mirrored ? 0 : diffScroll.width - width
                        y: diffScroll.topPadding
                        height: diffScroll.availableHeight
                    }

                    Label {
                        objectName: "turnWritesDiff"
                        text: sheet.diff.length > 0 ? sheet.diff : qsTr("выберите файл")
                        color: Theme.textDim
                        font.family: Theme.monoFont
                        font.pixelSize: 11
                        textFormat: Text.PlainText
                        wrapMode: Text.NoWrap
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Label {
                Layout.fillWidth: true
                text: qsTr("правки одного файла откатываются по одной, сверху стека; "
                           + "файл, изменённый после агента, не вернётся вовсе")
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.Wrap
            }

            AppButton {
                objectName: "turnWritesRevert"
                text: qsTr("Вернуть весь ход")
                danger: true
                enabled: sheet.rows.length > 0
                onClicked: {
                    if (!sheet.chat)
                        return
                    sheet.chat.revertTurnWrites()
                    sheet.refresh()
                }
            }
        }
    }
}
