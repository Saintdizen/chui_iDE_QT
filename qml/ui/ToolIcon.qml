pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Effects
import ChuiIde

// Значок инструмента в шапке карточки вызова: имя инструмента → файл значка.
//
// Правила держим здесь, а не в делегате ленты (тот же довод, что у FileIcon):
// их видно одним списком, и они проверяются тестом — экземпляром этого же
// компонента, а не снимком с экрана.
//
// Файлы значков — белый контур: цвет им отдаёт карточка через tint, как цвет
// текста рядом с именем. SVG через Image цвет не отдаёт (тот же довод, что в
// PillIcon), поэтому перекраска идёт MultiEffect'ом: colorization: 1 берёт
// цвет у colorizationColor, а форму (альфу) — у значка. Значок тут один
// размером 12 px и без анимаций, так что лишний слой не тот случай, о котором
// предупреждает ChatPanel (там MultiEffect считался бы каждый кадр).
Item {
    id: root

    // Имя инструмента, как оно пришло в ленте: read_file, run_command, …
    property string tool: ""
    // Цвет значка. По умолчанию — цвет текста шапки карточки.
    property color tint: Theme.text
    // Имя файла в qrc:/icons — ровно то, что уходит в Image.source.
    readonly property string iconFile: root.iconFileFor(root.tool)

    // Незнакомый инструмент (новый или ошибка в имени) получает общий знак:
    // карточка без значка сломала бы шапку сильнее, чем неточный значок.
    function iconFileFor(tool) {
        switch (tool) {
        case "list_dir": return "tool-list-dir.svg";
        case "read_file": return "tool-read-file.svg";
        case "read_files": return "tool-read-files.svg";
        case "file_skeleton": return "tool-file-skeleton.svg";
        case "search_text": return "tool-search-text.svg";
        case "find_symbol": return "tool-find-symbol.svg";
        case "find_references": return "tool-find-references.svg";
        case "call_hierarchy": return "tool-call-hierarchy.svg";
        case "diagnostics": return "tool-diagnostics.svg";
        case "edit_file": return "tool-edit-file.svg";
        case "write_file": return "tool-write-file.svg";
        case "delete_file": return "tool-delete-file.svg";
        case "move_file": return "tool-move-file.svg";
        case "rename_symbol": return "tool-rename-symbol.svg";
        case "code_action": return "tool-code-action.svg";
        case "run_command": return "tool-run-command.svg";
        case "test_command": return "tool-test-command.svg";
        case "git_diff": return "tool-git-diff.svg";
        case "web_fetch": return "tool-web-fetch.svg";
        case "web_answer": return "tool-web-answer.svg";
        case "browser": return "tool-browser.svg";
        case "ask_user": return "tool-ask-user.svg";
        default: return "tool-generic.svg";
        }
    }

    // Кегль строки шапки — Theme.chatMetaFontSize (11): значок на пиксель
    // выше строчных, чтобы не выглядеть точкой рядом с моно-именем.
    implicitWidth: 12
    implicitHeight: 12

    Image {
        id: glyph
        objectName: "toolIconGlyph"
        anchors.fill: parent
        source: "qrc:/icons/" + root.iconFile
        // Размер растра берём от значка на экране: SVG растеризуется в нём, а
        // не в 16 px «как в файле», иначе на 12 px буквы плыли бы.
        sourceSize.width: width
        sourceSize.height: height
        fillMode: Image.PreserveAspectFit
        smooth: true
        layer.enabled: true
        layer.effect: MultiEffect {
            colorization: 1.0
            colorizationColor: root.tint
        }
    }
}
