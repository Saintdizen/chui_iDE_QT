import QtQuick
import ChuiIde

Rectangle {
    id: pane
    // Фон даёт островок; панель лишь лежит поверх него.
    color: "transparent"

    property var controller: null

    // «Спросить об этом» из контекстного меню редактора: выделение (путь,
    // строки и текст) уходит в композер чата. Считаем здесь, а не в
    // CodeEditorView: путь файла знает контроллер, а перевод смещений
    // в строки и текст — дело редактора (selectionInfo).
    signal askAboutSelection(var selection)

    // Публичный доступ для горячих клавиш Main.qml: редактор — вложенный
    // элемент, снаружи до него через id не добраться.
    function openFind() {
        if (editor.visible)
            editor.openFind()
    }

    // Переход к строке из панели поиска по проекту: открытие файла — забота
    // контроллера, редактор только ставит каретку.
    function gotoLine(line) {
        if (editor.visible)
            editor.gotoLine(line)
    }

    // Выделение для шапки шага модели: путь открытого файла, диапазон строк
    // (с 1) и — если просят — сам текст. null: файла нет или редактор скрыт
    // (открыт терминал/запуск). Строки считает редактор: перевод смещения в
    // строку — его работа, а не композера.
    function selectionInfo(withText) {
        if (!editor.visible || !pane.controller || !pane.controller.activeDocument)
            return null;
        const doc = pane.controller.activeDocument;
        if (doc.filePath.length === 0)
            return null;
        const view = editor.view;
        const from = Math.min(view.selectionStart, view.selectionEnd);
        const to = Math.max(view.selectionStart, view.selectionEnd);
        // lineAt() уже считает строки с единицы (как и columnAt): прежний
        // «+ 1» сдвигал шапку шага на строку вниз — при каретке на первой
        // строке модели говорилось «строка 2».
        const info = {
            path: doc.filePath,
            from: editor.lineAt(from),
            to: editor.lineAt(to),
            empty: from === to
        };
        // Текст — только для настоящего выделения: у каретки его нет, и
        // строка «выделено: » с пустотой стоила бы токенов без смысла.
        if (withText && from !== to)
            info.text = view.text.substring(from, to);
        return info;
    }

    // Открыть меню редактора (отладочный хук CHUI_DEBUG_EDITORMENU): правый
    // клик в offscreen мышью не сделать, а вид меню проверяется глазами.
    function openEditorMenu() {
        if (editor.visible)
            editor.openContextMenu()
    }

    function focusEditor() {
        // Фокус нужен внутреннему TextEdit: у корневого CodeEditorItem
        // клавиатуру не перехватить, текст перестал бы набираться.
        if (editor.visible)
            editor.view.forceActiveFocus()
    }

    // Undo/redo через редактор, а не через TextEdit напрямую: правки идут в
    // QTextDocument, и стек должен прокручиваться на том же объекте, что ловит
    // Ctrl+Z в Main.qml.
    function undo() {
        if (editor.visible)
            editor.undo()
    }

    function redo() {
        if (editor.visible)
            editor.redo()
    }

    CodeEditorView {
        id: editor
        objectName: "codeEditor"
        anchors.fill: parent
        // Поля вокруг текста: слева 8, остальные 4. Слева больше, потому что
        // шапка островка (полоса табов) сама отступает от края на 8, и при
        // общем поле 4 первая строка кода выглядела прижатой к рамке — слева
        // зазор был вдвое меньше, чем сверху.
        anchors.leftMargin: 8
        anchors.topMargin: 4
        anchors.rightMargin: 4
        anchors.bottomMargin: 4
        document: pane.controller ? pane.controller.activeDocument : null
        // Наведение и переход к определению спрашивают у языкового сервера
        // через контроллер (он знает пути и активную вкладку).
        controller: pane.controller
        visible: pane.controller && pane.controller.tabCount > 0

        // Меню редактора попросило «спросить об этом»: текст выделения едет
        // всегда — ради него и спрашивают, а не только ради строк.
        onAskRequested: {
            const selection = pane.selectionInfo(true);
            if (selection && selection.text && selection.text.length > 0)
                pane.askAboutSelection(selection);
        }
    }

    Text {
        anchors.centerIn: parent
        visible: !(pane.controller && pane.controller.tabCount > 0)
        text: qsTr("Нет открытых файлов")
        color: Theme.textDim
        font.pixelSize: Theme.fontSize + 1
    }
}
