pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import ChuiIde

// Раздел «Языковые серверы» окна настроек: какие LSP-серверы запускать, чем
// и с какими аргументами. Правки живут в черновике и уходят в lsp.ini только
// по кнопке «Сохранить» окна: путь и JSON набираются по буквам, а перезапуск
// сервера на каждую букву ни к чему. Менеджер сам перезапустит только те
// языки, у которых изменился запуск.
Item {
    id: page

    // Контроллер приложения приходит от окна настроек обычным свойством:
    // страница читает из него серверы и пишет их обратно.
    property var controller: null

    // Строки раздела — копия того, что отдал контроллер. Правка одной строки
    // заменяет её целиком: иначе ListView не заметит изменения в объекте.
    property var draft: []
    property string note: ""
    // Строка, для которой открыт выбор файла или каталога.
    property int pickerRow: -1

    // JSON проверяем до сохранения: сервер на строку вместо объекта отвечает
    // отказом initialize, и разбираться пришлось бы по его stderr.
    readonly property bool jsonOk: {
        for (let i = 0; i < draft.length; ++i) {
            if (!jsonValid(draft[i].initializationOptions))
                return false
        }
        return true
    }

    // Окно настроек не даёт сохранить, пока хоть один JSON не разбирается.
    readonly property bool canSave: jsonOk

    function jsonValid(text) {
        const trimmed = String(text || "").trim()
        if (trimmed.length === 0)
            return true
        try {
            JSON.parse(trimmed)
        } catch (e) {
            return false
        }
        return true
    }

    function reload() {
        draft = page.controller ? page.controller.lspServers() : []
        note = ""
        pickerRow = -1
    }

    function update(index, key, value) {
        if (index < 0 || index >= draft.length)
            return
        const rows = draft.slice()
        const row = Object.assign({}, rows[index])
        row[key] = value
        rows[index] = row
        draft = rows
    }

    // Путь из FileDialog: url вида file:///… → обычный путь файловой системы.
    function localPath(url) {
        let text = String(url)
        if (text.indexOf("file://") === 0)
            text = decodeURIComponent(text.substring(7))
        return text
    }

    function commit() {
        if (!page.controller)
            return
        if (!page.controller.saveLspServers(page.draft))
            page.note = page.controller.statusText
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 10

        Label {
            Layout.fillWidth: true
            text: "Сервер ищется по имени в PATH или берётся по полному пути. "
                  + "Пустые аргументы — без аргументов; свой корень нужен, когда "
                  + "сервер должен видеть папку, а не весь проект."
            color: Theme.textTertiary
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }

        ListView {
            id: list
            // Имя — драйверу окна: карточка JS/TS с подсказкой initHint —
            // четвёртая в списке, и до неё надо докрутить (синтетическое
            // колесо в offscreen ListView не листает).
            objectName: "lspServerList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredHeight: 0
            clip: true
            spacing: 8
            model: page.draft
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: AppScrollBar { }

            delegate: Rectangle {
                id: card

                required property int index
                required property var modelData

                width: list.width
                height: content.implicitHeight + 20
                radius: Theme.radius
                color: Theme.panel
                border.width: 1
                border.color: Theme.border

                ColumnLayout {
                    id: content
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 6

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        CheckBox {
                            text: ""
                            checked: card.modelData.enabled
                            onToggled: page.update(card.index, "enabled", checked)
                        }

                        Label {
                            text: card.modelData.title
                            color: Theme.text
                            font.pixelSize: 12
                            font.variableAxes: Theme.boldAxes
                        }

                        Label {
                            // «Не найден» — не ошибка: сервер просто не
                            // запустится, и это видно до сохранения. Если
                            // сервер ставится пакетным менеджером языка,
                            // рядом стоит готовая команда.
                            Layout.fillWidth: true
                            text: card.modelData.found
                                  ? "сервер найден"
                                  : (card.modelData.installHint
                                     ? "не найден — " + card.modelData.installHint
                                     : "не найден в PATH")
                            color: card.modelData.found ? Theme.textTertiary : Theme.warning
                            font.pixelSize: 10
                            wrapMode: Text.Wrap
                        }

                        AppButton {
                            text: "Сбросить"
                            implicitHeight: 22
                            onClicked: {
                                page.update(card.index, "program", card.modelData.defaultProgram)
                                page.update(card.index, "arguments", card.modelData.defaultArguments)
                            }
                        }
                    }

                    // —— Программа ——
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        AppTextField {
                            id: programField
                            Layout.fillWidth: true
                            font.family: Theme.monoFont
                            placeholderText: card.modelData.defaultProgram
                                             + " — имя в PATH или полный путь"
                            text: card.modelData.program
                            onTextEdited: page.update(card.index, "program", text)
                        }

                        AppButton {
                            text: "Выбрать…"
                            onClicked: {
                                page.pickerRow = card.index
                                programDialog.open()
                            }
                        }
                    }

                    // —— Аргументы ——
                    AppTextField {
                        Layout.fillWidth: true
                        font.family: Theme.monoFont
                        placeholderText: "аргументы через пробел, кавычки понимаются"
                        text: card.modelData.arguments
                        onTextEdited: page.update(card.index, "arguments", text)
                    }

                    // —— initializationOptions ——
                    AppTextField {
                        id: initField
                        // Имя — с языком: в списке десять серверов, и у четырёх
                        // JS/TS одна и та же подсказка initHint.
                        objectName: "lspInitField_" + String(card.modelData.language)
                        Layout.fillWidth: true
                        font.family: Theme.monoFont
                        // Рамка желтеет, как только JSON перестал разбираться:
                        // кнопка «Сохранить» окна в этот момент недоступна.
                        background: Rectangle {
                            radius: Theme.radius
                            color: Theme.surface
                            border.width: 1
                            border.color: initField.activeFocus ? Theme.accent
                                                                : page.jsonValid(initField.text) ? Theme.border
                                                                                                 : Theme.warning
                        }
                        placeholderText: "initializationOptions — JSON (необязательно)"
                        text: card.modelData.initializationOptions
                        onTextEdited: page.update(card.index, "initializationOptions", text)
                    }

                    // Готовый JSON для серверов, которым без него не включить
                    // нужное (у typescript-language-server — подсказки в коде:
                    // без preferences inlayHint отвечает пустым списком).
                    // Набирать его по памяти человек не станет.
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        visible: !!card.modelData.initHint

                        Label {
                            objectName: "lspInitHint_" + String(card.modelData.language)
                            Layout.fillWidth: true
                            text: "известная строка для этого сервера: "
                                  + card.modelData.initHint
                            color: Theme.textTertiary
                            font.pixelSize: 10
                            font.family: Theme.monoFont
                            elide: Text.ElideMiddle
                        }

                        AppButton {
                            objectName: "lspInitInsert_" + String(card.modelData.language)
                            text: "Вставить"
                            implicitHeight: 22
                            onClicked: page.update(card.index, "initializationOptions",
                                                   card.modelData.initHint)
                        }
                    }

                    // —— Корень ——
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        AppTextField {
                            Layout.fillWidth: true
                            font.family: Theme.monoFont
                            placeholderText: "корень для сервера (пусто — корень проекта)"
                            text: card.modelData.root
                            onTextEdited: page.update(card.index, "root", text)
                        }

                        AppButton {
                            text: "Выбрать…"
                            onClicked: {
                                page.pickerRow = card.index
                                rootDialog.open()
                            }
                        }
                    }
                }
            }
        }

        Label {
            Layout.fillWidth: true
            visible: !page.jsonOk
            text: "initializationOptions не разбирается как JSON — сохранение закрыто, "
                  + "пока строка не станет объектом или пустой."
            color: Theme.warning
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }

        Label {
            Layout.fillWidth: true
            visible: page.note.length > 0
            text: page.note
            color: Theme.warning
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }

        Label {
            Layout.fillWidth: true
            text: "Файл настроек: "
                  + (page.controller ? page.controller.lspSettingsPath() : "")
            color: Theme.textTertiary
            font.pixelSize: 10
            elide: Text.ElideMiddle
        }
    }

    FileDialog {
        id: programDialog
        title: qsTr("Программа языкового сервера")
        fileMode: FileDialog.OpenFile
        onAccepted: page.update(page.pickerRow, "program", page.localPath(selectedFile))
    }

    FolderDialog {
        id: rootDialog
        title: qsTr("Корень для сервера")
        onAccepted: page.update(page.pickerRow, "root", page.localPath(selectedFolder))
    }
}
