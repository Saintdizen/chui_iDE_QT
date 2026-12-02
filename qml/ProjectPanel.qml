import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

Rectangle {
    id: panel
    color: Theme.panel

    property var controller: null
    property var treeModel: controller ? controller.fileTree : null

    property string selectedPath: ""
    property bool selectedIsDir: false

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Заголовок: имя проекта + обновить / новая папка
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 28
            color: Theme.panelAlt

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 4
                spacing: 2

                Label {
                    Layout.fillWidth: true
                    text: {
                        const p = panel.controller ? panel.controller.projectPath : ""
                        if (!p)
                            return qsTr("Нет проекта")
                        const i = p.lastIndexOf("/")
                        return i >= 0 ? (p.substring(i + 1) || p) : p
                    }
                    elide: Text.ElideMiddle
                    color: Theme.textDim
                    font.bold: true
                    font.pixelSize: 11
                    ToolTip.text: panel.controller ? panel.controller.projectPath : ""
                    ToolTip.visible: headerHover.hovered
                    ToolTip.delay: 700

                    HoverHandler { id: headerHover }
                }

                ToolButton {
                    text: "+"
                    font.pixelSize: 14
                    implicitWidth: 22
                    implicitHeight: 22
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
                    ToolTip.text: qsTr("Обновить")
                    ToolTip.visible: hovered
                    enabled: !!panel.treeModel && !!panel.controller
                    onClicked: if (panel.controller.projectPath)
                                   panel.controller.setProjectPath(panel.controller.projectPath)
                }
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Theme.border
            }
        }

        // Фильтр по имени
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

        // Дерево файлов
        TreeView {
            id: treeView
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: panel.treeModel
            // Прокси показывает весь диск; корень — папка проекта.
            rootIndex: panel.treeModel ? panel.treeModel.projectIndex : undefined
            boundsBehavior: Flickable.StopAtBounds
            selectionModel: ItemSelectionModel { model: panel.treeModel }

            // У TreeView нет currentIndex: текущая строка живёт в selectionModel
            function selectRow(r) {
                const idx = treeView.index(r, 0)
                if (idx)
                    treeView.selectionModel.setCurrentIndex(idx, ItemSelectionModel.ClearAndSelect)
            }

            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            delegate: Item {
                id: rowItem
                implicitHeight: 22
                implicitWidth: treeView.width

                required property bool isTreeNode
                required property int index
                required property bool expanded
                required property int hasChildren
                required property int depth

                // index в TreeView — номер строки; методы модели ждут QModelIndex.
                readonly property var qi: treeView.index(index, 0)
                readonly property bool isDir: panel.treeModel ? panel.treeModel.isDir(qi) : false
                readonly property string itemPath: panel.treeModel ? panel.treeModel.pathOf(qi) : ""
                readonly property bool current: {
                    const ci = treeView.selectionModel.currentIndex
                    return ci && ci.valid && ci === qi
                }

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

                    Label {
                        Layout.preferredWidth: 14
                        text: rowItem.isDir ? "\u25a0" : "\u25a1"
                        color: rowItem.isDir ? Theme.accent : Theme.textDim
                        font.pixelSize: 11
                    }

                    Label {
                        Layout.fillWidth: true
                        text: panel.treeModel ? panel.treeModel.nameOf(rowItem.qi) : ""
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

                TapHandler {
                    acceptedButtons: Qt.LeftButton
                    onTapped: treeView.selectRow(index)
                    onDoubleTapped: {
                        treeView.selectRow(index)
                        if (rowItem.isDir)
                            treeView.toggleExpanded(index)
                        else
                            panel.treeModel.activate(rowItem.qi)
                    }
                }

                TapHandler {
                    acceptedButtons: Qt.RightButton
                    onTapped: {
                        treeView.selectRow(index)
                        panel.selectedIndex = rowItem.qi
                        panel.selectedPath = rowItem.itemPath
                        panel.selectedIsDir = rowItem.isDir
                        contextMenu.popup()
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
                const idx = panel.selectedIndex
                if (idx)
                    panel.treeModel.activate(idx)
            }
        }
        MenuItem {
            text: qsTr("Показать в системе")
            enabled: !!panel.selectedPath
            onTriggered: {
                const idx = panel.treeModel.indexForPath(panel.selectedPath)
                if (idx)
                    panel.treeModel.openInSystem(idx)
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
                const idx = panel.treeModel.indexForPath(panel.selectedPath)
                if (idx)
                    panel.treeModel.removeItem(idx)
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
}