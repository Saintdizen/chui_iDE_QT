pragma ComponentBehavior: Bound

import QtQuick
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
    // Имя id — contextMenu: id menu затенял одноимённое свойство попапа
    // (qmllint: id-shadows-member).
    id: contextMenu

    // Поле, для которого открыто меню: TextField, TextArea или TextInput.
    // Свойства и методы буфера у них общие, поэтому тип не уточняем.
    required property var editor

    readonly property bool hasSelection: editor ? editor.selectedText.length > 0 : false

    AppMenuItem {
        text: qsTr("Отменить")
        enabled: contextMenu.editor && contextMenu.editor.canUndo
        onTriggered: contextMenu.editor.undo()
    }

    AppMenuItem {
        text: qsTr("Повторить")
        enabled: contextMenu.editor && contextMenu.editor.canRedo
        onTriggered: contextMenu.editor.redo()
    }

    AppMenuSeparator {}

    AppMenuItem {
        text: qsTr("Вырезать")
        enabled: contextMenu.hasSelection
        onTriggered: contextMenu.editor.cut()
    }

    AppMenuItem {
        text: qsTr("Копировать")
        enabled: contextMenu.hasSelection
        onTriggered: contextMenu.editor.copy()
    }

    AppMenuItem {
        text: qsTr("Вставить")
        enabled: contextMenu.editor && contextMenu.editor.canPaste
        onTriggered: contextMenu.editor.paste()
    }

    AppMenuItem {
        text: qsTr("Удалить")
        enabled: contextMenu.hasSelection
        onTriggered: contextMenu.editor.remove(contextMenu.editor.selectionStart,
                                        contextMenu.editor.selectionEnd)
    }

    AppMenuSeparator {}

    AppMenuItem {
        text: qsTr("Выделить всё")
        enabled: contextMenu.editor && contextMenu.editor.length > 0
        onTriggered: contextMenu.editor.selectAll()
    }
}
