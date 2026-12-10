pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// «Разговоры»: список тредов с агентом — по файлу на разговор (ai/ChatThreads).
// Переключение меняет ленту целиком: контроллер сам сохраняет текущий разговор
// и пересчитывает границы сжатия и итог токенов, поэтому окно только зовёт его
// и перечитывает список.
AppDialog {
    id: sheet
    // Имя для «глаз» без дисплея (CHUI_DEBUG_UI): смоук находит окно, чтобы
    // закрыть его и перейти к следующему шагу.
    objectName: "threadsSheet"

    title: qsTr("Разговоры")
    acceptText: qsTr("Закрыть")
    showCancel: false
    implicitWidth: 540
    implicitHeight: 460

    // Контроллер чата (синглтон QML) — свойством, как у окна «Информация
    // о сессии»: так окно открывается и в отладочной сцене с подменой.
    property var chat: ChatController
    property var rows: []

    function refresh() {
        rows = sheet.chat ? sheet.chat.threads() : []
    }

    onOpened: refresh()

    // Список — это чтение каталога, а не модель: файл разговора появляется и
    // от записи в этом окне, и от смены треда, поэтому перечитываем по сигналу.
    Connections {
        target: sheet.chat
        function onThreadsChanged() {
            sheet.refresh()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Label {
                Layout.fillWidth: true
                text: sheet.chat && sheet.chat.threadTitle.length > 0
                      ? qsTr("открыт: ") + sheet.chat.threadTitle
                      : qsTr("открыт новый разговор")
                color: Theme.textTertiary
                font.pixelSize: 11
                elide: Text.ElideRight
            }

            AppButton {
                objectName: "threadNew"
                text: qsTr("Новый разговор")
                onClicked: if (sheet.chat) sheet.chat.newThread()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: Theme.radius
            color: Theme.panel
            border.width: 1
            border.color: Theme.border
            clip: true

            ListView {
                id: list
                objectName: "threadsList"
                anchors.fill: parent
                anchors.margins: 6
                model: sheet.rows
                spacing: 2
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                delegate: Rectangle {
                    id: threadRow
                    required property var modelData
                    width: list.width
                    height: 32
                    radius: Theme.radius
                    color: threadRow.modelData.current ? Theme.control
                                                       : rowHover.hovered ? Theme.hover
                                                                          : "transparent"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 8
                        spacing: 8

                        Label {
                            objectName: "threadTitleLabel"
                            Layout.fillWidth: true
                            text: threadRow.modelData.title
                            color: Theme.text
                            font.pixelSize: Theme.fontSize - 1
                            elide: Text.ElideRight
                        }

                        // Итог токенов по разговору — сумма по всем его ходам.
                        Label {
                            objectName: "threadTokensLabel"
                            visible: threadRow.modelData.tokens > 0
                            text: threadRow.modelData.tokens + qsTr(" ток.")
                            color: Theme.textTertiary
                            font.pixelSize: 10
                        }

                        Label {
                            objectName: "threadUpdatedLabel"
                            text: threadRow.modelData.updated
                            color: Theme.textTertiary
                            font.pixelSize: 10
                        }

                        AppButton {
                            objectName: "threadOpen"
                            text: qsTr("Открыть")
                            implicitHeight: 22
                            enabled: !threadRow.modelData.current
                            onClicked: {
                                if (sheet.chat)
                                    sheet.chat.openThread(threadRow.modelData.id)
                            }
                        }

                        AppButton {
                            objectName: "threadRemove"
                            text: qsTr("Удалить")
                            implicitHeight: 22
                            danger: true
                            onClicked: {
                                if (sheet.chat)
                                    sheet.chat.removeThread(threadRow.modelData.id)
                            }
                        }
                    }

                    HoverHandler { id: rowHover }
                }
            }
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("Разговор — это файл в каталоге истории приложения. "
                       + "Правки файлов, сделанные агентом, остаются на диске: "
                       + "вернуть их можно в «Правках хода».")
            color: Theme.textTertiary
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }
    }
}
