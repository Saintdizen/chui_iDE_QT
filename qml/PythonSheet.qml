import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import ChuiIde

// Настройки Python: каким интерпретатором запускать файлы, тесты и pylsp.
// Правки — черновиком, в python.ini только по кнопке «Сохранить»: путь
// набирается по буквам, а перезапуск pylsp на каждую букву ни к чему.
AppDialog {
    id: sheet

    title: qsTr("Python")
    acceptText: qsTr("Сохранить")
    implicitWidth: 620
    implicitHeight: 460

    // Черновик: interpreter — пусто значит «первый найденный».
    property var draft: ({ interpreter: "", testArguments: "-q" })
    // Кандидаты из проекта: venv, потом PATH. Метка уже собрана в C++.
    property var candidates: []
    // Что реально пойдёт в запуск (после автоопределения).
    property string resolved: ""

    function reload() {
        const settings = controller ? controller.pythonSettings() : ({})
        draft = {
            interpreter: settings.interpreter || "",
            testArguments: settings.testArguments || ""
        }
        candidates = controller ? controller.pythonInterpreters() : []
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

    contentItem: ColumnLayout {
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
            model: sheet.candidates
            textRole: "label"

            onActivated: (index) => {
                if (index >= 0 && index < sheet.candidates.length)
                    sheet.update("interpreter", sheet.candidates[index].path)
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
                text: sheet.draft.interpreter
                onTextEdited: {
                    // Кнопка «Сохранить» пишет то, что видно в поле, даже если
                    // выбрано значение из списка.
                    sheet.update("interpreter", text)
                }
            }

            AppButton {
                text: qsTr("Выбрать…")
                onClicked: interpreterDialog.open()
            }
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("Сейчас запускается: %1").arg(sheet.resolved)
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
            text: sheet.draft.testArguments
            onTextEdited: sheet.update("testArguments", text)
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
            text: qsTr("Файл настроек: ") + (controller ? controller.pythonSettingsPath() : "")
            color: Theme.textTertiary
            font.pixelSize: 10
            elide: Text.ElideMiddle
        }
    }

    FileDialog {
        id: interpreterDialog
        title: qsTr("Интерпретатор Python")
        fileMode: FileDialog.OpenFile
        onAccepted: sheet.update("interpreter", sheet.localPath(selectedFile))
    }

    onOpened: reload()
    onAccepted: {
        if (controller)
            controller.savePythonSettings({
                interpreter: sheet.draft.interpreter,
                testArguments: sheet.draft.testArguments
            })
    }
}
