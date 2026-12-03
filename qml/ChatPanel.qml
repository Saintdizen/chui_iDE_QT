import QtQuick
import QtQuick.Controls
import ChuiIde
import QtQuick.Layouts

// Третья панель рабочей области — переписка с AI-ассистентом.
// Вид повторяет остальные островки (Island + Theme), а история и сеть живут
// в ChatController: QML только показывает и отправляет.
Island {
    id: panel

    // Документ активной вкладки — источник контекста для вопроса.
    property var activeDocument: null
    property bool useContext: true

    readonly property string contextFile: {
        const doc = panel.activeDocument;
        if (!doc || !doc.filePath)
            return "";
        const parts = String(doc.filePath).split("/");
        return parts[parts.length - 1];
    }

    function submit() {
        const text = input.text.trim();
        if (text.length === 0)
            return;

        if (panel.useContext && panel.contextFile.length > 0 && panel.activeDocument)
            ChatController.send(text, panel.contextFile, panel.activeDocument.text);
        else
            ChatController.send(text);

        input.text = "";
        input.forceActiveFocus();
    }

    // Инструменты агента (list_dir/read_file/search_text/write_file) работают только
    // внутри открытого проекта — корень отдаёт контроллер приложения.
    Binding {
        target: ChatController
        property: "projectRoot"
        value: controller && controller.projectPath ? controller.projectPath : ""
        restoreMode: Binding.RestoreNone
    }

    // Варианты пилюль композера. Ключи те же, что у ChatController.mode/access/effort.
    readonly property var modeOptions: [
        { key: "ask", title: "Вопрос" },
        { key: "agent", title: "Агент" },
        { key: "plan", title: "План" }
    ]
    readonly property var accessOptions: [
        { key: "ask", title: "Спрашивать" },
        { key: "full", title: "Полный доступ" }
    ]
    readonly property var modelOptions: {
        var list = ChatController.availableModels
        var out = []
        for (var i = 0; i < list.length; ++i)
            out.push({ key: list[i], title: list[i] })
        if (out.length === 0)
            out.push({ key: ChatController.modelName, title: ChatController.modelName })
        return out
    }
    readonly property var effortOptions: [
        { key: "auto", title: "Авто" },
        { key: "low", title: "Низкая" },
        { key: "medium", title: "Средняя" },
        { key: "high", title: "Высокая" }
    ]

    title: "AI-чат"

    // Шапки у панели нет: модель и режим выбираются пилюлями композера,
    // настройки и очистка переписки живут в меню окна.
    headerVisible: false

    function openSettings() { aiSettings.open() }
    function clearChat() { ChatController.clear() }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 6
        spacing: 6

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ListView {
                id: log
                anchors.fill: parent
                clip: true
                spacing: 8
                boundsBehavior: Flickable.StopAtBounds
                model: ChatController
                onCountChanged: positionViewAtEnd()
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                delegate: Item {
                    id: messageRow
                    required property string kind
                    required property string text
                    required property string thinking
                    required property bool pending

                    readonly property bool mine: kind === "user"
                    readonly property bool notice: kind === "notice"
                    property bool thinkingExpanded: false

                    width: log.width
                    height: bubble.height

                    Rectangle {
                        id: bubble
                        anchors.right: messageRow.mine ? parent.right : undefined
                        anchors.left: messageRow.mine ? undefined : parent.left
                        width: messageRow.mine ? messageRow.width - 18 : messageRow.width
                        height: bubbleColumn.implicitHeight + 16
                        radius: Theme.radius
                        color: messageRow.mine ? Theme.accentFill
                                               : messageRow.notice ? Theme.surfacePopup
                                                                   : Theme.panelAlt
                        border.width: messageRow.mine ? 0 : 1
                        border.color: messageRow.notice ? Theme.warning : Theme.border

                        Column {
                            id: bubbleColumn
                            anchors.fill: parent
                            anchors.margins: 8
                            spacing: 6

                            // reasoning_content размышляющей модели: показываем
                            // свёрнуто-мелко и никогда не отправляем обратно в API.
                            Label {
                                width: parent.width
                                visible: messageRow.thinking.length > 0
                                text: messageRow.thinking
                                textFormat: Text.PlainText
                                wrapMode: Text.Wrap
                                color: Theme.textTertiary
                                font.family: Theme.uiFont
                                font.pixelSize: 11
                                font.italic: true
                                maximumLineCount: messageRow.thinkingExpanded ? -1 : 6
                                elide: Text.ElideRight

                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: messageRow.thinkingExpanded = !messageRow.thinkingExpanded
                                }
                            }

                            Label {
                                id: bubbleText
                                width: parent.width
                                text: messageRow.text.length > 0 ? messageRow.text
                                                                 : (messageRow.pending ? "…" : "")
                                textFormat: Text.PlainText
                                wrapMode: Text.Wrap
                                color: messageRow.notice ? Theme.warning : Theme.text
                                font.family: Theme.uiFont
                                font.pixelSize: 12
                                lineHeight: Theme.lineHeight
                            }
                        }
                    }
                }
            }

            // Пустая переписка: чем полезна панель и чем она подключена.
            Column {
                anchors.centerIn: parent
                width: parent.width - 32
                spacing: 8
                visible: log.count === 0

                Label {
                    width: parent.width
                    text: "Спросите про код: объяснить, найти ошибку, переписать участок."
                    color: Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                }

                Label {
                     width: parent.width
                     text: ChatController.configured
                           ? "Модель: " + ChatController.modelName
                           : "Ключ не задан — откройте ⚙ в шапке чата"
                    color: ChatController.configured ? Theme.textDim : Theme.warning
                    font.pixelSize: 11
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                }
            }
        }

        // Композер одной карточкой: поле, снизу чипы и акцентная отправка —
        // в том же стиле, что панель настроек, без лишних рамок.
        Rectangle {
            id: composerCard
            Layout.fillWidth: true
            Layout.preferredHeight: composerColumn.implicitHeight + 16
            radius: 10
            color: Theme.surfacePopup
            border.width: 1
            border.color: input.activeFocus ? Theme.focusRing : Theme.border

            ColumnLayout {
                id: composerColumn
                anchors.fill: parent
                anchors.margins: 8
                spacing: 6

                // Поле растёт до четырёх строк, дальше — вертикальный скролл.
                ScrollView {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(Math.max(input.contentHeight, 17), 72)
                    clip: true
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    ScrollBar.vertical.policy: ScrollBar.AsNeeded

                    TextArea {
                        id: input
                        objectName: "chatInput"
                        width: parent.width
                        placeholderText: "Спросите про код…  Ctrl+Enter — отправить"
                        placeholderTextColor: Theme.placeholderText
                        color: Theme.text
                        font.family: Theme.uiFont
                        font.pixelSize: 12
                        wrapMode: TextEdit.Wrap
                        padding: 0
                        background: null
                        selectByMouse: true

                        Keys.onPressed: function (event) {
                            if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                                    && (event.modifiers & Qt.ControlModifier)) {
                                panel.submit();
                                event.accepted = true;
                            }
                        }
                    }
                }

                // Пилюли: режим, доступ, модель, степень размышлений.
                Flow {
                    Layout.fillWidth: true
                    spacing: 5
                    Pill {
                        objectName: "pillMode"
                        options: panel.modeOptions
                        currentKey: ChatController.mode
                        onPicked: function (key) { ChatController.mode = key; }
                    }
                    Pill {
                        objectName: "pillAccess"
                        options: panel.accessOptions
                        currentKey: ChatController.access
                        onPicked: function (key) { ChatController.access = key; }
                    }
                    Pill {
                        objectName: "pillModel"
                        options: panel.modelOptions
                        currentKey: ChatController.modelName
                        onPicked: function (key) { ChatController.modelName = key; }
                    }
                    Pill {
                        objectName: "pillEffort"
                        caption: "Размышления"
                        options: panel.effortOptions
                        currentKey: ChatController.effort
                        onPicked: function (key) { ChatController.effort = key; }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 5

                    // Чип контекста: активный файл уходит вместе с вопросом.
                    Rectangle {
                        implicitWidth: contextLabel.implicitWidth + 16
                        implicitHeight: 22
                        radius: 6
                        color: panel.useContext && panel.contextFile.length > 0
                               ? Theme.control : "transparent"
                        border.width: 1
                        border.color: panel.useContext && panel.contextFile.length > 0
                                      ? Theme.accent : Theme.border
                        opacity: panel.contextFile.length > 0 ? 1 : 0.45

                        Label {
                            id: contextLabel
                            anchors.centerIn: parent
                            text: panel.contextFile.length > 0
                                  ? "файл: " + panel.contextFile : "без контекста"
                            color: panel.useContext ? Theme.text : Theme.textTertiary
                            font.family: Theme.uiFont
                            font.pixelSize: 11
                        }

                        TapHandler {
                            onTapped: panel.useContext = !panel.useContext
                        }
                    }

                    // Состояние вместо чипа модели: модель выбирается пилюлей выше.
                    Row {
                        id: stateRow
                        spacing: 5
                        Rectangle {
                            width: 5
                            height: 5
                            radius: 2.5
                            anchors.verticalCenter: parent.verticalCenter
                            color: ChatController.busy ? Theme.accent : Theme.green
                        }

                        Label {
                            anchors.verticalCenter: parent.verticalCenter
                            width: Math.min(implicitWidth, 220)
                            height: implicitHeight
                            text: ChatController.statusText
                            elide: Text.ElideRight
                            color: ChatController.configured ? Theme.textSecondary : Theme.warning
                            font.family: Theme.uiFont
                            font.pixelSize: 11
                        }
                    }

                    Item { Layout.fillWidth: true }

                    // Акцентная отправка: стрелка вверх / стоп.
                    Rectangle {
                        id: sendButton
                        implicitWidth: 26
                        implicitHeight: 26
                        radius: 7
                        color: !ChatController.busy
                               ? (sendMouse.containsMouse ? Qt.lighter(Theme.accent, 1.15)
                                                          : Theme.accent)
                               : (sendMouse.containsMouse ? Qt.lighter(Theme.dangerFill, 1.1)
                                                          : Theme.dangerFill)
                        opacity: ChatController.busy || input.text.trim().length > 0 ? 1 : 0.55

                        Label {
                            anchors.centerIn: parent
                            text: ChatController.busy ? "■" : "↑"
                            color: Theme.textHover
                            font.pixelSize: ChatController.busy ? 9 : 14
                            font.bold: true
                        }

                        MouseArea {
                            id: sendMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: ChatController.busy ? ChatController.cancel() : panel.submit()
                        }
                    }
                }
            }
        }
    }

    // Настройки живут в отдельной шторке: ключ, база, модель, размышления,
    // пределы. Здесь только экземпляр — открывается из шапки (шестерёнка) или
    // кликом по статусу.
    AiSettingsSheet {
        id: aiSettings
        objectName: "aiSettingsSheet"
    }
}
