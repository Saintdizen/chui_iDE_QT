pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import ChuiIde

// Раздел «Python» окна настроек: каким интерпретатором запускать файлы, тесты
// и pylsp. Правки — черновиком, в python.ini только по кнопке «Сохранить»
// окна: путь набирается по буквам, а перезапуск pylsp на каждую букву ни к чему.
Item {
    id: page

    // Контроллер приложения: черновик читается из него по reload(), а
    // сохраняется кнопкой окна (commit). Обычное свойство, а не контекстное:
    // имя видно линту, а страница не зависит от того, кто её создал.
    property var controller: null

    // Черновик: interpreter — пусто значит «первый найденный».
    property var draft: ({ interpreter: "", testArguments: "-q" })
    // Кандидаты из проекта: venv, потом PATH. Метка уже собрана в C++.
    property var candidates: []
    // Что реально пойдёт в запуск (после автоопределения).
    property string resolved: ""

    // Проверок, мешающих сохранению, у раздела нет.
    readonly property bool canSave: true

    function reload() {
        const settings = page.controller ? page.controller.pythonSettings() : ({})
        draft = {
            interpreter: settings.interpreter || "",
            testArguments: settings.testArguments || ""
        }
        candidates = page.controller ? page.controller.pythonInterpreters() : []
        resolved = settings.resolved || ""
    }

    function update(key, value) {
        const next = Object.assign({}, draft)
        next[key] = value
        draft = next
    }

    function localPath(url) {
        let text = String(url)
        if (text.indexOf("file://") === 0)
            text = decodeURIComponent(text.substring(7))
        return text
    }

    function commit() {
        if (!page.controller)
            return
        page.controller.savePythonSettings({
            interpreter: page.draft.interpreter,
            testArguments: page.draft.testArguments
        })
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 10

        Label {
            Layout.fillWidth: true
            text: qsTr("Интерпретатор")
            color: Theme.textDim
            font.pixelSize: 11
            font.bold: true
        }

        // Кандидаты — из проекта и PATH. «Автоматически» — пустое значение:
        // тогда берётся первый venv проекта, иначе python3 из PATH.
        ComboBox {
            id: candidateBox
            Layout.fillWidth: true
            model: page.candidates
            textRole: "label"

            onActivated: (index) => {
                if (index >= 0 && index < page.candidates.length)
                    page.update("interpreter", page.candidates[index].path)
            }

            Component.onCompleted: {
                // Показываем текущий выбор: свой путь (не из списка) остаётся
                // в поле ниже, а выпадающий список начинается с «Автоматически».
                currentIndex = -1
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            AppTextField {
                Layout.fillWidth: true
                font.family: Theme.monoFont
                placeholderText: qsTr("путь к python (пусто — автоматически)")
                text: page.draft.interpreter
                onTextEdited: {
                    // Кнопка «Сохранить» пишет то, что видно в поле, даже если
                    // выбрано значение из списка.
                    page.update("interpreter", text)
                }
            }

            AppButton {
                text: qsTr("Выбрать…")
                onClicked: interpreterDialog.open()
            }
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("Сейчас запускается: %1").arg(page.resolved)
            color: Theme.textTertiary
            font.pixelSize: 10
            elide: Text.ElideMiddle
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("Этот же интерпретатор запускает pylsp — диагностика импортов "
                      + "совпадает с реальным запуском.")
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
            text: qsTr("Аргументы pytest")
            color: Theme.textDim
            font.pixelSize: 11
            font.bold: true
        }

        AppTextField {
            Layout.fillWidth: true
            font.family: Theme.monoFont
            placeholderText: "-q -x"
            text: page.draft.testArguments
            onTextEdited: page.update("testArguments", text)
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("По умолчанию «-q»: строка на тест в панели «Вывод». "
                      + "Ключи вроде -x или -k понимаются как в командной строке.")
            color: Theme.textTertiary
            font.pixelSize: 10
            wrapMode: Text.WordWrap
        }

        Item { Layout.fillHeight: true }

        Label {
            Layout.fillWidth: true
            text: qsTr("Файл настроек: ")
                  + (page.controller ? page.controller.pythonSettingsPath() : "")
            color: Theme.textTertiary
            font.pixelSize: 10
            elide: Text.ElideMiddle
        }
    }

    FileDialog {
        id: interpreterDialog
        title: qsTr("Интерпретатор Python")
        fileMode: FileDialog.OpenFile
        onAccepted: page.update("interpreter", page.localPath(selectedFile))
    }
}
