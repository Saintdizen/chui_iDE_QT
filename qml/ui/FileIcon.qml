import QtQuick

// Иконка строки проводника: цвет и глиф значка выбираются по типу файла,
// папка — своим знаком (раскрытая — приоткрытой).
//
// Правила держим здесь, а не в делегате дерева: их видно одним списком,
// и они проверяются тестом (TestFileIcons), а не глазами по снимку.
Image {
    id: root

    // Имя и вид узла приходят из ролей FileTreeModel.
    property string fileName: ""
    property bool isDir: false
    property bool expanded: false

    // Имя файла значка в qrc:/icons. Считается от имени, а не от пути:
    // расширение решает тип, но несколько имён идут раньше расширения —
    // CMakeLists.txt это сборка, а не текст, LICENSE.md — лицензия, а не статья.
    readonly property string iconFile: root.iconFileFor(fileName, isDir, expanded)

    readonly property var iconsByName: ({
        "cmakelists.txt": "file-cmake.svg",
        "makefile": "file-cmake.svg",
        "gnumakefile": "file-cmake.svg",
        "readme": "file-md.svg",
        "license": "file-license.svg",
        "licence": "file-license.svg",
        "copying": "file-license.svg",
        "notice": "file-license.svg"
    })

    // Точка в начале — не расширение, а скрытое имя: у .gitignore расширения
    // нет вовсе, поэтому такие файлы идут отдельной проверкой.
    readonly property var iconsByExtension: ({
        "qml": "file-qml.svg",
        "cpp": "file-cpp.svg",
        "cc": "file-cpp.svg",
        "cxx": "file-cpp.svg",
        "c++": "file-cpp.svg",
        "mm": "file-cpp.svg",
        "m": "file-cpp.svg",
        "c": "file-c.svg",
        "h": "file-h.svg",
        "hpp": "file-h.svg",
        "hh": "file-h.svg",
        "hxx": "file-h.svg",
        "h++": "file-h.svg",
        "ipp": "file-h.svg",
        "md": "file-md.svg",
        "markdown": "file-md.svg",
        "mdx": "file-md.svg",
        "rst": "file-md.svg",
        "txt": "file.svg",
        "log": "file.svg",
        "ini": "file.svg",
        "cfg": "file.svg",
        "conf": "file.svg",
        "toml": "file.svg",
        "lock": "file.svg",
        "sh": "file-sh.svg",
        "bash": "file-sh.svg",
        "zsh": "file-sh.svg",
        "fish": "file-sh.svg",
        "ksh": "file-sh.svg",
        "cmake": "file-cmake.svg",
        "json": "file-json.svg",
        "jsonc": "file-json.svg",
        "json5": "file-json.svg",
        "yaml": "file-yaml.svg",
        "yml": "file-yaml.svg",
        "js": "file-js.svg",
        "mjs": "file-js.svg",
        "cjs": "file-js.svg",
        "jsx": "file-js.svg",
        "ts": "file-ts.svg",
        "tsx": "file-ts.svg",
        "mts": "file-ts.svg",
        "cts": "file-ts.svg",
        "py": "file-py.svg",
        "pyi": "file-py.svg",
        "html": "file-html.svg",
        "htm": "file-html.svg",
        "xhtml": "file-html.svg",
        "css": "file-css.svg",
        "scss": "file-css.svg",
        "sass": "file-css.svg",
        "less": "file-css.svg",
        "svg": "file-image.svg",
        "png": "file-image.svg",
        "jpg": "file-image.svg",
        "jpeg": "file-image.svg",
        "gif": "file-image.svg",
        "webp": "file-image.svg",
        "bmp": "file-image.svg",
        "ico": "file-image.svg",
        "tif": "file-image.svg",
        "tiff": "file-image.svg"
    })

    function iconFileFor(name, dir, isExpanded) {
        if (dir)
            return isExpanded ? "folder-open.svg" : "folder.svg"

        const lower = String(name).toLowerCase()
        if (lower.length === 0)
            return "file.svg"

        // Скрытые git-файлы: .gitignore, .gitattributes, .gitmodules, .gitkeep.
        if (lower.indexOf(".git") === 0)
            return "file-git.svg"

        if (root.iconsByName.hasOwnProperty(lower))
            return root.iconsByName[lower]

        const dot = lower.lastIndexOf(".")
        const stem = dot > 0 ? lower.slice(0, dot) : lower
        // LICENSE.md и LICENSE.txt — лицензия, а не страница документации.
        if (stem === "license" || stem === "licence" || stem === "copying" || stem === "notice")
            return "file-license.svg"

        const ext = dot > 0 ? lower.slice(dot + 1) : ""
        if (root.iconsByExtension.hasOwnProperty(ext))
            return root.iconsByExtension[ext]

        // Неизвестное расширение — нейтральный лист: лучше серый значок,
        // чем чужая подсветка, которая соврёт про тип файла.
        return "file.svg"
    }

    source: "qrc:/icons/" + iconFile
    // Размер растеризации берём у самого элемента, а не «16 как в файле»
    // (тот же приём, что в ToolIcon): значки нарисованы на сетке 24×24, и
    // жёсткие 16 при элементе 14 px мылили контур. Пока размер не задан
    // (width = 0), sourceSize = 0 — это «в натуральную величину».
    sourceSize.width: width
    sourceSize.height: height
    // Размер задаёт вызывающий (Layout.preferredWidth в дереве): у Image
    // implicitWidth/implicitHeight — свойство только для чтения, оно
    // считается от содержимого картинки.
    fillMode: Image.PreserveAspectFit
    smooth: true
}
