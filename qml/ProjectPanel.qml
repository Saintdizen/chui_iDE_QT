import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

Rectangle {
    id: panel
    // Фон даёт островок; панель лишь лежит поверх него.
    color: "transparent"

    property var controller: null
    property var treeModel: controller ? controller.fileTree : null

    property string selectedPath: ""
    property bool selectedIsDir: false

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Заголовок проводника убран: имя проекта живёт в главной шапке
        // по центру (Main.qml), а кнопки переехали в строку фильтра.

        // Фильтр по имени; справа от него — «новая папка» и «обновить».
        RowLayout {
            Layout.fillWidth: true
            spacing: 2

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 30
                color: Theme.panel

                TextField {
                id: filterField
                anchors.fill: parent
                anchors.margins: 4
                placeholderText: qsTr("Фильтр по имени…")
                font.pixelSize: 12
                selectByMouse: true
                leftPadding: 22
                rightPadding: 22
                onTextChanged: if (panel.treeModel) panel.treeModel.filterText = text

                Label {
                    anchors.left: parent.left
                    anchors.leftMargin: 6
                    anchors.verticalCenter: parent.verticalCenter
                    text: "\u2315"
                    color: Theme.textDim
                    font.pixelSize: 12
                    visible: !filterField.text.length
                }

                ToolButton {
                    anchors.right: parent.right
                    anchors.rightMargin: 1
                    anchors.verticalCenter: parent.verticalCenter
                    implicitWidth: 20
                    implicitHeight: 20
                    text: "\u00d7"
                    font.pixelSize: 12
                    visible: filterField.text.length > 0
                    onClicked: filterField.text = ""
                }
            }
            }

            ToolButton {
                text: "+"
                font.pixelSize: 14
                implicitWidth: 22
                implicitHeight: 22
                Layout.alignment: Qt.AlignVCenter
                ToolTip.text: qsTr("Новая папка")
                ToolTip.visible: hovered
                enabled: !!panel.treeModel && !!panel.controller && !!panel.controller.projectPath
                onClicked: {
                    panel.selectedPath = ""
                    panel.selectedIsDir = true
                    newItemDialog.mode = "folder"
                    newItemField.text = ""
                    newItemDialog.open()
                }
            }

            ToolButton {
                text: "\u21bb"
                font.pixelSize: 13
                implicitWidth: 22
                implicitHeight: 22
                Layout.alignment: Qt.AlignVCenter
                ToolTip.text: qsTr("Обновить")
                ToolTip.visible: hovered
                enabled: !!panel.treeModel && !!panel.controller
                onClicked: if (panel.controller.projectPath)
                               panel.controller.setProjectPath(panel.controller.projectPath)
            }
        }

        // Дерево файлов
        TreeView {
            id: treeView
            objectName: "treeView"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: panel.treeModel
            // FileTreeModel отдаёт одну колонку (columnCount = 1), так что
            // columnWidthProvider не нужен — он лишь ломал ширину строки.

            // Прокси показывает весь диск; корень — папка проекта.
            rootIndex: panel.treeModel ? panel.treeModel.projectIndex : undefined
            boundsBehavior: Flickable.StopAtBounds
            // selectionModel создаёт сам TreeView (или QML-овый): вручную
            // built index + setCurrentIndex на СВОЕЙ selectionModel давал
            // несогласованную пару индексов и ронял прокси в parent().
            selectionModel: ItemSelectionModel { model: panel.treeModel }

            // У TreeView нет currentIndex: текущая строка живёт в selectionModel.
            // index(r, 0) берётся у ВИДА (он учитывает rootIndex), а не
            // собирается руками — иначе выбор летит не туда.
            function selectRow(r) {
                const idx = treeView.index(r, 0)
                if (idx && idx.valid)
                    treeView.selectionModel.setCurrentIndex(idx, ItemSelectionModel.ClearAndSelect)
            }

            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            delegate: Item {
                id: rowItem
                // TreeView требует implicitWidth > 0, иначе ширина контента схлопывается.
                // Ширину берём по вьюпорту, высоту строки — фиксированную.
                implicitWidth: treeView.width
                implicitHeight: 22
                required property int row
                required property int column

                // Свойства узла приходят из модели (TreeView их реифицирует).
                required property bool isTreeNode
                required property bool expanded
                required property int hasChildren
                required property int depth

                // Модель-индекс узла. TreeView.index(row, 0) строится от
                // rootIndex, а видимые строки нумеруются тем же порядком,
                // поэтому индекс верен для любой вложенности.
                readonly property var qi: treeView.index(row, 0)

                // indexPath строится ОТ rootIndex, а visible-строки TreeView
                // нумеруются тоже от него, — поэтому индекс корректен для любого
                // уровня вложенности. Колонка всегда 0: модель одно­колоночная.
                readonly property var info: panel.treeModel && qi && qi.valid
                    ? panel.treeModel.rowInfo(qi)
                    : ({ valid: false, isDir: false, path: "", name: "" })
                readonly property bool isDir: info.valid ? info.isDir : false
                readonly property string itemPath: info.valid ? info.path : ""
                readonly property string name: info.valid ? info.name : ""
                readonly property bool current: info.valid && info.path.length > 0
                                                 && info.path === panel.selectedPath

                Rectangle {
                    anchors.fill: parent
                    color: rowItem.current ? Theme.selection
                         : (rowHover.hovered ? Theme.hover : "transparent")
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 2
                    anchors.rightMargin: 6
                    spacing: 4

                    Item {
                        Layout.preferredWidth: rowItem.depth * 14
                        Layout.fillHeight: true
                    }

                    Item {
                        Layout.preferredWidth: 12
                        Layout.fillHeight: true

                        Label {
                            anchors.centerIn: parent
                            visible: rowItem.isDir
                            text: rowItem.expanded ? "\u25be" : "\u25b8"
                            color: Theme.textDim
                            font.pixelSize: 9
                        }
                    }

                    Image {
                        Layout.preferredWidth: 14
                        Layout.preferredHeight: 14
                        source: rowItem.isDir ? "qrc:/icons/folder.svg" : "qrc:/icons/file.svg"
                        fillMode: Image.PreserveAspectFit
                        smooth: true
                    }

                    Label {
                        Layout.fillWidth: true
                        text: rowItem.name
                        color: Theme.text
                        font.pixelSize: 12
                        elide: Text.ElideRight
                        verticalAlignment: Text.AlignVCenter
                    }

                    Label {
                        Layout.preferredWidth: 54
                        text: (rowItem.isDir || !panel.treeModel) ? "" : panel.treeModel.sizeText(rowItem.qi)
                        color: Theme.textDim
                        font.pixelSize: 10
                        horizontalAlignment: Text.AlignRight
                    }
                }

                HoverHandler { id: rowHover }

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onClicked: (m) => {
                        if (!rowItem.info.valid)
                            return
                        panel.selectedPath = rowItem.info.path
                        panel.selectedIsDir = rowItem.info.isDir
                        // rowItem.qi НЕЛЬЗЯ отдавать в selectionModel: TreeView
                        // с rootIndex строит индексы в пространстве видимых строк,
                        // их model() — не прокси, и .valid про это не говорит.
                        // setCurrentIndex принимает такой индекс за настоящий и
                        // падает в QSortFilterProxyModel::parent(). Путь известен
                        // из rowInfo — берём свежий индекс у модели по нему.
                        const sel = panel.treeModel.indexForPath(rowItem.info.path)
                        if (sel && sel.valid)
                            treeView.selectionModel.setCurrentIndex(sel,
                                ItemSelectionModel.Select | ItemSelectionModel.Current)
                        if (m.button === Qt.RightButton)
                            contextMenu.popup()
                    }
                    onDoubleClicked: (m) => {
                        if (m.button !== Qt.LeftButton || !rowItem.info.valid)
                            return
                        if (rowItem.hasChildren > 0)
                            treeView.toggleExpanded(row)
                        else
                            panel.treeModel.activatePath(rowItem.info.path)
                    }
                }
            }
        }
    }

    // Контекстное меню
    Menu {
        id: contextMenu

        MenuItem {
            text: qsTr("Открыть")
            enabled: !!panel.selectedPath && !panel.selectedIsDir
            onTriggered: {
                // От пути: activatePath() не зависит от пространства индексов.
                if (panel.selectedPath)
                    panel.treeModel.activatePath(panel.selectedPath)
            }
        }
        MenuItem {
            text: qsTr("Показать в системе")
            enabled: !!panel.selectedPath
            onTriggered: {
                // Работаем от пути, а не от индекса: для пути вне корня проекта
                // indexForPath возвращает невалидный QModelIndex, и вызов молчал.
                if (panel.selectedPath)
                    panel.treeModel.openPathInSystem(panel.selectedPath)
            }
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("Новая папка…")
            onTriggered: {
                newItemDialog.mode = "folder"
                newItemField.text = ""
                newItemDialog.open()
            }
        }
        MenuItem {
            text: qsTr("Новый файл…")
            onTriggered: {
                newItemDialog.mode = "file"
                newItemField.text = ""
                newItemDialog.open()
            }
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("Переименовать…")
            enabled: !!panel.selectedPath
            onTriggered: {
                const idx = panel.treeModel.indexForPath(panel.selectedPath)
                if (!idx)
                    return
                renameDialog.originalPath = panel.selectedPath
                renameField.text = panel.treeModel.nameOf(idx)
                renameDialog.open()
            }
        }
        MenuItem {
            text: qsTr("Удалить")
            enabled: !!panel.selectedPath
            onTriggered: {
                if (!panel.selectedPath)
                    return
                deleteDialog.targetPath = panel.selectedPath
                deleteDialog.open()
            }
        }
    }

    // Диалоги
    Dialog {
        id: newItemDialog
        property string mode: "folder"
        title: mode === "folder" ? qsTr("Новая папка") : qsTr("Новый файл")
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        anchors.centerIn: Overlay.overlay
        width: 320

        onAccepted: {
            const base = (panel.selectedIsDir && panel.selectedPath.length)
                       ? panel.selectedPath
                       : (panel.controller ? panel.controller.projectPath : "")
            const idx = panel.treeModel.indexForPath(base)
            const name = newItemField.text.trim()
            if (!idx || !name.length)
                return
            if (mode === "folder")
                panel.treeModel.createFolder(idx, name)
            else
                panel.treeModel.createFile(idx, name)
        }

        TextField {
            id: newItemField
            anchors.fill: parent
            placeholderText: newItemDialog.mode === "folder" ? qsTr("имя папки")
                                                             : qsTr("имя файла")
            selectByMouse: true
        }
    }

    Dialog {
        id: renameDialog
        property string originalPath: ""
        title: qsTr("Переименовать")
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        anchors.centerIn: Overlay.overlay
        width: 320

        onAccepted: {
            const idx = panel.treeModel.indexForPath(originalPath)
            const name = renameField.text.trim()
            if (idx && name.length)
                panel.treeModel.rename(idx, name)
        }

        TextField {
            id: renameField
            anchors.fill: parent
            selectByMouse: true
        }
    }

    Dialog {
        id: deleteDialog
        property string targetPath: ""
        property bool targetIsDir: false

        title: qsTr("Удалить")
        modal: true
        anchors.centerIn: parent
        standardButtons: Dialog.DialogButtonBox.Cancel

        // Удаление необратимо — никакого "просто спросим для вида".
        // Для папки отдельно предупреждаем: removeRecursively снесёт всё внутри.
        onOpened: {
            const p = panel.selectedPath
            if (p)
                targetIsDir = panel.treeModel.isDir(panel.treeModel.indexForPath(p))
        }

        // Ширину задаём явно: implicitWidth от contentItem/header обходит
        // друг друга через Fusion Dialog -> binding loop.
        width: 400

        contentItem: Column {
            spacing: 10
            Label {
                width: 360
                wrapMode: Text.Wrap
                text: deleteDialog.targetIsDir
                    ? qsTr("Удалить папку «%1» со всем содержимым? Отменить это будет нельзя.").arg(
                          deleteDialog.targetPath.split("/").pop())
                    : qsTr("Удалить файл «%1»? Отменить это будет нельзя.").arg(
                          deleteDialog.targetPath.split("/").pop())
            }
        }

        footer: DialogButtonBox {
            Button {
                text: qsTr("Удалить")
                highlighted: true
                onClicked: {
                    const p = deleteDialog.targetPath
                    deleteDialog.close()
                    if (p)
                        panel.treeModel.removeItem(panel.treeModel.indexForPath(p))
                }
            }
            Button {
                text: qsTr("Отмена")
                onClicked: deleteDialog.close()
            }
        }
    }
}