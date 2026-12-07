import QtQuick
import ChuiIde

Rectangle {
    id: pane
    // Фон даёт островок; панель лишь лежит поверх него.
    color: "transparent"

    property var controller: null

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
    }

    Text {
        anchors.centerIn: parent
        visible: !(pane.controller && pane.controller.tabCount > 0)
        text: qsTr("Нет открытых файлов")
        color: Theme.textDim
        font.pixelSize: Theme.fontSize + 1
    }
}
