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

    // «Открыть терминал в папке»: панель не знает про вкладки терминала —
    // оболочку поднимает Main, которому эта панель и принадлежит.
    signal terminalRequested(string directory)
    // «Искать в этой папке»: панель поиска живёт рядом в том же островке, но
    // областью занимается Main — он её и открывает.
    signal searchInFolderRequested(string directory)

    // Каталог для терминала: выбранная папка — сама, у файла — его папка.
    function folderOf(path, isDir) {
        if (!path.length || isDir)
            return path
        const slash = path.lastIndexOf("/")
        return slash > 0 ? path.substring(0, slash) : path
    }

    property string selectedPath: ""
    property bool selectedIsDir: false
    // Выбор строк: текущая (selectedPath) — та, на которой стоит каретка,
    // selectedPaths — весь выбор для Ctrl/Shift и пакетных операций.
    property var selectedPaths: []
    // Якорь диапазона Shift: от него до щёлкнутой строки.
    property string selectionAnchor: ""
    readonly property int selectionCount: selectedPaths.length
    // Ответ на действие панели («файл вне корня проекта»). Живёт недолго: это
    // объяснение, а не состояние дерева.
    property string note: ""
    // Срок жизни подсказки — свойство, а не литерал в таймере: тест не должен
    // ждать шесть секунд, чтобы проверить, что подсказка гаснет.
    property int noteTimeout: 6000
    // Высота строки дерева: одна на весь вид. По ней же считается первая
    // видимая строка при запоминании прокрутки — строки в дереве ровные.
    readonly property int rowHeight: 22

    // Состояние дерева (раскрытие, выбор, прокрутка) уходит в tree.json с
    // задержкой; ключ в файле — корень проекта, поэтому раскрытие второго
    // проекта не стирает первый (см. TreeState).
    property bool treeDirty: false
    property string lastTreeState: ""
    // Очередь раскрытия при восстановлении: QFileSystemModel грузит каталоги в
    // фоне, и путь появляется в модели не сразу.
    property var restoreQueue: []
    property string restoreSelected: ""
    property int restoreScrollRow: -1
    // Восстановление раскрытия: сколько тиков подряд не было прогресса и до
    // какого срока вообще ждём. Счётчик шагов не годится: пока QFileSystemModel
    // грузит каталоги в фоне, шаги уходят впустую, и жёсткий предел в 40 шагов
    // (≈5 с) сдавался раньше, чем путь появлялся в модели, — дерево оставалось
    // не таким, каким его оставили.
    property int restoreIdle: 0
    // Сколько тиков подряд ждём один и тот же путь: пропавшая папка не должна
    // держать очередь раскрытия.
    property int restoreStuck: 0
    property double restoreDeadline: 0
    readonly property string stateRoot: treeModel ? treeModel.rootPath : ""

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

            // «Есть несохранённое»: сводное число по открытым вкладкам.
            // Заголовка у панели нет (его место занял фильтр), поэтому отметка
            // стоит рядом с полем — на той же строке, где ждут взгляда.
            Label {
                id: unsavedMark
                objectName: "unsavedMark"
                readonly property int unsaved: panel.controller && panel.controller.documents
                                               ? panel.controller.documents.modifiedCount : 0
                visible: unsaved > 0
                Layout.alignment: Qt.AlignVCenter
                text: "\u25cf " + unsaved
                color: Theme.warning
                font.pixelSize: 11
                HoverHandler { id: unsavedHover }
                ToolTip.text: unsavedMark.unsaved === 1
                              ? qsTr("Есть несохранённое в 1 вкладке")
                              : qsTr("Есть несохранённое в %1 вкладках").arg(unsavedMark.unsaved)
                ToolTip.visible: unsavedHover.hovered && unsavedMark.visible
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
                    // Выбор НЕ сбрасываем: иначе «+» создаёт папку в корне,
                    // хотя в дереве выбрана папка (или файл) — рядом с ней и ждут.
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
                    // Дерево и git — разные источники: «обновить» трогает оба.
                    // Через setProjectPath того же пути не работает: тот молчит,
                    // если корень не изменился.
                    if (panel.treeModel)
                        panel.treeModel.refresh()
                    panel.treeDirty = true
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

        // Фильтр остановился на бюджете обхода: совпадение в глубине есть,
        // а строки нет. Молчать нельзя — человек ищет и не находит.
        Label {
            objectName: "filterTruncatedNote"
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.bottomMargin: 2
            visible: !!panel.treeModel && panel.treeModel.filterTruncated
                     && panel.treeModel.filterText.length > 0
            text: qsTr("Показаны не все совпадения: фильтр остановился на бюджете обхода (глубина 8 или 2000 записей)")
            color: Theme.textDim
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }

        // Строки ушли с прежнего места — удалением в корзину или переносом:
        // одна кнопка возвращает их обратно. Запись одна на оба действия
        // (см. FileTreeModel::undoKind), поэтому «Вернуть» всегда про последнее.
        RowLayout {
            objectName: "undoRow"
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.bottomMargin: 2
            spacing: 6
            visible: !!panel.treeModel && panel.treeModel.undoCount > 0
            Label {
                objectName: "undoLabel"
                Layout.fillWidth: true
                text: {
                    if (!panel.treeModel || panel.treeModel.undoCount < 1)
                        return ""
                    const moved = panel.treeModel.undoKind === "move"
                    const count = panel.treeModel.undoCount
                    if (count > 1)
                        return moved ? qsTr("Перенесено строк: %1").arg(count)
                                     : qsTr("Удалено в корзину строк: %1").arg(count)
                    const name = panel.treeModel.undoPath.split("/").pop()
                    return moved ? qsTr("Перенесено: %1").arg(name)
                                 : qsTr("Удалено в корзину: %1").arg(name)
                }
                color: Theme.textDim
                font.pixelSize: 10
                elide: Text.ElideMiddle
            }
            AppButton {
                objectName: "undoButton"
                text: qsTr("Вернуть")
                onClicked: {
                    if (panel.treeModel)
                        panel.treeModel.undoLast()
                }
            }
        }

        // Мультивыбор: сколько строк заберёт пакетная операция (Delete,
        // «копировать пути»). Одна строка — обычный выбор, молчим.
        Label {
            objectName: "selectionNote"
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.bottomMargin: 2
            visible: panel.selectedPaths.length > 1
            text: qsTr("Выбрано строк: %1").arg(panel.selectedPaths.length)
            color: Theme.textDim
            font.pixelSize: 10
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
        AppTreeView {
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
            // Клавиатура: Enter, F2, Delete и Shift+F10 — те же действия, что
            // в контекстном меню, без мыши. Стрелки и раскрытие — свои у
            // TreeView. Фокус берётся кликом, а не при загрузке: иначе он
            // увёл бы его у редактора на старте.
            activeFocusOnTab: true
            Keys.onPressed: (e) => {
                // Любая клавиша в дереве может раскрыть или свернуть строку
                // (стрелки обрабатывает сам TreeView) — состояние стало другим.
                panel.treeDirty = true
                if (e.key === Qt.Key_Return || e.key === Qt.Key_Enter) {
                    panel.activateSelected()
                    e.accepted = true
                } else if (e.key === Qt.Key_F2) {
                    panel.openRenameDialog()
                    e.accepted = true
                } else if (e.key === Qt.Key_Delete) {
                    panel.openDeleteDialog()
                    e.accepted = true
                } else if (e.key === Qt.Key_Menu
                           || (e.key === Qt.Key_F10 && (e.modifiers & Qt.ShiftModifier))) {
                    contextMenu.popup()
                    e.accepted = true
                }
            }

            // У TreeView нет currentIndex: текущая строка живёт в selectionModel.
            // index(r, 0) берётся у ВИДА (он учитывает rootIndex), а не
            // собирается руками — иначе выбор летит не туда.
            function selectRow(r) {
                const idx = treeView.index(r, 0)
                if (idx && idx.valid)
                    treeView.selectionModel.setCurrentIndex(idx, ItemSelectionModel.ClearAndSelect)
            }

            ScrollBar.vertical: AppScrollBar { }

            // Раскрытие и прокрутка — повод запомнить состояние: отдельных
            // сигналов expand/collapse у TreeView до 6.6 нет, а эти два
            // свойства меняются ровно тогда, когда дерево стало другим.
            onRowsChanged: panel.treeDirty = true
            onContentYChanged: panel.treeDirty = true

            // Приём перетаскивания — один на всё дерево: цель считается по
            // строке под курсором (папка — она сама, файл — его каталог,
            // пустое место — корень проекта). Так корень тоже доступен, и не
            // нужен приёмник в каждой строке.
            DropArea {
                objectName: "treeDropArea"
                // Размер — привязками, а не anchors.fill: parent: родитель — сам
                // TreeView (Flickable), и высоту ребёнку он не считает.
                x: 0
                y: 0
                width: treeView.width
                height: treeView.height
                onEntered: (drag) => {
                    drag.accepted = panel.acceptsDrop(drag)
                    // Чужие файлы — всегда копия, а не перенос: оригинал
                    // остаётся там, откуда его притащили.
                    if (drag.accepted && drag.hasUrls === true
                            && !(drag.source && drag.source.chuiPaths === true))
                        drag.accept(Qt.CopyAction)
                }
                onDropped: (drop) => panel.dropAt(drop)

                // Куда ляжет строка — видно до отпускания кнопки.
                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 1
                    radius: Theme.radius
                    color: "transparent"
                    border.width: 1
                    border.color: Theme.selection
                    visible: parent.containsDrag
                }
            }

            delegate: Item {
                id: rowItem
                // TreeView требует implicitWidth > 0, иначе ширина контента схлопывается.
                // Ширину берём по вьюпорту, высоту строки — фиксированную.
                implicitWidth: treeView.width
                implicitHeight: panel.rowHeight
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
                // Выбранная строка (мультивыбор): подсвечиваем весь выбор, а
                // не только ту, где стоит каретка.
                readonly property bool picked: panel.isSelected(filePath)

                // Подложка строки — пилюлей в стиле вкладок: скруглённая
                // и с отступом от кромок островка.
                Rectangle {
                    anchors.fill: parent
                    anchors.topMargin: 1
                    anchors.bottomMargin: 1
                    anchors.leftMargin: 4
                    anchors.rightMargin: 4
                    radius: Theme.radius
                    color: rowItem.picked ? Theme.selection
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
                        font.variableAxes: Theme.boldAxes
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }

                HoverHandler { id: rowHover }

                // Источник перетаскивания: строка тянет весь выбор (Ctrl+клик по
                // нескольким строкам — это пачка). Элемент невидим: Drag требует
                // источник, а «едет» за курсором он сам.
                Item {
                    id: dragSource
                    width: 1
                    height: 1
                    // Что тянут — строка на путь. Приёмник берёт это отсюда
                    // (drop.source): DragEvent в QML не отдаёт содержимое mimeData.
                    property string dragPaths: ""
                    // Свой признак: чужой текст, брошенный на дерево, — не пути.
                    property bool chuiPaths: true
                    Drag.active: rowMouse.drag.active
                    Drag.hotSpot: Qt.point(0, 0)
                    // Без Ctrl — перенос, с Ctrl — копия: так решает Qt при
                    // отпускании (см. drop.action).
                    Drag.supportedActions: Qt.CopyAction | Qt.MoveAction
                    Drag.mimeData: ({ "text/plain": dragSource.dragPaths })
                    // Прокси уехал за курсором — вернуть его на место, иначе
                    // следующее перетаскивание начнётся со сдвигом.
                    Drag.onActiveChanged: {
                        if (!Drag.active) {
                            dragSource.x = 0
                            dragSource.y = 0
                        }
                    }
                }

                MouseArea {
                    id: rowMouse
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    // Порог, чтобы щелчок не превращался в перетаскивание.
                    drag.threshold: 8
                    drag.target: dragSource
                    onPressed: (m) => {
                        // Тянется весь выбор, поэтому строка под курсором сначала
                        // в него попадает.
                        if (m.button === Qt.LeftButton && rowItem.filePath.length
                                && !panel.isSelected(rowItem.filePath))
                            panel.selectRow(0, rowItem.filePath, rowItem.isDir)
                        dragSource.dragPaths = rowItem.filePath.length
                                ? panel.dragPayload(rowItem.filePath) : ""
                    }
                    onClicked: (m) => {
                        if (!rowItem.filePath.length)
                            return
                        // Клик по строке отдаёт фокус дереву: без этого стрелки
                        // и F2/Delete после мыши уходили в поле фильтра.
                        treeView.forceActiveFocus()
                        panel.treeDirty = true
                        // Правый щелчок по невыбранной строке сначала делает её
                        // текущей: меню иначе работало бы с чужим выбором.
                        if (m.button === Qt.RightButton && !panel.isSelected(rowItem.filePath))
                            panel.selectRow(0, rowItem.filePath, rowItem.isDir)
                        else if (m.button !== Qt.RightButton)
                            panel.selectRow(m.modifiers, rowItem.filePath, rowItem.isDir)
                        if (m.button === Qt.RightButton)
                            contextMenu.popup()
                    }
                    onDoubleClicked: (m) => {
                        if (m.button !== Qt.LeftButton || !rowItem.filePath.length)
                            return
                        panel.treeDirty = true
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
        AppMenuItem {
            objectName: "treeTerminal"
            text: qsTr("Открыть терминал в папке")
            enabled: !!panel.selectedPath
            onTriggered: panel.terminalRequested(panel.folderOf(panel.selectedPath,
                                                                panel.selectedIsDir))
        }
        // Поиск не по всему проекту, а по выбранной папке (у файла — по его
        // каталогу): панель поиска открывается с этой областью.
        AppMenuItem {
            objectName: "treeSearchHere"
            text: qsTr("Искать в этой папке")
            enabled: !!panel.selectedPath
            onTriggered: panel.searchInFolderRequested(panel.folderOf(panel.selectedPath,
                                                                      panel.selectedIsDir))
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
            onTriggered: panel.openNewItem("folder")
        }
        AppMenuItem {
            text: qsTr("Новый файл…")
            onTriggered: panel.openNewItem("file")
        }
        AppMenuSeparator {}
        AppMenuItem {
            text: qsTr("Переименовать…")
            enabled: !!panel.selectedPath
            onTriggered: panel.openRenameDialog()
        }
        AppMenuItem {
            text: qsTr("Удалить")
            enabled: !!panel.selectedPath
            onTriggered: panel.openDeleteDialog()
        }
    }

    // Отладочный хук: CHUI_DEBUG_CTX=1 показывает контекстное меню на старте
    // (скриншот-тест стиля, мышью в offscreen-режиме не кликнуть).
    function openContextMenu() {
        contextMenu.popup()
    }

    // ------------------------------------------------------------------
    // Выбор строк (Ctrl — точечно, Shift — диапазон)
    // ------------------------------------------------------------------
    function isSelected(path) {
        return path.length > 0 && panel.selectedPaths.indexOf(path) >= 0
    }

    // Пути видимых строк сверху вниз: диапазон Shift считается по ним, а не
    // по индексам модели — раскрытые строки живут в виде, не в прокси.
    function visiblePaths() {
        const out = []
        if (!panel.treeModel)
            return out
        const rows = treeView.rows
        for (let r = 0; r < rows; ++r) {
            const idx = treeView.index(r, 0)
            if (!idx || !idx.valid)
                continue
            const info = panel.treeModel.rowInfo(idx)
            if (info && info.valid && info.path.length)
                out.push(info.path)
        }
        return out
    }

    // Щелчок по строке: Ctrl переключает одну, Shift берёт диапазон от якоря,
    // обычный — одна строка. selectionModel держим на текущей: по ней работают
    // клавиши и прокрутка дерева.
    function selectRow(modifiers, path, isDir) {
        if (!path.length)
            return
        let list
        if (modifiers & Qt.ControlModifier) {
            list = panel.selectedPaths.slice()
            const at = list.indexOf(path)
            if (at >= 0)
                list.splice(at, 1)
            else
                list.push(path)
        } else if ((modifiers & Qt.ShiftModifier) && panel.selectionAnchor.length) {
            const all = panel.visiblePaths()
            const from = all.indexOf(panel.selectionAnchor)
            const to = all.indexOf(path)
            if (from >= 0 && to >= 0) {
                list = all.slice(Math.min(from, to), Math.max(from, to) + 1)
            } else {
                list = [path]
            }
        } else {
            list = [path]
            panel.selectionAnchor = path
        }

        // Текущая строка — та, по которой щёлкнули: по ней Enter/F2/Delete.
        const current = list.indexOf(path) >= 0
        panel.selectedPaths = list
        panel.selectedPath = current ? path : (list[0] || "")
        // Признак папки — у ТЕКУЩЕЙ строки, а не у щёлкнутой: после Ctrl-снятия
        // текущей становится другая, и isDir снятой строки увёл бы «Новый файл»
        // не в ту папку. У оставшейся спрашиваем модель, у щёлкнутой он есть.
        if (current) {
            panel.selectedIsDir = isDir
        } else if (panel.selectedPath.length && panel.treeModel) {
            panel.selectedIsDir = panel.treeModel.rowInfoByPath(panel.selectedPath).isDir === true
        } else {
            panel.selectedIsDir = false
        }

        const sel = panel.treeModel.indexForPath(path)
        if (sel && sel.valid) {
            treeView.selectionModel.setCurrentIndex(sel,
                                                    ItemSelectionModel.Select | ItemSelectionModel.Current)
        }
    }

    // ------------------------------------------------------------------
    // Перетаскивание строк (drag&drop)
    // ------------------------------------------------------------------
    // Что тянет строка: весь выбор, а не только она. Приёмник читает это из
    // drop.source — DragEvent в QML не отдаёт содержимое mimeData.
    function dragPayload(path) {
        const paths = (panel.isSelected(path) && panel.selectedPaths.length)
              ? panel.selectedPaths
              : (path.length ? [path] : [])
        return paths.join("\n")
    }

    // Принимаем своё перетаскивание (у него есть chuiPaths) и файлы из
    // системного менеджера: у чужих событий источника нет, зато есть список
    // url — QML DragEvent не отдаёт mimeData, но urls и hasUrls у него есть.
    // Текст без файлов (строка из чужого окна) — не наш: его не копируют в
    // проект.
    function acceptsDrop(drag) {
        if (drag.source && drag.source.chuiPaths === true)
            return true
        return drag.hasUrls === true && !!panel.treeModel
                && panel.treeModel.localDropPaths(drag.urls).length > 0
    }

    // Куда ляжет строка: папка — она сама, файл — его каталог, пустое место
    // под строками — корень проекта (в него тоже надо уметь перетащить).
    function dropTargetAt(y) {
        if (!panel.treeModel)
            return ""
        const root = panel.treeModel.rootPath
        // Строку ищем по координате, а не по делегату: делегаты
        // переиспользуются, и их индексы в момент броска уже чужие.
        const cell = treeView.cellAtPosition(4, y)
        if (!cell || cell.y < 0 || cell.y >= treeView.rows)
            return root
        const idx = treeView.index(cell.y, 0)
        const info = idx && idx.valid ? panel.treeModel.rowInfo(idx) : null
        if (!info || !info.valid || !info.path.length)
            return root
        return info.isDir ? info.path : panel.treeModel.parentPathOf(info.path)
    }

    // Бросок: пути — из источника, цель — из строки под курсором, действие —
    // из модификатора (Ctrl — копия). Само событие отделено от работы: в
    // offscreen смоук зовёт dropPaths без мыши (QDrag без платформенного drag
    // не начинается) и проверяет всё, что идёт после неё — цель, перенос,
    // копию, «Вернуть» и подсказку.
    function dropAt(drop) {
        // Свои строки — перенос или копия по выбору человека (Ctrl).
        if (drop.source && drop.source.chuiPaths) {
            const raw = drop.source.dragPaths ? drop.source.dragPaths : ""
            return panel.dropPaths(raw.split("\n").filter(p => p.length > 0), drop.y,
                                   drop.action === Qt.CopyAction)
        }
        // Файлы из проводника ОС — всегда копия: переносить чужое из его
        // папки в проект значило бы забрать оригинал с чужого места.
        const paths = panel.treeModel ? panel.treeModel.localDropPaths(drop.urls) : []
        return panel.importPaths(paths, drop.y)
    }

    // Пути и координата — всё, что нужно для броска; откуда они взялись (из
    // события Drag или из смоука) работе безразлично.
    function dropPaths(paths, y, copy) {
        if (!paths || !paths.length)
            return showNote(qsTr("Перетаскивать нечего: строка не выбрана"))
        const target = panel.dropTargetAt(y)
        if (!target.length)
            return showNote(qsTr("Не понял, куда бросили: корень проекта не известен"))
        const done = copy ? panel.treeModel.copyPaths(paths, target)
                          : panel.treeModel.movePaths(paths, target)
        if (!done)
            return "" // причина уже сказана моделью (operationFailed → подсказка)
        // Перенесённое живёт по новому пути: прежний выбор указывал бы в никуда.
        panel.selectedPath = ""
        panel.selectedIsDir = false
        panel.selectedPaths = []
        panel.selectionAnchor = ""
        if (treeView.selectionModel)
            treeView.selectionModel.clear()
        return showNote(copy ? qsTr("Скопировано строк: %1").arg(done)
                             : qsTr("Перенесено строк: %1").arg(done))
    }

    // Бросок файлов извне: копия в папку под курсором — так же, как в VS Code,
    // где бросок из проводника ОС — это копирование в проект. Открывать ли
    // скопированное, решает explorer.autoOpenDroppedFile (по умолчанию да).
    function importPaths(paths, y) {
        if (!paths || !paths.length)
            return showNote(qsTr("Перетаскивать нечего: файлов не распознано"))
        const target = panel.dropTargetAt(y)
        if (!target.length)
            return showNote(qsTr("Не понял, куда бросили: корень проекта не известен"))
        const copied = panel.treeModel.importPaths(paths, target)
        if (!copied.length)
            return "" // причина уже сказана моделью (operationFailed → подсказка)
        // Настройка спрашивается в момент броска: без контроллера (смоук без
        // окна) — по умолчанию да. Папки activatePath пропускает сам.
        const settings = panel.controller ? panel.controller.editorSettings() : null
        if (!settings || settings.autoOpenDroppedFile !== false) {
            for (const path of copied)
                panel.treeModel.activatePath(path)
        }
        return showNote(qsTr("Скопировано в проект: %1").arg(copied.length))
    }

    // ------------------------------------------------------------------
    // Состояние дерева: что было раскрыто, выбрано и прокручено
    // ------------------------------------------------------------------
    // Снимок того, что видно сейчас. Обход идёт по видимым строкам вида: строки
    // есть только у раскрытых родителей, поэтому это и есть список раскрытых
    // папок — модель про раскрытие ничего не знает.
    function treeStateNow() {
        const expanded = []
        if (panel.treeModel && treeView.rows > 0) {
            for (let r = 0; r < treeView.rows; ++r) {
                if (!treeView.isExpanded(r))
                    continue
                const idx = treeView.index(r, 0)
                if (!idx || !idx.valid)
                    continue
                const info = panel.treeModel.rowInfo(idx)
                if (info && info.valid && info.isDir && info.path.length)
                    expanded.push(info.path)
            }
        }
        return {
            expanded: expanded,
            selected: panel.selectedPath,
            scrollRow: Math.max(0, Math.round(treeView.contentY / panel.rowHeight))
        }
    }

    function saveTreeStateNow() {
        if (!panel.controller || !panel.stateRoot.length || !panel.treeModel)
            return
        // Окно закрывается: вида может уже не быть, и «0 строк» — это не «всё
        // свёрнуто», а «смотреть не на что». Записав это, мы стёрли бы
        // раскрытие проекта — пусть останется прежнее.
        if (treeView.rows <= 0)
            return
        const state = panel.treeStateNow()
        // Сравнение с прошлым записанным: таймер стучит и тогда, когда в дереве
        // ничего не менялось, а файл на диске — не место для одинаковых строк.
        const json = JSON.stringify(state)
        if (json === panel.lastTreeState)
            return
        if (panel.controller.saveTreeState(panel.stateRoot, state))
            panel.lastTreeState = json
    }

    function restoreTreeState() {
        panel.restoreQueue = []
        panel.restoreSelected = ""
        panel.restoreScrollRow = -1
        panel.restoreIdle = 0
        panel.restoreStuck = 0
        panel.restoreDeadline = Date.now() + 30000
        panel.lastTreeState = ""
        if (!panel.controller || !panel.stateRoot.length)
            return
        const state = panel.controller.treeState(panel.stateRoot)
        const expanded = state.expanded ? state.expanded : []
        panel.restoreSelected = state.selected ? state.selected : ""
        panel.restoreScrollRow = state.scrollRow !== undefined ? state.scrollRow : -1
        panel.restoreQueue = expanded.slice()
        if (!panel.restoreQueue.length && !panel.restoreSelected.length
                && panel.restoreScrollRow <= 0)
            return
        // Раскрывать сразу нечего: каталоги грузятся в фоне, и путь появляется в
        // модели только после directoryLoaded — поэтому шаги по таймеру.
        restoreTimer.restart()
    }

    // Один шаг раскрытия: раскрываем то, что уже загружено, остальное оставляем
    // в очереди. true — раскрывать больше нечего (или ждать больше нечего).
    function stepRestore() {
        if (!panel.treeModel) {
            restoreTimer.stop()
            return true
        }
        // За шаг — один путь, и делает он что-то одно: либо раскрывает, либо
        // убеждается, что раскрылось. Строки раскрытого родителя вид
        // перестраивает не сразу: rowAtIndex() для вложенной папки, спрошенный в
        // том же проходе, отдавал строку ещё не сдвинутого дерева — и
        // раскрывалась чужая папка (src/ai вместо src/terminal). Снимаем с
        // очереди только тогда, когда isExpanded() уже говорит «да».
        let progress = false
        if (panel.restoreQueue.length > 0) {
            const path = panel.restoreQueue[0]
            const idx = panel.treeModel.indexForPath(path)
            const row = (idx && idx.valid) ? treeView.rowAtIndex(idx) : -1
            if (row >= 0 && treeView.isExpanded(row)) {
                panel.restoreQueue.shift()
                panel.restoreStuck = 0
                progress = true
            } else if (row >= 0) {
                treeView.expand(row)
                treeView.forceLayout()
            }
            if (!progress) {
                // Путь, который так и не появился (папки уже нет, её скрыл
                // фильтр), не должен держать остальную очередь.
                panel.restoreStuck += 1
                if (panel.restoreStuck > 40) {
                    panel.restoreQueue.shift()
                    panel.restoreStuck = 0
                }
            }
        }
        // Прогресс — это раскрытый путь: пока он есть, ждём дальше, даже если
        // каталоги грузятся медленно. Сдаёмся, только когда модель молчит
        // подряд (12 с без единого раскрытия) или вышел общий срок.
        panel.restoreIdle = progress ? 0 : panel.restoreIdle + 1
        if (panel.restoreQueue.length === 0 || panel.restoreIdle > 100
                || Date.now() > panel.restoreDeadline)
            return panel.finishRestore()
        return false
    }
    function finishRestore() {
        restoreTimer.stop()
        if (panel.treeModel)
            treeView.forceLayout()
        if (panel.restoreScrollRow > 0)
            treeView.positionViewAtRow(panel.restoreScrollRow, TableView.Beginning)
        if (panel.restoreSelected.length && panel.treeModel) {
            const info = panel.treeModel.rowInfoByPath(panel.restoreSelected)
            if (info && info.valid)
                panel.selectRow(0, info.path, info.isDir)
        }
        // Запоминаем то, что получилось: иначе первый же тик таймера сравнивал
        // бы состояние с пустой строкой и писал файл сразу после открытия.
        panel.treeDirty = false
        panel.lastTreeState = JSON.stringify(panel.treeStateNow())
        return true
    }

    // Восстановление сразу после загрузки панели: проект уже открыт (его ставит
    // main.cpp до QML), а дерево ещё нет — второй повод раскрыться даёт
    // onRootPathChanged.
    Component.onCompleted: panel.restoreTreeState()
    // Окно закрывают — запомнить, что было видно: таймер мог не успеть.
    Component.onDestruction: panel.saveTreeStateNow()

    Timer {
        id: restoreTimer
        interval: 120
        repeat: true
        onTriggered: if (panel.stepRestore()) stop()
    }

    // Запись с задержкой: стучит часто, а пишет только когда раскрытие, выбор
    // или прокрутка действительно изменились (и не посреди восстановления).
    Timer {
        id: treeStateTimer
        interval: 1200
        repeat: true
        running: !!panel.controller && panel.stateRoot.length > 0
        onTriggered: {
            if (restoreTimer.running || !panel.treeDirty)
                return
            panel.treeDirty = false
            panel.saveTreeStateNow()
        }
    }

    // ------------------------------------------------------------------
    // Действия проводника — одни для меню, клавиш и палитры команд
    // ------------------------------------------------------------------
    // Меню, клавиши дерева и команды палитры зовут одно и то же место:
    // иначе три пути к одной операции разошлись бы в проверках.
    function activateSelected() {
        if (!panel.selectedPath.length || !panel.treeModel)
            return
        // Папку открывает раскрытие: activatePath для неё молчит специально.
        if (panel.selectedIsDir)
            return
        panel.treeModel.activatePath(panel.selectedPath)
    }

    function openNewItem(mode) {
        newItemDialog.mode = mode
        newItemField.text = ""
        newItemDialog.open()
    }

    function openRenameDialog() {
        if (!panel.selectedPath.length)
            return showNote(qsTr("Переименовывать нечего: строка не выбрана"))
        const idx = panel.treeModel.indexForPath(panel.selectedPath)
        if (!idx || !idx.valid) {
            // Строки нет в дереве — причина у модели: снял фильтр, файла нет на
            // диске (удалён или переименован мимо панели), служебный каталог.
            // Без этого любая из них называлась бы фильтром.
            const plan = panel.treeModel.revealPlan(panel.selectedPath)
            if (plan.reason && plan.reason.length)
                return showNote(plan.reason)
            return showNote(qsTr("Строка скрыта фильтром — снимите фильтр и повторите"))
        }
        renameDialog.originalPath = panel.selectedPath
        renameField.text = panel.treeModel.nameOf(idx)
        renameDialog.open()
    }

    function openDeleteDialog() {
        if (!panel.selectedPath.length)
            return showNote(qsTr("Удалять нечего: строка не выбрана"))
        deleteDialog.targetPaths = panel.selectedPaths.length
                ? panel.selectedPaths.slice()
                : [panel.selectedPath]
        deleteDialog.targetPath = panel.selectedPath
        deleteDialog.open()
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
        panel.selectedPaths = [plan.path]
        panel.selectionAnchor = plan.path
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
        // Один путь и пачка — один вход: выделено несколько строк — в буфер
        // ложится строка на каждый путь.
        const paths = panel.selectedPaths.length
              ? panel.selectedPaths
              : (panel.selectedPath.length ? [panel.selectedPath] : [])
        if (!paths.length)
            return showNote(qsTr("Копировать нечего: строка не выбрана"))
        const root = panel.treeModel ? panel.treeModel.rootPath : ""
        const result = ClipboardHelper.copyPaths(paths, form, root)
        if (!result.ok)
            return showNote(result.reason)
        return showNote(paths.length === 1
                        ? qsTr("Скопировано: %1").arg(result.text)
                        : qsTr("Скопировано путей: %1").arg(result.count))
    }

    // Ошибки и события модели — панели. Раньше operationFailed не слушал
    // никто, и «Уже существует: …» уходило в никуда.
    Connections {
        target: panel.treeModel

        function onOperationFailed(message) {
            panel.showNote(message)
        }

        // Строка переехала (F2, перенос, откат переноса): прежний путь больше
        // никуда не ведёт, и выбор должен ехать за строкой. Без этого F2 после
        // переименования искала бы старый путь и говорила про фильтр.
        function onItemRenamed(oldPath, newPath) {
            if (panel.selectedPath === oldPath) {
                panel.selectedPath = newPath
            } else if (panel.selectedPath.indexOf(oldPath + "/") === 0) {
                panel.selectedPath = newPath + panel.selectedPath.slice(oldPath.length)
            }
            if (panel.selectionAnchor === oldPath
                    || panel.selectionAnchor.indexOf(oldPath + "/") === 0) {
                panel.selectionAnchor = panel.selectedPath
            }
            const list = []
            for (let i = 0; i < panel.selectedPaths.length; ++i) {
                const path = panel.selectedPaths[i]
                if (path === oldPath)
                    list.push(newPath)
                else if (path.indexOf(oldPath + "/") === 0)
                    list.push(newPath + path.slice(oldPath.length))
                else
                    list.push(path)
            }
            panel.selectedPaths = list
            panel.treeDirty = true
        }

        // Строку удалили (в корзину или мимо панели): в выборе её быть не должно.
        function onItemRemoved(path) {
            const inside = (item) => item === path || item.indexOf(path + "/") === 0
            if (inside(panel.selectedPath)) {
                panel.selectedPath = ""
                panel.selectedIsDir = false
            }
            panel.selectedPaths = panel.selectedPaths.filter(item => !inside(item))
            if (inside(panel.selectionAnchor))
                panel.selectionAnchor = ""
            panel.treeDirty = true
        }

        // Создали файл или папку — состояние дерева изменилось, его надо записать.
        function onItemCreated(path) {
            panel.treeDirty = true
        }

        // Выбор строки живёт в панели и путь прежнего проекта после смены
        // корня указывал бы в чужой каталог (переименование, удаление).
        function onRootPathChanged() {
            panel.selectedPath = ""
            panel.selectedIsDir = false
            panel.selectedPaths = []
            panel.selectionAnchor = ""
            if (treeView.selectionModel)
                treeView.selectionModel.clear()
            // Новый проект — своё раскрытие: состояние прежнего уже записано
            // таймером (он стучит чаще, чем человек успевает сменить проект).
            panel.restoreTreeState()
            panel.treeDirty = true
        }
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
            const name = newItemField.text.trim()
            if (!panel.treeModel || !name.length)
                return
            // Место: выбранная папка — она сама, выбранный файл — его каталог,
            // ничего не выбрано — корень проекта. Раньше выбранный файл вёл
            // себя как «ничего не выбрано», и новый файл ложился в корень.
            const base = panel.selectedPath.length
                  ? panel.treeModel.parentPathOf(panel.selectedPath)
                  : (panel.controller ? panel.controller.projectPath : "")
            const idx = panel.treeModel.indexForPath(base)
            if (!idx || !idx.valid)
                return panel.showNote(qsTr("Каталог «%1» скрыт фильтром — снимите фильтр и повторите").arg(
                                          base.split("/").pop()))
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
        // Пачка: весь выбор на момент открытия. Одна запись отмены на всё.
        property var targetPaths: []

        title: qsTr("Удалить")
        width: 400
        danger: true
        acceptText: qsTr("Удалить")

        // Удаление идёт в корзину: промах мышью возвращается кнопкой «Вернуть»
        // в подсказке панели. Для папки предупреждаем отдельно — в корзину
        // уезжает всё, что внутри.
        onOpened: {
            if (targetPath.length)
                targetIsDir = panel.treeModel.isDir(panel.treeModel.indexForPath(targetPath))
        }

        onAccepted: {
            if (targetPaths.length > 1)
                panel.treeModel.removePaths(targetPaths)
            else if (targetPath.length)
                panel.treeModel.removeItem(panel.treeModel.indexForPath(targetPath))
        }
        // «Выбрано 3» в подсказке панели — до открытия диалога: по нему видно,
        // что Delete снесёт, а что нет.
        objectName: "deleteDialog"

        Label {
            width: parent.width
            wrapMode: Text.Wrap
            color: Theme.textSecondary
            font.pixelSize: Theme.fontSize - 1
            lineHeight: 1.25
            text: deleteDialog.targetPaths.length > 1
                  ? qsTr("Удалить строк: %1? Они уйдут в корзину — вернуть можно кнопкой «Вернуть».").arg(
                        deleteDialog.targetPaths.length)
                  : deleteDialog.targetIsDir
                    ? qsTr("Удалить папку «%1» со всем содержимым? Она уйдёт в корзину — вернуть можно кнопкой «Вернуть».").arg(
                        deleteDialog.targetPath.split("/").pop())
                  : qsTr("Удалить файл «%1»? Он уйдёт в корзину — вернуть можно кнопкой «Вернуть».").arg(
                        deleteDialog.targetPath.split("/").pop())
        }
    }
}