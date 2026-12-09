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

    // Черновик: те же значения по умолчанию, что у EditorSettings.
    property var draft: ({ fontSize: 13, wrapLines: false, indentWidth: 4 })

    // Проверок, мешающих сохранению, у раздела нет: значения зажаты по краям
    // кнопками и списком, ввести сюда что-то неверное нельзя.
    readonly property bool canSave: true

    // Границы — из C++ (EditorSettings): одна правда на окно, файл и редактор.
    readonly property int minFontSize: 9
    readonly property int maxFontSize: 32

    function reload() {
        const settings = page.controller ? page.controller.editorSettings() : ({})
        draft = {
            fontSize: settings.fontSize || 13,
            wrapLines: settings.wrapLines === true,
            indentWidth: settings.indentWidth || 4
        }
        indentBox.currentIndex = page.draft.indentWidth - 1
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
                                               indentWidth: page.draft.indentWidth
                                           })
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 10

        Label {
            Layout.fillWidth: true
            text: qsTr("Шрифт")
            color: Theme.textDim
            font.pixelSize: 11
            font.bold: true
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
                // Сброс — в черновике: файл пишет только «Сохранить» окна.
                onClicked: {
                    page.draft = { fontSize: 13, wrapLines: false, indentWidth: 4 }
                    indentBox.currentIndex = 3
                }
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
            font.bold: true
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Switch {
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
            font.bold: true
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            ComboBox {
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
