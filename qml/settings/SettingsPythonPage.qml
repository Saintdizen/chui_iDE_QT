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
    // Результат фоновой проверки интерпретаторов: версия и модули
    // [{path, version, pylsp, pyflakes, pytest}]. Приходит сигналом — проверка
    // длиннее кадра, и ждать её при открытии листа нельзя.
    property var checks: []
    property bool checksRunning: false

    // Проверок, мешающих сохранению, у раздела нет.
    readonly property bool canSave: true

    function reload() {
        const settings = page.controller ? page.controller.pythonSettings() : ({})
        draft = {
            interpreter: settings.interpreter || "",
            testArguments: settings.testArguments || ""
        }
        resolved = settings.resolved || ""
        refreshCandidates()
        // Версия и модули — это запуск процессов: страница показывается сразу,
        // а строки про pylsp и pytest появляются, когда проверка ответит.
        if (page.controller)
            page.controller.checkPythonInterpreters()
    }

    // Список и готовые проверки перечитываются вместе: подпись кандидата
    // собирает C++, и версия появляется в ней только после проверки.
    function refreshCandidates() {
        candidates = page.controller ? page.controller.pythonInterpreters() : []
        checks = page.controller ? page.controller.pythonChecks : []
        checksRunning = page.controller ? page.controller.pythonChecksRunning : false
    }

    // Проверка для пути; пустой объект — ещё не проверяли.
    function checkFor(path) {
        for (let i = 0; i < page.checks.length; ++i) {
            if (page.checks[i].path === path)
                return page.checks[i]
        }
        return ({})
    }

    readonly property var resolvedCheck: page.checkFor(page.resolved)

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
            font.variableAxes: Theme.boldAxes
        }

        // Кандидаты — из проекта и PATH. «Автоматически» — пустое значение:
        // тогда берётся первый venv проекта, иначе python3 из PATH.
        AppComboBox {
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

        // Версия и модули — то, что решает, заработают ли инструменты.
        // «Проверяю…» — потому что ответ приходит из фонового потока.
        Label {
            Layout.fillWidth: true
            visible: page.checks.length > 0 || page.checksRunning
            text: {
                if (page.checks.length === 0)
                    return qsTr("Проверяю интерпретаторы: версия, pylsp, pyflakes, pytest…")
                const check = page.resolvedCheck
                if (check.path === undefined)
                    return qsTr("Этот путь ещё не проверялся")
                const mark = (on) => on ? qsTr("есть") : qsTr("нет")
                let text = qsTr("pylsp: %1 · pyflakes: %2 · pytest: %3")
                .arg(mark(check.pylsp))
                .arg(mark(check.pyflakes))
                .arg(mark(check.pytest))
                if (check.version)
                    text = qsTr("Python %1 · %2").arg(check.version).arg(text)
                return text
            }
            color: Theme.textTertiary
            font.pixelSize: 10
            wrapMode: Text.WordWrap
        }

        Label {
            Layout.fillWidth: true
            visible: page.resolvedCheck.path !== undefined && !page.resolvedCheck.pylsp
            text: qsTr("Без pylsp не будет диагностики и линта: "
                       + "pip install \"python-lsp-server[pyflakes]\"")
            color: Theme.textTertiary
            font.pixelSize: 10
            wrapMode: Text.WordWrap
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
            font.variableAxes: Theme.boldAxes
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

    // Проверка идёт в C++ (QtConcurrent) и возвращается сигналом: страница
    // только перечитывает список, черновик не трогается — иначе ответ стёр бы
    // путь, который человек в этот момент набирает.
    Connections {
        target: page.controller
        function onPythonChecksChanged() { page.refreshCandidates() }
    }

    FileDialog {
        id: interpreterDialog
        title: qsTr("Интерпретатор Python")
        fileMode: FileDialog.OpenFile
        onAccepted: page.update("interpreter", page.localPath(selectedFile))
    }
}
