pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Раздел «Редактор» окна настроек: размер шрифта, перенос длинных строк и
// ширина шага отступа. Правки — черновиком, в editor.ini только по кнопке
// «Сохранить» окна (см. EditorSettings в src/editor).
//
// Почему это отдельный раздел, а не свойства темы: Theme — константы всего
// окна, и менять их отсюда значило бы менять и чат, и панели. Здесь только то,
// что принадлежит редактору кода; Main раскладывает значения по Theme
// (editorFontSize/editorWrapLines/editorIndentWidth) после сохранения, поэтому
// редактор меняется без перезапуска.
Item {
    id: page

    // Контроллер приложения: черновик читается из него по reload(), а
    // сохраняется кнопкой окна (commit).
    property var controller: null

    // Значения по умолчанию — одна правда для черновика, reload() и кнопки
    // сброса. Те же, что у EditorSettings в src/editor: расходиться нельзя,
    // иначе сброс теряет ключи (autoOpenDroppedFile уже терял).
    readonly property var editorDefaults: ({
                                               fontSize: 13,
                                               wrapLines: false,
                                               indentWidth: 4,
                                               autoClosingBrackets: "languageDefined",
                                               autoClosingDelete: true,
                                               autoSurround: true,
                                               trimTrailingWhitespace: false,
                                               insertFinalNewline: false,
                                               formatOnSave: false,
                                               autosaveSeconds: 0,
                                               autosaveMode: "off",
                                               ghostText: false,
                                               autoOpenDroppedFile: true,
                                               scrollWheelLines: 3
                                           })

    // Черновик: копия умолчаний, дальше меняется только через update()/reload().
    property var draft: Object.assign({}, page.editorDefaults)

    // Периоды автосохранения: 0 — выключено. Секунды — те же, что в editor.ini.
    readonly property var autosaveChoices: [0, 15, 30, 60, 120, 300]
    // Режимы автозакрытия пар — те же имена, что в editor.ini.
    readonly property var autocloseModes: ["off", "beforeWhitespace", "languageDefined"]
    // Режимы автосохранения — те же имена, что в editor.ini (files.autoSave).
    readonly property var autosaveModes: ["off", "afterDelay", "onFocusChange", "onWindowChange"]

    // Проверок, мешающих сохранению, у раздела нет: значения зажаты по краям
    // кнопками и списком, ввести сюда что-то неверное нельзя.
    readonly property bool canSave: true

    // Границы — из C++ (EditorSettings): одна правда на окно, файл и редактор.
    readonly property int minFontSize: 9
    readonly property int maxFontSize: 32
    readonly property int minScrollWheelLines: 1
    readonly property int maxScrollWheelLines: 20

    // Значения из editor.ini поверх умолчаний: ключа нет или он не того типа —
    // берём умолчание, чтобы в черновик не попал undefined.
    function draftFromSettings(settings) {
        const defaults = page.editorDefaults
        const source = settings || ({})
        const next = {}
        for (const key in defaults) {
            const value = source[key]
            next[key] = typeof value === typeof defaults[key] ? value : defaults[key]
        }
        return next
    }

    // Списки показывают черновик: индексы — из тех же draft-значений.
    function syncBoxes() {
        indentBox.currentIndex = page.draft.indentWidth - 1
        autosaveBox.currentIndex = Math.max(0,
                                            page.autosaveChoices.indexOf(page.draft.autosaveSeconds))
        autosaveModeBox.currentIndex = Math.max(0,
                                                page.autosaveModes.indexOf(page.draft.autosaveMode))
        autoCloseBox.currentIndex = Math.max(0,
                                             page.autocloseModes.indexOf(page.draft.autoClosingBrackets))
    }

    function reload() {
        draft = page.draftFromSettings(page.controller ? page.controller.editorSettings() : ({}))
        page.syncBoxes()
    }

    // Сброс — в черновике: файл пишет только «Сохранить» окна.
    function resetDefaults() {
        draft = Object.assign({}, page.editorDefaults)
        page.syncBoxes()
    }

    function update(key, value) {
        const next = Object.assign({}, draft)
        next[key] = value
        draft = next
    }

    // Зум: шаг в пиксель, за края не выходит. Значение сразу видно в счётчике.
    function zoom(delta) {
        const next = Math.max(page.minFontSize, Math.min(page.maxFontSize, page.draft.fontSize + delta))
        page.update("fontSize", next)
    }

    function commit() {
        if (!page.controller)
            return
        page.controller.saveEditorSettings({
                                               fontSize: page.draft.fontSize,
                                               wrapLines: page.draft.wrapLines,
                                               indentWidth: page.draft.indentWidth,
                                               autoClosingBrackets: page.draft.autoClosingBrackets,
                                               autoClosingDelete: page.draft.autoClosingDelete,
                                               autoSurround: page.draft.autoSurround,
                                               trimTrailingWhitespace: page.draft.trimTrailingWhitespace,
                                               insertFinalNewline: page.draft.insertFinalNewline,
                                               formatOnSave: page.draft.formatOnSave,
                                               autosaveSeconds: page.draft.autosaveSeconds,
                                               autosaveMode: page.draft.autosaveMode,
                                               ghostText: page.draft.ghostText,
                                               autoOpenDroppedFile: page.draft.autoOpenDroppedFile,
                                               scrollWheelLines: page.draft.scrollWheelLines
                                           })
    }

    // Раздел длиннее окна: поля прокручиваются, как в листе, только с полосой.
    AppFlickable {
        id: flick
        objectName: "editorSettingsFlick"
        anchors.fill: parent
        clip: true
        contentWidth: width
        contentHeight: column.implicitHeight
        boundsBehavior: Flickable.StopAtBounds

        ScrollBar.vertical: AppScrollBar { }

        ColumnLayout {
            id: column
            // Место под полосу прокрутки: она ложится поверх содержимого.
            width: flick.width - 10
            spacing: 10

            Label {
                Layout.fillWidth: true
                text: qsTr("Шрифт")
                color: Theme.textDim
                font.pixelSize: 11
                font.variableAxes: Theme.boldAxes
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppButton {
                    text: "A−"
                    enabled: page.draft.fontSize > page.minFontSize
                    onClicked: page.zoom(-1)
                }

                Label {
                    Layout.preferredWidth: 84
                    text: qsTr("%1 px").arg(page.draft.fontSize)
                    color: Theme.text
                    horizontalAlignment: Text.AlignHCenter
                    font.family: Theme.monoFont
                    font.pixelSize: Theme.fontSize
                }

                AppButton {
                    text: "A+"
                    enabled: page.draft.fontSize < page.maxFontSize
                    onClicked: page.zoom(1)
                }

                Item { Layout.fillWidth: true }

                AppButton {
                    text: qsTr("По умолчанию")
                    onClicked: page.resetDefaults()
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Только шрифт редактора кода: чат, панели и статусбар "
                           + "живут на своём размере.")
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 1
                color: Theme.border
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Перенос строк")
                color: Theme.textDim
                font.pixelSize: 11
                font.variableAxes: Theme.boldAxes
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppSwitch {
                    id: wrapSwitch
                    checked: page.draft.wrapLines
                    onToggled: page.update("wrapLines", checked)
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Переносить длинные строки по ширине панели")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Без переноса строка уезжает вправо и прокручивается "
                           + "горизонтально — так файл выглядит как в файле.")
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 1
                color: Theme.border
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Ширина шага отступа")
                color: Theme.textDim
                font.pixelSize: 11
                font.variableAxes: Theme.boldAxes
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppComboBox {
                    id: indentBox
                    Layout.preferredWidth: 120
                    model: ["1", "2", "3", "4", "5", "6", "7", "8"]
                    onActivated: (index) => page.update("indentWidth", index + 1)
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("пробелов: Enter после «{», Tab/Shift+Tab и ширина таба")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("По умолчанию 4 — как TabWidth в .clang-format проекта: "
                           + "отступ в редакторе и отступ после форматирования совпадают.")
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 1
                color: Theme.border
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Скобки и кавычки")
                color: Theme.textDim
                font.pixelSize: 11
                font.variableAxes: Theme.boldAxes
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppComboBox {
                    id: autoCloseBox
                    Layout.preferredWidth: 180
                    model: [qsTr("выключено"), qsTr("перед пробелом"),
                        qsTr("по языку")]
                    onActivated: (index) => page.update("autoClosingBrackets",
                                                        page.autocloseModes[index])
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Закрывать скобки и кавычки за собой")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Набранная «(» сразу ставит «)», а каретка встаёт между ними; "
                           + "набранная «)» при уже стоящей «)» переступает её. «По языку» — "
                           + "в строке и комментарии пары нет: там скобка — текст, а не код. "
                           + "«Перед пробелом» — пара только в конце строки, перед пробелом или "
                           + "закрывающей скобкой.")
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppSwitch {
                    id: autoCloseDeleteSwitch
                    checked: page.draft.autoClosingDelete
                    onToggled: page.update("autoClosingDelete", checked)
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Backspace между парой убирает обе скобки")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppSwitch {
                    id: autoSurroundSwitch
                    checked: page.draft.autoSurround
                    onToggled: page.update("autoSurround", checked)
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Оборачивать выделенное в пару")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 1
                color: Theme.border
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Сохранение")
                color: Theme.textDim
                font.pixelSize: 11
                font.variableAxes: Theme.boldAxes
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppSwitch {
                    id: trimSwitch
                    checked: page.draft.trimTrailingWhitespace
                    onToggled: page.update("trimTrailingWhitespace", checked)
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Обрезать пробелы в конце строк")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppSwitch {
                    id: newlineSwitch
                    checked: page.draft.insertFinalNewline
                    onToggled: page.update("insertFinalNewline", checked)
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Перевод строки в конце файла")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppSwitch {
                    id: formatSwitch
                    checked: page.draft.formatOnSave
                    onToggled: page.update("formatOnSave", checked)
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Форматировать при сохранении (языковым сервером)")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppComboBox {
                    id: autosaveModeBox
                    Layout.preferredWidth: 180
                    model: [qsTr("выключено"), qsTr("по таймеру"),
                        qsTr("при уходе из редактора"), qsTr("при уходе из окна")]
                    onActivated: (index) => page.update("autosaveMode",
                                                        page.autosaveModes[index])
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("автосохранение изменённых вкладок")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            // Период нужен только таймеру: при уходе из редактора или из окна он
            // ничего не решает — нечего и показывать.
            RowLayout {
                Layout.fillWidth: true
                visible: page.draft.autosaveMode === "afterDelay"
                spacing: 8

                AppComboBox {
                    id: autosaveBox
                    Layout.preferredWidth: 120
                    model: [qsTr("выключено"), qsTr("15 с"), qsTr("30 с"), qsTr("60 с"),
                        qsTr("2 мин"), qsTr("5 мин")]
                    onActivated: (index) => page.update("autosaveSeconds",
                                                        page.autosaveChoices[index])
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("период таймера")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("«При уходе из редактора» пишет вкладки, когда фокус ушёл на панель, "
                           + "чат или другое окно; «при уходе из окна» — когда окно потеряло фокус. "
                           + "Оба не пишут на диск, пока в редакторе печатают.")
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Уборка идёт только при записи файла и одним шагом отмены: "
                           + "Ctrl+Z после Ctrl+S снимает её целиком. Автосохранение пишет "
                           + "вкладки с путём — несохранённые остаются несохранёнными.")
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 1
                color: Theme.border
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Подсказка модели (ghost-text)")
                color: Theme.textDim
                font.pixelSize: 11
                font.variableAxes: Theme.boldAxes
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppSwitch {
                    id: ghostSwitch
                    checked: page.draft.ghostText
                    onToggled: page.update("ghostText", checked)
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Предсказывать продолжение строки")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Серая подсказка после каретки; Tab вставляет её, Esc снимает. "
                           + "Запрос идёт отдельным потоком сети тем же провайдером, что у чата "
                           + "(ai.ini), и обрывается на наборе. Текст файла вокруг каретки уходит "
                           + "модели — включайте осознанно.")
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 1
                color: Theme.border
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Проводник")
                color: Theme.textDim
                font.pixelSize: 11
                font.variableAxes: Theme.boldAxes
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppSwitch {
                    id: autoOpenDroppedSwitch
                    checked: page.draft.autoOpenDroppedFile
                    onToggled: page.update("autoOpenDroppedFile", checked)
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Открывать файл, брошенный в дерево извне")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Файл из системного менеджера копируется в папку под курсором "
                           + "(explorer.autoOpenDroppedFile): включено — сразу открывается вкладкой, "
                           + "выключено — только ложится в дерево")
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 1
                color: Theme.border
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Прокрутка колесом (всё окно)")
                color: Theme.textDim
                font.pixelSize: 11
                font.variableAxes: Theme.boldAxes
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppSpinBox {
                    id: wheelBox
                    from: page.minScrollWheelLines
                    to: page.maxScrollWheelLines
                    value: page.draft.scrollWheelLines
                    onValueModified: page.update("scrollWheelLines", value)
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("строк за один щелчок колеса")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Шаг один на всё окно: панели, списки, настройки и редактор "
                           + "листает AppWheel (Theme.scrollWheelLines). 3 — как у Qt; "
                           + "лента переписки и терминал крутятся своим шагом.")
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Поиск по файлу")
                color: Theme.textDim
                font.pixelSize: 11
                font.variableAxes: Theme.boldAxes
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppButton {
                    // Оба списка — одна история в одном файле: запросы и замены.
                    text: qsTr("Забыть историю поиска")
                    // История — удобство, а не настройка: кнопка действует сразу,
                    // черновика и «Сохранить» у неё нет (find.json, а не editor.ini).
                    enabled: page.controller !== null
                    onClicked: page.controller.clearFindHistory()
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Ctrl+F открывается с прошлым запросом, поле «Заменить на…» — "
                               + "с прошлой заменой; Up/Down листают прежние")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSize
                    wrapMode: Text.WordWrap
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Файл истории: ")
                      + (page.controller ? page.controller.findHistoryPath() : "")
                color: Theme.textTertiary
                font.pixelSize: 10
                elide: Text.ElideMiddle
            }

            Item { Layout.fillHeight: true }

            Label {
                Layout.fillWidth: true
                text: qsTr("Файл настроек: ")
                      + (page.controller ? page.controller.editorSettingsPath() : "")
                color: Theme.textTertiary
                font.pixelSize: 10
                elide: Text.ElideMiddle
            }
        }
    }
}
