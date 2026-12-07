import QtQuick
import QtQuick.Controls
import ChuiIde

// Контекстное меню поля ввода в стиле приложения. Заменяет штатное
// TextEditingContextMenu базового стиля: то открывается системным попапом
// с иконками темы и рядом с меню окна (AppMenu) выглядит чужеродно.
//
// Набор действий тот же, что у Qt: отмена и повтор, буфер обмена, удаление
// и выделение. Состояние пунктов считается по самому полю (canUndo,
// canRedo, canPaste, выделение), поэтому включённые пункты те же, что
// у штатного меню.
//
// Подключается присоединённым свойством поля:
//     ContextMenu.menu: AppTextContextMenu { editor: field }
AppMenu {
    id: menu

    // Поле, для которого открыто меню: TextField, TextArea или TextInput.
    // Свойства и методы буфера у них общие, поэтому тип не уточняем.
    required property var editor

    readonly property bool hasSelection: editor ? editor.selectedText.length > 0 : false

    AppMenuItem {
        text: qsTr("Отменить")
        enabled: menu.editor && menu.editor.canUndo
        onTriggered: menu.editor.undo()
    }

    AppMenuItem {
        text: qsTr("Повторить")
        enabled: menu.editor && menu.editor.canRedo
        onTriggered: menu.editor.redo()
    }

    AppMenuSeparator {}

    AppMenuItem {
        text: qsTr("Вырезать")
        enabled: menu.hasSelection
        onTriggered: menu.editor.cut()
    }

    AppMenuItem {
        text: qsTr("Копировать")
        enabled: menu.hasSelection
        onTriggered: menu.editor.copy()
    }

    AppMenuItem {
        text: qsTr("Вставить")
        enabled: menu.editor && menu.editor.canPaste
        onTriggered: menu.editor.paste()
    }

    AppMenuItem {
        text: qsTr("Удалить")
        enabled: menu.hasSelection
        onTriggered: menu.editor.remove(menu.editor.selectionStart,
                                        menu.editor.selectionEnd)
    }

    AppMenuSeparator {}

    AppMenuItem {
        text: qsTr("Выделить всё")
        enabled: menu.editor && menu.editor.length > 0
        onTriggered: menu.editor.selectAll()
    }
}
