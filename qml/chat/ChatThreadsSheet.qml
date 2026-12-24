pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// «Разговоры»: список тредов с агентом — по файлу на разговор (ai/ChatThreads).
// Переключение меняет ленту целиком: контроллер сам сохраняет текущий разговор
// и пересчитывает границы сжатия и итог токенов, поэтому окно только зовёт его
// и перечитывает список. Шапка файла помнит и проект разговора (meta.project):
// по умолчанию в списке свои разговоры, чужие — по кнопке «все проекты», а имя
// разговора правится здесь же (renameThread) — первый вопрос перестаёт быть
// заголовком навсегда.
AppDialog {
    id: sheet
    // Имя для «глаз» без дисплея (CHUI_DEBUG_UI): смоук находит окно, чтобы
    // закрыть его и перейти к следующему шагу.
    objectName: "threadsSheet"

    title: qsTr("Разговоры")
    acceptText: qsTr("Закрыть")
    showCancel: false
    // Ширина — по строке списка: заголовок, проект, токены, дата и три кнопки
    // (имя, открыть, удалить) в 540 px не влезали, заголовку оставалось 80 px.
    implicitWidth: 660
    implicitHeight: 460

    // Контроллер чата (синглтон QML) — свойством, как у окна «Информация
    // о сессии»: так окно открывается и в отладочной сцене с подменой.
    property var chat: ChatController
    // Лента чата: поиск по разговорам открывает найденное сразу на строке
    // совпадения, а прокрутка и подсветка — дело ленты
    // (ChatPanel::revealSearchRow).
    property var chatPanel: null
    property var rows: []
    // Запрос поиска: пусто — просто список, иначе только совпавшие разговоры.
    property string query: ""
    // Отбор по проекту: false — разговоры открытого проекта (и те, где проект
    // не записан: файл старше поля), true — все подряд. Открытый разговор
    // виден всегда, даже чужой: иначе строка того, что открыто, пропадала бы
    // ровно там, где её ищут. Разговор, продолженный в другом проекте, при
    // записи переезжает в него: шапка пишет текущий корень.
    property bool allProjects: false

    function refresh() {
        if (!sheet.chat) {
            rows = [];
            return;
        }
        // Отбор ведёт контроллер: ему видны шапки файлов, а окну — только строки.
        rows = sheet.query.trim().length > 0
                ? sheet.chat.searchThreads(sheet.query, sheet.allProjects)
                : sheet.chat.threads(sheet.allProjects);
    }

    // Короткое имя проекта: в строке списка нужен последний каталог корня, а
    // путь целиком — в подписи шапки (строка списка и так тесная).
    function shortProject(path) {
        const parts = String(path).split("/").filter(function(part) {
            return part.length > 0;
        });
        return parts.length > 0 ? parts[parts.length - 1] : String(path);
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
                    sheet.chatPanel.revealSearchRow(row);
            });
        }
    }

    // Переименование: имя пишется в шапку файла разговора — открытого сразу,
    // закрытого перечитыванием файла (ChatController::renameThread), поэтому
    // список перечитывается по сигналу, а не по возврату из окна.
    function renameRow(id, title) {
        if (!sheet.chat || !id || title.trim().length === 0)
            return;
        sheet.chat.renameThread(id, title);
        sheet.refresh();
    }

    // Хук «глаз без дисплея» (CHUI_DEBUG_UI): та же дорожка, что у кнопки строки.
    // Прежнее имя подставляется в поле: «Переименовать» — это поправить имя, а
    // не набрать его с нуля (пустое поле не говорит, что переименовываем).
    function startRename(id) {
        if (!id)
            return;
        renameDialog.targetId = id;
        let title = "";
        for (let i = 0; i < rows.length; ++i) {
            if (rows[i].id === id) {
                title = rows[i].title;
                break;
            }
        }
        renameDialog.targetTitle = title;
        renameDialog.open();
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
                text: {
                    if (!sheet.chat || sheet.chat.threadTitle.length === 0)
                        return qsTr("открыт новый разговор");
                    // Проект — рядом с заголовком: разговор из другого проекта
                    // открывается в этом, и об этом надо видеть сразу.
                    const project = sheet.chat.threadProject;
                    return project.length > 0
                            ? qsTr("открыт: ") + sheet.chat.threadTitle
                              + qsTr(" · проект ") + sheet.shortProject(project)
                            : qsTr("открыт: ") + sheet.chat.threadTitle;
                }
                color: Theme.textTertiary
                font.pixelSize: 11
                elide: Text.ElideRight
            }

            // Отбор: свои разговоры или все. Подпись говорит, что видно
            // сейчас, а не что будет после нажатия.
            AppButton {
                objectName: "threadsScope"
                text: sheet.allProjects ? qsTr("все проекты") : qsTr("этот проект")
                implicitHeight: 24
                onClicked: {
                    sheet.allProjects = !sheet.allProjects;
                    sheet.refresh();
                }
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

            AppListView {
                id: list
                objectName: "threadsList"
                anchors.fill: parent
                anchors.margins: 6
                model: sheet.rows
                spacing: 2
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: AppScrollBar { }

                delegate: Rectangle {
                    id: threadRow
                    required property var modelData
                    width: list.width
                    // Третья строка (проект) и сниппет поиска добавляют по
                    // строке: высота считается по тому, что видно.
                    height: 32 + (threadRow.modelData.snippet ? 16 : 0)
                            + (threadProjectLabel.visible ? 12 : 0)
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

                            // Проект разговора: чужой виден всегда (иначе
                            // непонятно, откуда он в списке), свой — только в
                            // списке «все проекты», где без подписи строки
                            // не различить.
                            Label {
                                id: threadProjectLabel
                                objectName: "threadProjectLabel"
                                Layout.fillWidth: true
                                visible: threadRow.modelData.foreign || sheet.allProjects
                                text: threadRow.modelData.project.length > 0
                                      ? qsTr("проект: ") + threadRow.modelData.project
                                      : qsTr("проект не записан")
                                color: threadRow.modelData.foreign ? Theme.warning
                                                                   : Theme.textTertiary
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

                        // Переименование: имя разговора перестаёт быть первым
                        // вопросом — по нему ищут в списке (TASKS.md, P2.6).
                        AppButton {
                            objectName: "threadRename"
                            text: qsTr("Имя")
                            implicitHeight: 22
                            onClicked: sheet.startRename(threadRow.modelData.id)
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

    // Переименование — отдельным окном, как у файлов в дереве проекта: строка
    // списка для набора имени тесная, а поле с кнопкой уже есть.
    AppDialog {
        id: renameDialog
        objectName: "threadRenameDialog"
        property string targetId: ""
        // Прежнее имя строки: поле открывается им, а не пустым.
        property string targetTitle: ""
        title: qsTr("Переименовать разговор")
        width: 340
        acceptText: qsTr("Переименовать")
        acceptEnabled: threadRenameField.text.trim().length > 0

        onOpened: {
            threadRenameField.text = renameDialog.targetTitle
            threadRenameField.forceActiveFocus()
            threadRenameField.selectAll()
        }

        onAccepted: sheet.renameRow(renameDialog.targetId, threadRenameField.text)

        AppTextField {
            id: threadRenameField
            objectName: "threadRenameField"
            width: parent.width
            placeholderText: qsTr("имя разговора")
            onAccepted: if (renameDialog.acceptEnabled)
                            renameDialog.accept()
        }
    }
}
