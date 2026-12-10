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
    // Лента чата: поиск по разговорам открывает найденное сразу на строке
    // совпадения, а прокрутка и подсветка — дело ленты (ChatPanel::revealRow).
    property var chatPanel: null
    property var rows: []
    // Запрос поиска: пусто — просто список, иначе только совпавшие разговоры.
    property string query: ""

    function refresh() {
        if (!sheet.chat) {
            rows = [];
            return;
        }
        rows = sheet.query.trim().length > 0 ? sheet.chat.searchThreads(sheet.query)
                                             : sheet.chat.threads();
    }

    // Открыть найденный разговор сразу на строке совпадения: без этого поиск
    // по тексту приводил бы в начало разговора и искать там глазами было бы
    // заново. Qt.callLater — потому что лента перезаполняется после открытия.
    function openRow(model) {
        if (!sheet.chat)
            return;
        const row = model.row === undefined ? -1 : model.row;
        sheet.chat.openThread(model.id);
        if (row >= 0) {
            Qt.callLater(function() {
                if (sheet.chatPanel)
                    sheet.chatPanel.revealRow(row);
            });
        }
    }

    onOpened: refresh()

    // Пауза перед поиском: на каждую букву читать все файлы разговоров —
    // это весь диск на один набор.
    Timer {
        id: findDebounce
        interval: 140
        onTriggered: sheet.refresh()
    }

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

        // Поиск по разговорам и по их тексту: заголовок и строки ленты
        // лежат в одном файле, поэтому ищет контроллер (searchThreads), а не
        // модель списка — модель знает только шапки.
        AppTextField {
            objectName: "threadsFindField"
            Layout.fillWidth: true
            placeholderText: qsTr("поиск по заголовку и по тексту разговоров")
            // Обратной привязки к sheet.query нет намеренно: поле — источник,
            // окно — приёмник, иначе Esc и ввод спорили бы за одно свойство.
            onTextChanged: {
                sheet.query = text;
                findDebounce.restart();
            }
            Keys.onEscapePressed: {
                sheet.query = "";
                text = "";
                sheet.refresh();
            }
        }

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
                    // Сниппет — вторая строка: одна строка списка не влезла бы
                    // вместе с путём и кнопками.
                    height: threadRow.modelData.snippet ? 48 : 32
                    radius: Theme.radius
                    color: threadRow.modelData.current ? Theme.control
                                                       : rowHover.hovered ? Theme.hover
                                                                          : "transparent"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 8
                        spacing: 8

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 1

                            Label {
                                objectName: "threadTitleLabel"
                                Layout.fillWidth: true
                                text: threadRow.modelData.title
                                color: Theme.text
                                font.pixelSize: Theme.fontSize - 1
                                elide: Text.ElideRight
                            }

                            // Сниппет совпадения: html с <b> вокруг найденного —
                            // экранирование и подсветка считаются в C++.
                            Label {
                                objectName: "threadSnippetLabel"
                                Layout.fillWidth: true
                                visible: !!threadRow.modelData.snippet
                                text: threadRow.modelData.html
                                      || threadRow.modelData.snippet
                                textFormat: Text.StyledText
                                color: Theme.textTertiary
                                font.family: Theme.monoFont
                                font.pixelSize: 10
                                elide: Text.ElideRight
                            }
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
                            onClicked: sheet.openRow(threadRow.modelData)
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
