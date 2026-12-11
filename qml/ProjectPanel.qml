pragma ComponentBehavior: Bound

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
    // Ответ на действие панели («файл вне корня проекта»). Живёт недолго: это
    // объяснение, а не состояние дерева.
    property string note: ""
    // Срок жизни подсказки — свойство, а не литерал в таймере: тест не должен
    // ждать шесть секунд, чтобы проверить, что подсказка гаснет.
    property int noteTimeout: 6000

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Заголовок проводника убран: имя проекта живёт в главной шапке
        // по центру (Main.qml), а кнопки переехали в строку фильтра.

        // Фильтр по имени; справа от него — «новая папка» и «обновить».
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 6
            Layout.bottomMargin: 4
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            spacing: 4

            TextField {
                id: filterField
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignVCenter
                Layout.preferredHeight: 24
                placeholderText: qsTr("Фильтр по имени…")
                placeholderTextColor: Theme.placeholderText
                color: Theme.text
                font.pixelSize: 12
                selectByMouse: true
                leftPadding: 22
                rightPadding: 22
                topPadding: 0
                bottomPadding: 0
                verticalAlignment: TextInput.AlignVCenter
                onTextChanged: if (panel.treeModel) panel.treeModel.filterText = text

                // Контекстное меню — своё, в стиле окна.
                ContextMenu.menu: AppTextContextMenu { editor: filterField }

                // Базовый стиль рисует чёрный прямоугольник — фон даём сами,
                // как у прочих полей окна: surface + тонкая рамка, акцент в фокусе.
                background: Rectangle {
                    radius: Theme.radius
                    color: Theme.surface
                    border.width: 1
                    border.color: filterField.activeFocus ? Theme.accent : Theme.border
                }

                Label {
                    anchors.left: parent.left
                    anchors.leftMargin: 6
                    anchors.verticalCenter: parent.verticalCenter
                    text: "\u2315"
                    color: Theme.textDim
                    font.pixelSize: 12
                }

                ToolButton {
                    id: clearButton
                    anchors.right: parent.right
                    anchors.rightMargin: 2
                    anchors.verticalCenter: parent.verticalCenter
                    implicitWidth: 18
                    implicitHeight: 18
                    visible: filterField.text.length > 0
                    onClicked: filterField.text = ""
                    contentItem: Text {
                        text: "\u00d7"
                        font.pixelSize: 13
                        color: clearButton.hovered ? Theme.textHover : Theme.textDim
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: Theme.radiusSmall
                        color: clearButton.hovered ? Theme.control : "transparent"
                    }
                }
            }

            ToolButton {
                id: newFolderButton
                text: "+"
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
                contentItem: Text {
                    text: newFolderButton.text
                    font.pixelSize: 15
                    color: !newFolderButton.enabled ? Theme.textDisabled
                                                    : newFolderButton.hovered ? Theme.textHover : Theme.textSecondary
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: Theme.radius
                    color: newFolderButton.hovered && newFolderButton.enabled
                           ? Theme.control : "transparent"
                }
            }

            ToolButton {
                id: refreshButton
                text: "\u21bb"
                implicitWidth: 22
                implicitHeight: 22
                Layout.alignment: Qt.AlignVCenter
                ToolTip.text: qsTr("Обновить")
                ToolTip.visible: hovered
                enabled: !!panel.treeModel && !!panel.controller
                onClicked: {
                    if (panel.controller.projectPath)
                        panel.controller.setProjectPath(panel.controller.projectPath)
                    // Дерево и git — разные источники: «обновить» обновляет оба,
                    // иначе после ручной правки буква статуса отставала бы.
                    if (panel.treeModel)
                        panel.treeModel.refreshGitStatus()
                }
                contentItem: Text {
                    text: refreshButton.text
                    font.pixelSize: 13
                    color: !refreshButton.enabled ? Theme.textDisabled
                                                  : refreshButton.hovered ? Theme.textHover : Theme.textSecondary
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: Theme.radius
                    color: refreshButton.hovered && refreshButton.enabled
                           ? Theme.control : "transparent"
                }
            }
        }

        // Сводка git-статуса: «изменено 3 · новых 1». Строка занимает место
        // только когда есть что показать, — в чистом репозитории её нет.
        Label {
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.bottomMargin: 2
            visible: text.length > 0
            text: panel.treeModel ? panel.treeModel.gitSummary : ""
            color: Theme.warning
            font.pixelSize: 10
            elide: Text.ElideRight
            HoverHandler { id: gitSummaryHover }
            ToolTip.text: qsTr("Состояние рабочего дерева git")
            ToolTip.visible: gitSummaryHover.hovered && text.length > 0
        }

        // Подсказка панели: почему «показать в дереве» не вышло и что легло в
        // буфер после «копировать путь». Место — над деревом, где её видно и
        // без раскрытия строк.
        Label {
            objectName: "projectNote"
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.bottomMargin: 2
            visible: text.length > 0
            text: panel.note
            color: Theme.warning
            font.pixelSize: 10
            wrapMode: Text.Wrap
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

                // Свойства узла приходят из вида (TreeView их реифицирует).
                required property bool isTreeNode
                required property bool expanded
                required property int hasChildren
                required property int depth

                // Данные строки — ролями модели (см. FileTreeModel::roleNames):
                // fileName и filePath отдаёт QFileSystemModel, gitStatus и isDir
                // добавляет прокси. Индекс вида (TreeView.index)
                // здесь не годится: QFileSystemModel шлёт layoutChanged на
                // каждое изменение на диске, и в момент перестройки дерева
                // этот индекс указывал не на ту строку — делегат залипал на
                // чужом имени, и проводник показывал не тот каталог.
                required property string fileName
                required property string filePath
                required property bool isDir
                required property string gitStatus

                readonly property bool current: filePath.length > 0
                                                && filePath === panel.selectedPath

                // Подложка строки — пилюлей в стиле вкладок: скруглённая
                // и с отступом от кромок островка.
                Rectangle {
                    anchors.fill: parent
                    anchors.topMargin: 1
                    anchors.bottomMargin: 1
                    anchors.leftMargin: 4
                    anchors.rightMargin: 4
                    radius: Theme.radius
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

                    // Раскрывашка каталога — тот же значок, что в шапке
                    // карточки вызова (Chevron): линии, а не текстовый глиф,
                    // который в 9 px читался как точка.
                    Item {
                        Layout.preferredWidth: 12
                        Layout.fillHeight: true

                        Chevron {
                            anchors.centerIn: parent
                            visible: rowItem.isDir
                            implicitWidth: 10
                            implicitHeight: 10
                            expanded: rowItem.expanded
                            color: rowItem.current ? Theme.textSecondary
                                                   : Theme.textDim
                            // В переиспользуемых делегатах дерева поворот
                            // без анимации: строка может сменить состояние
                            // при переиспользовании, и значок не должен
                            // догонять чужой разворот.
                            duration: 0
                        }
                    }

                    // Значок по типу файла: цвет и глиф выбирает FileIcon
                    // (папка — своей иконкой, раскрытая — приоткрытой).
                    FileIcon {
                        Layout.preferredWidth: 14
                        Layout.preferredHeight: 14
                        fileName: rowItem.fileName
                        isDir: rowItem.isDir
                        expanded: rowItem.expanded
                    }

                    Label {
                        Layout.fillWidth: true
                        text: rowItem.fileName
                        color: rowItem.current ? Theme.textHover : Theme.text
                        font.pixelSize: 12
                        elide: Text.ElideRight
                        verticalAlignment: Text.AlignVCenter
                    }

                    // Git-статус: буква у файла, точка у каталога с изменениями
                    // внутри. * — не буква, а пометка «внутри есть что-то»:
                    // сам каталог git не отслеживает.
                    Label {
                        Layout.preferredWidth: 10
                        visible: rowItem.gitStatus.length > 0
                        text: rowItem.gitStatus === "*" ? "•" : rowItem.gitStatus
                        color: rowItem.gitStatus === "M" ? Theme.modified
                                                         : rowItem.gitStatus === "A" ? Theme.added
                                                                                     : rowItem.gitStatus === "D" ? Theme.deleted
                                                                                                                 : rowItem.gitStatus === "R" ? Theme.renamed
                                                                                                                                             : rowItem.gitStatus === "U" ? Theme.conflicted
                                                                                                                                                                         : Theme.textDim
                        font.pixelSize: 11
                        font.bold: true
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }

                HoverHandler { id: rowHover }

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onClicked: (m) => {
                        if (!rowItem.filePath.length)
                            return
                        panel.selectedPath = rowItem.filePath
                        panel.selectedIsDir = rowItem.isDir
                        // Индекс строки берём у модели по пути: у вида он
                        // живёт в пространстве видимых строк, и отдавать его
                        // в selectionModel нельзя — прокси падает в parent().
                        const sel = panel.treeModel.indexForPath(rowItem.filePath)
                        if (sel && sel.valid)
                            treeView.selectionModel.setCurrentIndex(sel,
                                                                    ItemSelectionModel.Select | ItemSelectionModel.Current)
                        if (m.button === Qt.RightButton)
                            contextMenu.popup()
                    }
                    onDoubleClicked: (m) => {
                        if (m.button !== Qt.LeftButton || !rowItem.filePath.length)
                            return
                        if (rowItem.hasChildren > 0)
                            treeView.toggleExpanded(rowItem.row)
                        else
                            panel.treeModel.activatePath(rowItem.filePath)
                    }
                }
            }
        }
    }

    // Контекстное меню — компоненты AppMenu* держат вид в стиле приложения
    AppMenu {
        id: contextMenu

        AppMenuItem {
            text: qsTr("Открыть")
            enabled: !!panel.selectedPath && !panel.selectedIsDir
            onTriggered: {
                // От пути: activatePath() не зависит от пространства индексов.
                if (panel.selectedPath)
                    panel.treeModel.activatePath(panel.selectedPath)
            }
        }
        AppMenuItem {
            text: qsTr("Показать в системе")
            enabled: !!panel.selectedPath
            onTriggered: {
                // Работаем от пути, а не от индекса: для пути вне корня проекта
                // indexForPath возвращает невалидный QModelIndex, и вызов молчал.
                if (panel.selectedPath)
                    panel.treeModel.openPathInSystem(panel.selectedPath)
            }
        }
        AppMenuSeparator {}
        // Копирование — сразу после просмотра: путь нужен чаще всего именно
        // затем, чтобы отдать его в терминал или в чат. Три формы — три
        // строки данных: текст и причину отказа считает C++ (PathText).
        AppMenuItem {
            objectName: "treeCopyPath"
            text: qsTr("Копировать путь")
            enabled: !!panel.selectedPath
            onTriggered: panel.copyPath("path")
        }
        AppMenuItem {
            objectName: "treeCopyRelative"
            text: qsTr("Копировать относительный путь")
            enabled: !!panel.selectedPath
            onTriggered: panel.copyPath("relative")
        }
        AppMenuItem {
            objectName: "treeCopyName"
            text: qsTr("Копировать имя")
            enabled: !!panel.selectedPath
            onTriggered: panel.copyPath("name")
        }
        AppMenuSeparator {}
        AppMenuItem {
            text: qsTr("Новая папка…")
            onTriggered: {
                newItemDialog.mode = "folder"
                newItemField.text = ""
                newItemDialog.open()
            }
        }
        AppMenuItem {
            text: qsTr("Новый файл…")
            onTriggered: {
                newItemDialog.mode = "file"
                newItemField.text = ""
                newItemDialog.open()
            }
        }
        AppMenuSeparator {}
        AppMenuItem {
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
        AppMenuItem {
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

    // Отладочный хук: CHUI_DEBUG_CTX=1 показывает контекстное меню на старте
    // (скриншот-тест стиля, мышью в offscreen-режиме не кликнуть).
    function openContextMenu() {
        contextMenu.popup()
    }

    // ------------------------------------------------------------------
    // «Показать в дереве» (Alt+F1)
    // ------------------------------------------------------------------
    // Раскрыть файл в дереве: папки-родители, строка и прокрутка к ней.
    // Какие папки раскрывать и можно ли вообще — решает модель (revealPlan):
    // ей видна ленивая загрузка QFileSystemModel и фильтр; вид только
    // раскрывает и прокручивает. Возвращает пустую строку при успехе и
    // причину отказа словами (она же уходит в подсказку панели).
    function revealPath(path) {
        if (!treeModel)
            return showNote(qsTr("Дерево ещё не готово"))
        let plan = treeModel.revealPlan(path)
        // Фильтр спрятал строку: раскрывать по отсечённому прокси-индексу
        // нечего — снимаем фильтр и считаем план заново. И у модели, и в поле:
        // поле могло быть пустым, а запрос — прийти извне, и тогда
        // onTextChanged не сработал бы.
        if (plan.ok && plan.filtered) {
            treeModel.filterText = ""
            filterField.text = ""
            plan = treeModel.revealPlan(path)
        }
        if (!plan.ok)
            return showNote(plan.reason)

        const idx = treeModel.indexForPath(plan.path)
        if (!idx || !idx.valid)
            return showNote(qsTr("Дерево ещё не знает этот путь"))

        // expandToIndex раскрывает всю цепочку родителей: expand(row) этого не
        // делает, и строка с закрытым родителем осталась бы невидимой.
        treeView.expandToIndex(idx)
        treeView.forceLayout()
        const row = treeView.rowAtIndex(idx)
        if (row >= 0)
            treeView.positionViewAtRow(row, TableView.Contain)
        treeView.selectionModel.setCurrentIndex(idx,
                                                ItemSelectionModel.ClearAndSelect)
        panel.selectedPath = plan.path
        panel.selectedIsDir = false
        panel.note = ""
        return ""
    }

    // ------------------------------------------------------------------
    // Копирование пути и имени
    // ------------------------------------------------------------------
    // Что именно легло в буфер (абсолютный путь, путь от корня проекта или
    // имя) решает C++: источников три — дерево, вкладка и палитра команд, —
    // и разные правила дали бы разные строки для одного и того же файла.
    // Корень проекта свой у дерева: панели не обязательно иметь контроллер.
    // Подсказка показывает и текст, и причину отказа словами.
    function copyPath(form) {
        if (!panel.selectedPath)
            return showNote(qsTr("Копировать нечего: строка не выбрана"))
        const root = panel.treeModel ? panel.treeModel.rootPath : ""
        const result = ClipboardHelper.copyPath(panel.selectedPath, form, root)
        return showNote(result.ok ? qsTr("Скопировано: %1").arg(result.text) : result.reason)
    }

    // Подсказка гаснет сама: иначе «файл вне корня» висело бы вечно.
    function showNote(text) {
        panel.note = text
        noteTimer.restart()
        return text
    }

    Timer {
        id: noteTimer
        interval: panel.noteTimeout
        onTriggered: panel.note = ""
    }

    // Диалоги
    AppDialog {
        id: newItemDialog
        property string mode: "folder"
        title: mode === "folder" ? qsTr("Новая папка") : qsTr("Новый файл")
        width: 340
        acceptText: qsTr("Создать")
        acceptEnabled: newItemField.text.trim().length > 0

        onOpened: newItemField.forceActiveFocus()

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

        AppTextField {
            id: newItemField
            width: parent.width
            placeholderText: newItemDialog.mode === "folder" ? qsTr("имя папки")
                                                             : qsTr("имя файла")
            onAccepted: if (newItemDialog.acceptEnabled)
                            newItemDialog.accept()
        }
    }

    AppDialog {
        id: renameDialog
        property string originalPath: ""
        title: qsTr("Переименовать")
        width: 340
        acceptText: qsTr("Переименовать")
        acceptEnabled: renameField.text.trim().length > 0

        onOpened: {
            renameField.forceActiveFocus()
            renameField.selectAll()
        }

        onAccepted: {
            const idx = panel.treeModel.indexForPath(originalPath)
            const name = renameField.text.trim()
            if (idx && name.length)
                panel.treeModel.rename(idx, name)
        }

        AppTextField {
            id: renameField
            width: parent.width
            onAccepted: if (renameDialog.acceptEnabled)
                            renameDialog.accept()
        }
    }

    AppDialog {
        id: deleteDialog
        property string targetPath: ""
        property bool targetIsDir: false

        title: qsTr("Удалить")
        width: 400
        danger: true
        acceptText: qsTr("Удалить")

        // Удаление необратимо — никакого "просто спросим для вида".
        // Для папки отдельно предупреждаем: removeRecursively снесёт всё внутри.
        onOpened: {
            const p = panel.selectedPath
            if (p)
                targetIsDir = panel.treeModel.isDir(panel.treeModel.indexForPath(p))
        }

        onAccepted: {
            const p = targetPath
            if (p)
                panel.treeModel.removeItem(panel.treeModel.indexForPath(p))
        }

        Label {
            width: parent.width
            wrapMode: Text.Wrap
            color: Theme.textSecondary
            font.pixelSize: Theme.fontSize - 1
            lineHeight: 1.25
            text: deleteDialog.targetIsDir
                ? qsTr("Удалить папку «%1» со всем содержимым? Отменить это будет нельзя.").arg(
                      deleteDialog.targetPath.split("/").pop())
                : qsTr("Удалить файл «%1»? Отменить это будет нельзя.").arg(
                      deleteDialog.targetPath.split("/").pop())
        }
    }
}