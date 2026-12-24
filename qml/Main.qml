pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import ChuiIde

ApplicationWindow {
    id: root
    width: 1280
    height: 800

    // Контроллер приложения — начальным свойством корневого объекта из
    // main.cpp (не контекстным: тогда qmllint не видел его типа). Дальше он
    // едет обычными свойствами во вложенные компоненты.
    property var controller: null
    // Окно frameless с прозрачным буфером: нативную декорацию ставит
    // main.cpp флагами ДО создания сцены, поэтому visible здесь — true.
    visible: true
    // фон окна прозрачный — заливку даёт скруглённый слой ниже
    color: "transparent"

    // UI-шрифт приложения — Inter Variable (embedded, см. Theme.uiFont).
    // Моноширинный для кода задаётся там, где нужен: Theme.monoFont.
    font.family: Theme.uiFont
    font.pixelSize: Theme.fontSize

    // Кастомная шапка: убираем нативную рамку окна
    // Frameless + скругление даёт QML; Qt.Window здесь не нужен — он
    // переопределяет тип окна и сбрасывает хинты.
    flags: Qt.FramelessWindowHint | Qt.NoDropShadowWindowHint

    // Выход подтверждён в диалоге-предупреждении: второй раз onClosing вопрос
    // не задаёт, иначе «Выйти» в диалоге открывало бы его заново.
    property bool quitConfirmed: false

    // Три панели рабочей области: проводник, редактор и чат. Скрываются
    // флажками в шапке (и меню «Вид» / Ctrl+Shift+A для чата); SplitView
    // просто выкидывает невидимый островок, а соседи занимают его место.
    // Выбор помнит layout.ini: Main читает его на старте, пишет при каждом
    // переключении (см. savePanelVisibility).
    property bool explorerVisible: true
    property bool editorVisible: true
    property bool chatVisible: true

    // Нижняя панель терминала: скрывается из меню «Вид» и по Ctrl+`.
    property bool terminalVisible: false

    // Панель поиска по проекту занимает место проводника: две панели на
    // одном островке, видимая решает, что показывать — дерево или результаты.
    property bool projectSearchVisible: false

    // Нижняя панель «Проблемы»: диагностика языковых серверов.
    property bool problemsVisible: false

    // Нижняя панель «Ссылки»: ответ textDocument/references на Shift+F12.
    property bool referencesVisible: false

    // Нижняя панель «Вывод»: то, что напечатал запущенный инструмент (Python, node)
    // (файл, pytest, ruff). Открывается из меню и при запуске.
    property bool runVisible: false

    // Имя проекта для шапки: последний сегмент projectPath.
    readonly property string projectName: {
        const p = root.ctrl ? root.ctrl.projectPath : "";
        if (!p)
            return "";
        const i = p.lastIndexOf("/");
        return i >= 0 ? (p.substring(i + 1) || p) : p;
    }

    readonly property var ctrl: controller

    // Настройки редактора (editor.ini) раскладываются по Theme — оттуда их
    // берёт CodeEditorView (размер шрифта, перенос строк, шаг отступа).
    // Контроллер будит editorSettingsChanged после сохранения в окне настроек,
    // поэтому редактор меняется сразу, без перезапуска.
    function applyEditorSettings() {
        if (!root.ctrl)
            return
        const settings = root.ctrl.editorSettings()
        Theme.editorFontSize = settings.fontSize
        Theme.editorWrapLines = settings.wrapLines
        Theme.editorIndentWidth = settings.indentWidth
        Theme.editorAutoClosingBrackets = settings.autoClosingBrackets || "languageDefined"
        Theme.editorAutoClosingDelete = settings.autoClosingDelete !== false
        Theme.editorAutoSurround = settings.autoSurround !== false
        Theme.editorGhostText = settings.ghostText === true
        Theme.scrollWheelLines = settings.scrollWheelLines || 3
        root.autosaveMode = settings.autosaveMode || "off"
        root.autosaveMs = (settings.autosaveSeconds || 0) * 1000
    }

    // Раскладка окна (layout.ini): какие панели видимы. Флажки в шапке пишут
    // сюда при каждом переключении, а на старте раскладка читается обратно —
    // спрятанный проводник не возвращается после перезапуска.
    function applyPanelVisibility() {
        if (!root.ctrl)
            return
        const panels = root.ctrl.panelVisibility()
        root.explorerVisible = panels.explorer !== false
        root.editorVisible = panels.editor !== false
        root.chatVisible = panels.chat !== false
    }

    function savePanelVisibility() {
        if (root.ctrl)
            root.ctrl.savePanelVisibility({ explorer: root.explorerVisible,
                                              editor: root.editorVisible,
                                              chat: root.chatVisible })
    }

    onExplorerVisibleChanged: root.savePanelVisibility()
    onEditorVisibleChanged: root.savePanelVisibility()
    onChatVisibleChanged: root.savePanelVisibility()

    // Режим автосохранения (editor.autosaveMode): "off", "afterDelay",
    // "onFocusChange", "onWindowChange". Политику решает C++
    // (EditorSettings::autosaveOn): здесь только сами события.
    property string autosaveMode: "off"
    // Период автосохранения в миллисекундах: 0 — выключено. Считает его
    // editor.ini (секунды), а таймер здесь — чтобы контроллер не держал ещё
    // один QTimer ради одной строки настроек.
    property int autosaveMs: 0

    Timer {
        interval: root.autosaveMs
        running: root.autosaveMode === "afterDelay" && root.autosaveMs > 0
        repeat: true
        onTriggered: if (root.ctrl) root.ctrl.autosaveEvent("afterDelay")
    }

    // Уход из окна: onWindowChange пишет вкладки в тот момент, когда окно
    // потеряло фокус, а не по таймеру.
    onActiveChanged: if (!root.active && root.ctrl)
                         root.ctrl.autosaveEvent("windowChange")

    Component.onCompleted: {
        applyEditorSettings()
        restoreSession()
        // Раскладка — последней: restoreSession и настройки редактора ещё
        // могут тронуть панели (панель «Вывод» и т. п.).
        applyPanelVisibility()
    }

    // Снимок прошлой сессии (hot exit): вкладки, несохранённые буферы и вид
    // записи восстанавливает контроллер, а место каретки — документ каждой
    // вкладки (его читает редактор, когда привяжет документ). Восстанавливать
    // нечего — контроллер молчит (снимка нет) или сам говорит причину в статусбар.
    function restoreSession() {
        if (!root.ctrl)
            return
        root.ctrl.restoreSession()
    }

    function toggleMaximize() {
        if (root.visibility === Window.Maximized)
            root.showNormal();
        else
            root.showMaximized();
    }

    // Одна точка выхода — и для пункта меню, и для крестика/WM (см. onClosing).
    // Висящий ask_user иначе теряется молча: шаг заморожен, busy = false,
    // ответ уже никто не получит. Возвращает true, если выход отложен
    // до ответа в диалоге (нужно отладочному хуку CHUI_DEBUG_QUIT).
    function requestQuit() {
        if (ChatController.promptPending) {
            closeWarnDialog.open()
            return true
        }
        root.quitConfirmed = true
        root.close()
        return false
    }

    // Окно закрывают крестиком, из WM или композитором — спрашиваем так же,
    // как пункт меню «Выход».
    onClosing: function(close) {
        if (root.quitConfirmed || !ChatController.promptPending)
            return
        close.accepted = false
        closeWarnDialog.open()
    }

    // Фон окна: заливка со скруглением и обводка по краю.
    // Живёт в background, а не в contentItem: background рисуется под всем
    // окном и не клипается, поэтому скругление видно и под нативными
    // header/footer, которые иначе остались бы прямоугольными.
    background: Rectangle {
        id: windowFrame
        radius: Theme.windowRadius
        color: Theme.background
        border.width: Theme.windowBorderWidth
        border.color: Theme.border
    }

    // ----------------------------------------------------------------
    // Шапка окна: меню, вкладки, кнопки управления
    // ----------------------------------------------------------------
    header: Rectangle {
        id: titleBar
        implicitHeight: 36
        // Фон и скругление даёт windowFrame: шапка — нативная область окна,
        // она рисуется вне contentItem и прямоугольником срезала бы углы.
        color: "transparent"
        z: 1000

        // Перетаскивание за пустую часть шапки (нативно, с Aero Snap)
        DragHandler {
            target: null
            onActiveChanged: if (active) root.startSystemMove()
        }
        // Двойной клик по шапке — развернуть/восстановить
        TapHandler {
            acceptedButtons: Qt.LeftButton
            onDoubleTapped: root.toggleMaximize()
        }

        // Имя проекта — по центру шапки, отдельным слоем поверх RowLayout,
        // чтобы не участвовать в его раскладке и не сдвигать меню/кнопки.
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.verticalCenter: parent.verticalCenter
            width: Math.min(implicitWidth, parent.width * 0.4)
            horizontalAlignment: Text.AlignHCenter
            text: root.projectName
            elide: Text.ElideMiddle
            color: Theme.textDim
            font.variableAxes: Theme.boldAxes
            font.pixelSize: 12
            ToolTip.text: root.ctrl ? root.ctrl.projectPath : ""
            ToolTip.visible: titleHover.hovered && text.length > 0
            ToolTip.delay: 700

            HoverHandler { id: titleHover }
        }

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 8
            // Справа — тот же отступ, что сверху/снизу: (36 − 26) / 2 = 5.
            anchors.rightMargin: (titleBar.implicitHeight - windowControls.controlSize) / 2
            spacing: 4

            // --- Кнопка меню: гамбургер в левом углу шапки ---
            // Все меню (Файл, Вид) убраны в это выпадающее меню: в шапке одна
            // иконка вместо ряда текстовых пунктов.
            Item {
                id: menuButton
                Layout.alignment: Qt.AlignVCenter
                implicitWidth: 30
                implicitHeight: 24
                Layout.preferredWidth: 30
                property bool hovered: false
                readonly property bool active: hovered || menuPopup.visible

                // Меню строится из реестра команд (CommandRegistry): там же
                // лежит список для палитры Ctrl+Shift+P, поэтому разъехаться
                // меню и палитре нечем, а плагин объявит свою команду там же
                // (TASKS.md, «Отложено»). Пункт несёт текст (t), сочетание (k)
                // и ключ действия (a), разделитель — { sep: true }. На верхнем
                // уровне видны только разделы, их пункты — в подменю справа
                // (menuPopup → submenuPopup).

                Rectangle {
                    anchors.fill: parent
                    radius: Theme.radius
                    color: menuButton.active ? Theme.background : "transparent"
                }

                // Три полоски 14×2 с шагом 3 — гамбургер
                Column {
                    anchors.centerIn: parent
                    spacing: 3
                    Repeater {
                        model: 3
                        Rectangle {
                            width: 14
                            height: 2
                            radius: height / 2
                            color: menuButton.active ? Theme.text : Theme.textDim
                        }
                    }
                }

                HoverHandler {
                    onHoveredChanged: menuButton.hovered = hovered
                }
                TapHandler {
                    acceptedButtons: Qt.LeftButton
                    onTapped: menuButton.openMenu()
                }

                // Открыть выпадающее меню под кнопкой (или закрыть, если открыто).
                function openMenu() {
                    if (menuPopup.visible) {
                        menuPopup.close()
                        return
                    }
                    // История проектов — в подменю «Проект»: сам реестр команд
                    // данных с диска не читает, список ведёт контроллер.
                    if (root.ctrl)
                        CommandRegistry.setRecentProjects(root.ctrl.recentProjects, root.ctrl.projectPath)
                    // Верхний уровень — только разделы: их пункты раскроются в
                    // подменю при наведении (submenuPopup).
                    menuPopup.items = CommandRegistry.menuSections()
                    const p = menuButton.mapToItem(menuPopup.parent, 0, menuButton.height)
                    menuPopup.x = Math.round(p.x)
                    menuPopup.y = Math.round(p.y)
                    menuPopup.open()
                }
            }

            // --- Вкладки документов: живут в шапке островка редактора ---

            // Распорка: выталкивает кнопки управления к правому краю шапки.
            Item { Layout.fillWidth: true; Layout.preferredWidth: 0 }

            // --- Панели: дропдаун с флажками, левее кнопок управления окном ---
            // Иконка — три колонки рабочей области; список открывается под
            // кнопкой и не закрывается после щелчка: панелей три, и обычно
            // прячут не одну.
            Item {
                id: panelsButton
                Layout.alignment: Qt.AlignVCenter
                implicitWidth: 30
                implicitHeight: 24
                Layout.preferredWidth: 30
                objectName: "panelsButton"
                property bool hovered: false
                readonly property bool active: hovered || panelsPopup.visible

                Rectangle {
                    anchors.fill: parent
                    radius: Theme.radius
                    color: panelsButton.active ? Theme.background : "transparent"
                }

                // Три колонки с шагом 2: узкая — проводник, широкая — редактор,
                // узкая — чат. Погасшая колонка = скрытая панель.
                Row {
                    anchors.centerIn: parent
                    spacing: 2
                    Repeater {
                        model: [
                            { w: 3, on: root.explorerVisible },
                            { w: 6, on: root.editorVisible },
                            { w: 3, on: root.chatVisible }
                        ]
                        Rectangle {
                            required property var modelData
                            width: modelData.w
                            height: 12
                            radius: 1
                            color: modelData.on
                                   ? (panelsButton.active ? Theme.text : Theme.textDim)
                                   : Theme.controlDisabled
                        }
                    }
                }

                HoverHandler {
                    onHoveredChanged: panelsButton.hovered = hovered
                }

                TapHandler {
                    acceptedButtons: Qt.LeftButton
                    onTapped: panelsButton.togglePopup()
                }

                // Открыть список под кнопкой (или закрыть, если он уже открыт).
                // Щелчок по кнопке при открытом списке — это нажатие «мимо
                // попапа»: Popup закрывается сам, ещё до onTapped, поэтому
                // «уже открыт» здесь не видно. О том, что список только что
                // закрылся, говорит его же отметка времени: без неё кнопка
                // тут же открывала бы список заново и не закрывала никогда.
                function togglePopup() {
                    if (panelsPopup.visible
                            || Date.now() - panelsPopup.closedAt < 250) {
                        panelsPopup.close()
                        return
                    }
                    panelsPopup.open()
                }
            }

            // --- Кнопки управления окном ---
            // Центрируем по вертикали шапки (fillHeight прижимал их к верхнему краю).
            WindowControls {
                id: windowControls
                target: root
                Layout.alignment: Qt.AlignVCenter
            }
        }
    }

    // Открыть меню-гамбургер (кнопка в шапке и отладочный хук CHUI_DEBUG_MENU).
    function openMenu() {
        menuButton.openMenu()
    }

    // Всплывающее меню шапки: верхний уровень — разделы (Файл, Вид, …),
    // пункты раздела живут в подменю справа (submenuPopup). Строки рисует
    // MenuList — тот же компонент, что и в подменю.
    Popup {
        id: menuPopup
        property var items: []
        width: 200
        padding: 6
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle {
            color: Theme.surfacePopup
            radius: Theme.islandRadius
            border.width: 1
            border.color: Theme.border
        }
        contentItem: MenuList {
            width: menuPopup.availableWidth
            items: menuPopup.items
            onActivated: (action) => root.runMenuAction(action)
            onSubmenuRequested: (entry, row) => submenuPopup.showFor(entry, row)

            HoverHandler {
                id: menuHover
                onHoveredChanged: menuHover.hovered ? submenuIdle.stop() : submenuIdle.restart()
            }
        }
        // Меню закрылось — подменю без него не живёт.
        onClosed: submenuPopup.close()
    }

    // Список панелей из шапки: три флажка. Строки те же, что у меню (MenuList),
    // и щелчок по строке не закрывает список — панелей три, и обычно прячут не
    // одну. Галочка — из root.*Visible, поэтому состояние всегда честное.
    Popup {
        id: panelsPopup
        objectName: "panelsPopup"
        width: 220
        padding: 6
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        // Момент закрытия: по нему кнопка в шапке отличает «нажатие мимо»
        // (список закрылся сам) от щелчка, который список открывает заново.
        property double closedAt: 0
        onClosed: closedAt = Date.now()
        // Список встаёт под кнопкой и прижимается правым краем к её правому
        // краю: кнопка живёт у самого правого края шапки, а список шире неё.
        onAboutToShow: {
            const p = panelsButton.mapToItem(panelsPopup.parent, 0, panelsButton.height)
            panelsPopup.x = Math.round(Math.max(8, p.x + panelsButton.width - panelsPopup.width))
            panelsPopup.y = Math.round(p.y)
        }
        background: Rectangle {
            color: Theme.surfacePopup
            radius: Theme.islandRadius
            border.width: 1
            border.color: Theme.border
        }
        contentItem: MenuList {
            width: panelsPopup.availableWidth
            items: [
                { n: "panelExplorer", t: "Проводник", a: "explorer",
                    check: true, checked: root.explorerVisible },
                { n: "panelEditor", t: "Редактор", a: "editor",
                    check: true, checked: root.editorVisible },
                { n: "panelChat", t: "Чат", a: "chat",
                    check: true, checked: root.chatVisible }
            ]
            onActivated: (action) => {
                root.runMenuAction(action)
            }
        }
    }

    // Подменю раздела: раскрывается справа от строки верхнего уровня — и по
    // наведению, и по клику (MenuList шлёт один сигнал на оба случая).
    Popup {
        id: submenuPopup
        property var items: []
        // Строка, у которой сейчас раскрыто подменю: наведение на неё приходит
        // на каждый пиксель, переоткрывать попап на это не нужно.
        property Item sourceRow: null
        width: 280
        padding: 6
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle {
            color: Theme.surfacePopup
            radius: Theme.islandRadius
            border.width: 1
            border.color: Theme.border
        }
        contentItem: MenuList {
            width: submenuPopup.availableWidth
            items: submenuPopup.items
            onActivated: (action) => {
                // Сначала закрываем меню: действие может открыть диалог или
                // сменить видимость панели — попап поверх него не нужен.
                menuPopup.close()
                submenuPopup.close()
                root.runMenuAction(action)
            }

            HoverHandler {
                id: subHover
                onHoveredChanged: subHover.hovered ? submenuIdle.stop() : submenuIdle.restart()
            }
        }

        // Показать пункты раздела entry справа от строки row. Высоту считаем
        // по записям до открытия: попап с новым списком ещё не разложен, а за
        // нижний край окна он вылезать не должен.
        function showFor(entry, row) {
            if (sourceRow === row && visible)
                return
            items = entry.items
            sourceRow = row
            const p = row.mapToItem(submenuPopup.parent, row.width + 2, 0)
            x = Math.round(p.x)
            let top = Math.round(p.y) - submenuPopup.padding
            const limit = submenuPopup.parent.height - 8
            const needed = submenuPopup.listHeight(entry.items)
            if (top + needed > limit)
                top = Math.max(8, limit - needed)
            y = top
            open()
        }

        // Высота попапа по записям списка: строка 28, разделитель 9, зазор
        // между строками 1, padding по 6 сверху и снизу (см. MenuList).
        function listHeight(list) {
            let h = 0
            for (let i = 0; i < list.length; ++i)
                h += (list[i].sep ? 9 : 28) + (i > 0 ? 1 : 0)
            return h + 12
        }
    }

    // Подменю гаснет, когда курсор ушёл и из меню, и из него самого: иначе оно
    // висело бы поверх окна до следующего щелчка.
    Timer {
        id: submenuIdle
        interval: 350
        onTriggered: {
            if (!menuHover.hovered && !subHover.hovered)
                submenuPopup.close()
        }
    }

    // Действие пункта меню и строки палитры: ключ a приходит из реестра команд
    // (CommandRegistry), поэтому меню и Ctrl+Shift+P зовут одно место — и своя
    // команда плагина попадёт в оба списка сразу.
    // Проект из меню: путь проверяет контроллер (нужна папка), он же скажет
    // в статусе, если папку успели удалить.
    function openProject(path) {
        if (root.ctrl)
            root.ctrl.openProject(path)
    }

    // Путь из FolderDialog: url вида file:///… → обычный путь файловой
    // системы (та же разборка, что в страницах настроек).
    function localPath(url) {
        let text = String(url)
        if (text.indexOf("file://") === 0)
            text = decodeURIComponent(text.substring(7))
        return text
    }

    function runMenuAction(a) {
        // Недавний проект: ключ несёт путь целиком — «projectRecent:/путь».
        // Отдельной команды на каждый путь нет: список живой, а меню — данные.
        if (a.startsWith("projectRecent:")) {
            root.openProject(a.substring("projectRecent:".length))
            return
        }
        switch (a) {
        case "projectOpen": projectDialog.open(); break;
        case "projectClose":
            if (root.ctrl)
                root.ctrl.closeProject()
            break;
        case "projectRefresh":
            if (root.ctrl)
                root.ctrl.fileTree.refresh()
            break;
            // Терминал в корне проекта — то же, что «Открыть терминал в папке» в
            // проводнике, только папка не выбранная, а сам корень.
        case "projectTerminal":
            if (root.ctrl && root.ctrl.projectPath.length > 0)
                root.openTerminalAt(root.ctrl.projectPath)
            break;
        case "projectReveal":
            if (root.ctrl)
                root.ctrl.fileTree.openPathInSystem(root.ctrl.projectPath)
            break;
        case "projectCopyPath":
            if (root.ctrl && root.ctrl.projectPath.length > 0)
                root.copyPathText(root.ctrl.projectPath, "path")
            break;
        case "new": if (root.ctrl) root.ctrl.newUntitled(); break;
        case "reopenClosed": root.reopenClosedTab(); break;
        case "recent": root.openRecentFiles(); break;
        case "compareDisk": root.compareWithDisk(); break;
        case "fileHistory": root.openFileHistory(); break;
        case "revertDisk": root.reloadFromDisk(); break;
        case "eol":
            if (root.ctrl && root.ctrl.activeDocument)
                root.ctrl.setActiveEol(!root.ctrl.activeDocument.crlf);
            break;
        case "bom":
            if (root.ctrl && root.ctrl.activeDocument)
                root.ctrl.setActiveBom(!root.ctrl.activeDocument.bom);
            break;
        case "reveal": root.revealActiveFile(); break;
            // Проводник: те же действия, что F2/Delete в дереве и в его меню.
        case "treeNewFile": projectPanel.openNewItem("file"); break;
        case "treeNewFolder": projectPanel.openNewItem("folder"); break;
        case "treeRename": projectPanel.openRenameDialog(); break;
        case "treeRemove": projectPanel.openDeleteDialog(); break;
        case "save": root.saveActive(); break;
        case "saveAs": saveDialog.open(); break;
        case "quit": root.requestQuit(); break;
        case "maximize": root.toggleMaximize(); break;
            // Панели: те же три ключа, что у флажков в шапке.
        case "explorer": root.explorerVisible = !root.explorerVisible; break;
        case "editor": root.editorVisible = !root.editorVisible; break;
        case "chat": root.chatVisible = !root.chatVisible; break;
        case "terminal": root.toggleTerminal(); break;
        case "projectSearch": root.toggleProjectSearch(); break;
        case "problems": root.toggleProblems(); break;
        case "references": editorPane.requestReferences(); break;
        case "nextProblem": root.stepProblem(1); break;
        case "prevProblem": root.stepProblem(-1); break;
        case "goto": editorPane.openGoto(); break;
        case "outline": root.openOutline(); break;
            // Alt+F12: тот же путь, что у клавиши в редакторе — вопрос уходит из
            // редактора, а островок открывает EditorPane.
        case "peek": editorPane.requestPeek(); break;
            // Реализация и тип: та же просьба к серверу, только про другое место
            // символа. Переход открывает вкладку тем же сигналом, что у F12.
        case "implementation": editorPane.requestImplementation(); break;
        case "typeDefinition": editorPane.requestTypeDefinition(); break;
            // Вхождения слова: та же клавиша, что Ctrl+Shift+F7 в редакторе —
            // второй раз снимает подсветку.
        case "occurrences": editorPane.toggleOccurrences(); break;
            // Сворачивание по отступу: тот же путь у клавиши, меню и палитры.
        case "fold": editorPane.foldAtCaret(); break;
        case "foldAll": editorPane.foldAll(); break;
        case "unfoldAll": editorPane.unfoldAll(); break;
        case "copyPath": root.copyActivePath("path"); break;
        case "copyRelativePath": root.copyActivePath("relative"); break;
        case "copyName": root.copyActivePath("name"); break;
        case "runPanel": root.runVisible = !root.runVisible; break;
        case "runFile": root.runFile(); break;
        case "runTests": root.runTests(); break;
        case "lint": root.lintFile(); break;
        case "format": root.formatFile(); break;
        case "runNodeFile": root.runNodeFile(); break;
        case "stopRun": root.stopRun(); break;
        case "settings": settingsDialog.open(); break;
        case "aiClear": chatIsland.clearChat(); break;
        case "aiFind": root.openChatSearch(); break;
        case "aiThreads": threadsSheet.open(); break;
        case "aiWrites": writesSheet.open(); break;
        case "aiApprovals": root.openApprovalsSheet(); break;
        }
    }

    // ----------------------------------------------------------------
    // Сохранение и горячие клавиши
    // ----------------------------------------------------------------
    // Ctrl+S у несохранённого буфера иначе некуда писать — открываем диалог.
    // Хук для скриншот-тестов: открыть контекстное меню проекта (main.cpp, CHUI_DEBUG_CTX).
    function openProjectMenu() {
        projectPanel.openContextMenu()
    }

    // Поиск по переписке: панель чата открывается вместе с ним — искать
    // в невидимой панели нечего.
    function openChatSearch() {
        root.chatVisible = true
        chatIsland.openSearch()
    }

    // Хук для скриншот-тестов (main.cpp, CHUI_DEBUG_TEXTMENU): открыть
    // контекстное меню композера чата — в offscreen правой кнопкой не щёлкнуть.
    function openInputMenu() {
        chatIsland.openInputMenu()
    }

    // Хук (main.cpp, CHUI_DEBUG_CHATFIND): поиск по переписке с готовым
    // запросом — набрать его в offscreen нечем, а полоска и обводка найденной
    // строки проверяются глазами.
    function openChatSearchWith(query) {
        root.chatVisible = true
        chatIsland.openSearchWith(query)
    }

    // Хук (main.cpp, CHUI_DEBUG_EDITORMENU): контекстное меню редактора —
    // правый клик в offscreen мышью не сделать.
    function openEditorMenu() {
        editorPane.openEditorMenu()
    }

    // Хуки для скриншот-тестов: окно настроек одно, а раздел задаётся ключом.
    // CHUI_DEBUG_LSP открывает «Языковые серверы» — в offscreen пункт меню
    // не нажать, поэтому окно зовут прямо отсюда.
    function openLspSettings() {
        settingsDialog.openSection("lsp")
    }

    // CHUI_DEBUG_PYTHON: то же окно, раздел Python.
    function openPythonSettings() {
        settingsDialog.openSection("python")
    }

    // CHUI_DEBUG_AI_SETTINGS: то же окно, раздел AI.
    function openAiSettings() {
        settingsDialog.openSection("ai")
    }

    // Окно «Информация о сессии»: та же кнопка, что в статусбаре. Отдельной
    // функцией — чтобы открыть его из смоук-теста (CHUI_DEBUG_SESSION).
    function openSessionInfo() {
        sessionSheet.open()
    }

    // Хуки скриншот-тестов (main.cpp): окна «Разговоры» и «Правки хода» —
    // в offscreen пункт гамбургер-меню не нажать, а вёрстку списков надо видеть.
    function openThreadsSheet() {
        threadsSheet.open()
    }

    function openTurnWritesSheet() {
        writesSheet.open()
    }

    // «Сравнить с диском»: Ctrl+Shift+D, пункт меню «Файл», палитра команд и
    // смоук-хук — один вход. Сравнение идёт до открытия окна: активный документ
    // знает контроллер, а не модель.
    function compareWithDisk() {
        if (root.ctrl)
            root.ctrl.compareWithDisk()
        diskDiffSheet.open()
    }

    function openDiskDiffSheet() {
        root.compareWithDisk()
    }

    // «История файла» (Local History): версии активной вкладки по времени и
    // восстановление выбранной. Список собирает контроллер (снимки FileHistory),
    // окно только показывает — та же дорожка у пункта меню, палитры и хука.
    function openFileHistory() {
        if (root.ctrl)
            root.ctrl.openHistory()
        historySheet.open()
    }

    // «Правила подтверждений» (TASKS.md, P6): что уже одобрено на сессию и
    // навсегда. Окно спрашивает список у ChatController — ему же и снимать.
    function openApprovalsSheet() {
        approvalsSheet.open()
    }

    // Хук для скриншот-тестов (main.cpp, CHUI_DEBUG_SEARCH): открыть панель
    // поиска по проекту с готовым запросом — в offscreen мышью его не набрать.
    function openProjectSearchWith(query) {
        if (root.ctrl && root.ctrl.projectSearch)
            root.ctrl.projectSearch.query = query
        root.projectSearchVisible = true
        projectSearchPanel.openPanel()
    }

    // Хук (main.cpp, CHUI_DEBUG_SEARCH_OPEN): открыть первое совпадение панели
    // поиска — так проверяется переход к строке без клика мышью.
    function activateFirstSearchResult() {
        projectSearchPanel.activateRow(0)
    }

    // Карта файла островком — тем же путём, что Ctrl+Shift+O и пункт меню.
    // Функция нужна отладочному хуку CHUI_DEBUG_OUTLINE (см. main.cpp):
    // в offscreen сочетание клавиш не нажать, а вёрстка островка — отступы по
    // глубине, подпись вида и пустая заметка — видна только глазами.
    function openOutline() {
        editorPane.openOutline()
    }

    // Палитра команд: Ctrl+Shift+P, пункт меню и хук скриншот-тестов — один
    // вход на все случаи.
    // вход на все случаи.
    function openCommandPalette() {
        commandPalette.open()
    }

    // Хук (main.cpp, CHUI_DEBUG_PALETTE): палитра с готовым запросом — в
    // offscreen его не набрать, а отфильтрованные строки и подсказку сочетания
    // видно только глазами.
    function openCommandPaletteWith(query) {
        commandPalette.search(query)
    }

    // Палитра файлов: Ctrl+P и смоук-хук — один вход.
    function openFilePalette() {
        filePalette.open()
    }

    // Хук (main.cpp, CHUI_DEBUG_FILE_PALETTE): палитра файлов с готовым
    // запросом — префиксы `:`, `@`, `#` в offscreen не набрать.
    function openFilePaletteWith(query) {
        filePalette.open()
        filePalette.search(query)
    }

    // «Недавние файлы»: Ctrl+Shift+E и смоук-хук — один вход.
    function openRecentFiles() {
        recentPalette.open()
    }

    // Хук (main.cpp, CHUI_DEBUG_RECENT): список недавних с готовым запросом —
    // в offscreen его не набрать.
    function openRecentFilesWith(query) {
        recentPalette.open()
        recentPalette.search(query)
    }

    // Вернуть закрытую вкладку (Ctrl+Shift+U): путь и место каретки берёт
    // история — файл открывает контроллер, каретку ставит редактор. Закрытых
    // нет — контроллер сам скажет об этом в статусбар.
    function reopenClosedTab() {
        if (!root.ctrl || !root.ctrl.recent)
            return
        const entry = root.ctrl.reopenClosed()
        if (!entry || !entry.path)
            return
        editorPane.gotoPlace(entry.line, entry.column)
    }

    // Хук смоук-теста (main.cpp, CHUI_DEBUG_UI=recent): поставить каретку без
    // мыши и клавиатуры — по ней проверяется восстановление места.
    function gotoPlace(line, column) {
        editorPane.gotoPlace(line, column)
    }

    // Хук сценария: снимок сессии пишется по таймеру раз в 20 с и на выходе —
    // сценарию ждать таймер незачем, а проверить, что в снимок не попало, надо.
    // Тот же saveSession, что у обоих путей.
    function saveSessionNow() {
        if (root.ctrl)
            root.ctrl.saveSession()
    }

    // «Показать в дереве» (Alt+F1, «Файл» → «Показать в дереве»): путь берёт
    // активная вкладка, раскрытие и прокрутку делает панель проекта — она же
    // говорит причину, если файл вне корня. Дерево скрыто панелью поиска —
    // раскрывать в нег видном смысла нет, поэтому сначала возвращаем его.
    function revealActiveFile() {
        const doc = root.ctrl ? root.ctrl.activeDocument : null
        if (!doc || !doc.filePath)
            return
        root.projectSearchVisible = false
        projectPanel.revealPath(doc.filePath)
    }

    // Копирование пути активной вкладки («Правка» и палитра команд): текст и
    // причину считает C++ (ClipboardHelper::copyPath). Сказать результат
    // некуда, кроме подсказки панели проекта: своей строки сообщений у
    // редактора нет, а «показать в дереве» уже говорит там же.
    function copyActivePath(form) {
        const doc = root.ctrl ? root.ctrl.activeDocument : null
        const path = doc && doc.filePath ? doc.filePath : ""
        root.copyPathText(path, form)
    }

    // Копирование пути, который не обязан быть активной вкладкой: «Копировать
    // путь проекта» берёт корень. Форма та же, что у вкладки (path/relative/
    // name), а текст и причину по-прежнему считает ClipboardHelper.
    function copyPathText(path, form) {
        const projectRoot = root.ctrl && root.ctrl.projectPath ? root.ctrl.projectPath : ""
        const result = ClipboardHelper.copyPath(path, form, projectRoot)
        projectPanel.showNote(result.ok ? qsTr("Скопировано: %1").arg(result.text)
                                        : result.reason)
    }

    // Показать/скрыть терминал. Первый показ сразу поднимает оболочку,
    // иначе панель выглядела бы пустой рамкой без объяснений.
    function toggleTerminal() {
        root.terminalVisible = !root.terminalVisible
        if (root.terminalVisible) {
            terminalIsland.ensureStarted()
            Qt.callLater(terminalIsland.focusTerminal)
        }
    }

    // «Открыть терминал в папке» из проводника: панель показывается, а вкладка
    // стартует в выбранном каталоге (openAt её и добавляет). Сам каталог панели
    // — по-прежнему корень проекта: проект от этого не меняется.
    function openTerminalAt(directory) {
        root.terminalVisible = true
        terminalIsland.openAt(directory)
    }

    // «Искать в этой папке» из проводника: панель поиска открывается сразу с
    // заданной областью — запрос вводится в неё, а не по всему проекту.
    function searchInFolder(directory) {
        root.projectSearchVisible = true
        projectSearchPanel.openPanel()
        projectSearchPanel.setScopePath(directory)
    }

    // Поиск по проекту: Ctrl+Shift+F и пункт меню «Вид». Открытая панель
    // забирает фокус в поле запроса, а закрытая возвращает дерево.
    function toggleProjectSearch() {
        root.projectSearchVisible = !root.projectSearchVisible
        if (root.projectSearchVisible)
            projectSearchPanel.openPanel()
    }

    // Панель диагностики: Ctrl+Shift+M и пункт меню «Вид».
    function toggleProblems() {
        root.problemsVisible = !root.problemsVisible
        if (root.problemsVisible)
            Qt.callLater(() => problemsIsland.focusList())
    }

    // Переход по проблемам: F8/Shift+F8 и пункты меню «Вид». Курсор живёт в
    // плоской модели диагностики, а шагает по строкам показа
    // (diagnosticGroups): фильтр спрятал проблему — и F8 её пропускает.
    // Main только открывает файл и ставит каретку, а подсветку строки в панели
    // делает она сама по сигналу currentProblemChanged.
    function stepProblem(step) {
        if (!root.ctrl)
            return
        const info = root.ctrl.diagnosticGroups.stepProblem(step)
        // Проблем нет вовсе — молчим: открывать нечего, а строка в статусбаре
        // осталась бы от прежнего перехода.
        if (!info || !info.path)
            return
        root.ctrl.openPath(info.path)
        // Строка в LSP считается с нуля, gotoLine — с единицы.
        editorPane.gotoLine(info.line + 1)
    }

    // Панель ссылок: Shift+F12. Сам запрос уже ушёл (редактор знает каретку),
    // здесь только показать панель и отдать ей фокус — иначе Enter в списке
    // пришлось бы начинать с клика мышью.
    function showReferences() {
        root.referencesVisible = true
        Qt.callLater(() => referencesIsland.focusList())
    }

    // Панель «Вывод»: пункт меню и запуск инструментов.
    function toggleRun() {
        root.runVisible = !root.runVisible
    }

    // Кнопки запуска сразу показывают панель: нажимать дважды (сначала
    // «Запустить», потом «Вывод») незачем — вывод и есть ответ на нажатие.
    function runFile() {
        root.runVisible = true
        if (root.ctrl)
            root.ctrl.runActiveFile()
    }

    function runTests() {
        root.runVisible = true
        if (root.ctrl)
            root.ctrl.runTests("")
    }

    // JS-файл через node: F5 и так разбирается по расширению, но этой кнопкой
    // можно запустить .js из меню, не вспоминая про F5.
    function runNodeFile() {
        root.runVisible = true
        if (root.ctrl)
            root.ctrl.runNodeFile()
    }

    function stopRun() {
        if (root.ctrl)
            root.ctrl.stopRun()
    }

    function lintFile() {
        root.runVisible = true
        if (root.ctrl)
            root.ctrl.lintActive()
    }

    // «Форматировать файл»: с выделением — только выделенные строки (решает
    // контроллер: сервер выравнивает диапазон, а ruff выделение не умеет и
    // скажет об этом), без выделения — файл целиком: .py через ruff (вывод в
    // панели), остальные — языковым сервером (textDocument/formatting), там
    // панель не нужна: правки пишутся в файл, а итог виден в строке состояния.
    function formatFile() {
        if (!root.ctrl)
            return
        if (editorPane.formatSelection())
            return
        if (root.ctrl.activeDocument && root.ctrl.activeDocument.filePath.endsWith(".py"))
            root.runVisible = true
        root.ctrl.formatActive()
    }

    // «Перечитать с диска» из статусбара — то же, что «Вернуть как на диске»
    // в меню, но с одним отличием: если в буфере есть правки, сначала вопрос.
    // Без файла читать нечего (такой вкладки и не видно в статусбаре).
    function reloadFromDisk() {
        if (!root.ctrl || !root.ctrl.activeDocument)
            return
        const doc = root.ctrl.activeDocument
        if (doc.filePath === "")
            return
        if (doc.modified) {
            revertDialog.open()
            return
        }
        root.ctrl.revertToDisk()
    }

    function saveActive() {
        if (!root.ctrl || !root.ctrl.activeDocument)
            return false
        // Буфер правок — вкладка без файла, но пишется он не в «Без имени»:
        // контроллер раскладывает его строки по настоящим файлам. Диалог
        // «Сохранить как…» здесь был бы не про то (найдено живым взглядом:
        // Ctrl+S в буфере открывал диалог вместо записи по файлам).
        const buffer = root.ctrl.multiBuffer
        if (buffer && buffer.document && buffer.document === root.ctrl.activeDocument)
            return root.ctrl.save()
        if (root.ctrl.activeDocument.filePath === "")
            return saveDialog.open()
        return root.ctrl.save()
    }

    // Предупреждение перед выходом: агент ждёт ответа на ask_user, и без
    // подтверждения шаг пропадёт вместе с окном.
    AppDialog {
        id: closeWarnDialog
        title: qsTr("Выйти из chui_iDE?")
        width: 420
        acceptText: qsTr("Выйти")
        cancelText: qsTr("Остаться")
        danger: true

        contentItem: Label {
            leftPadding: 16
            rightPadding: 16
            bottomPadding: 8
            text: qsTr("Агент ждёт ответа на вопрос в карточке. Если выйти сейчас, "
                       + "шаг не продолжится и вопрос потеряется.")
            color: Theme.textSecondary
            font.pixelSize: Theme.fontSize - 1
            wrapMode: Text.WordWrap
        }

        // Выходим только после подтверждения: флаг снимает повторный вопрос
        // в onClosing.
        onAccepted: {
            root.quitConfirmed = true
            root.close()
        }
    }

    // Перечитать вкладку с диска поверх несохранённых правок: они пропадут
    // совсем (undo к ним не вернётся), поэтому спрашиваем, а не гасим молча.
    AppDialog {
        id: revertDialog
        title: qsTr("Перечитать с диска?")
        width: 420
        acceptText: qsTr("Перечитать")
        cancelText: qsTr("Отмена")
        danger: true

        contentItem: Label {
            leftPadding: 16
            rightPadding: 16
            bottomPadding: 8
            text: qsTr("В этой вкладке есть несохранённые правки. При чтении "
                       + "файла с диска они пропадут вместе с историей отмены.")
            color: Theme.textSecondary
            font.pixelSize: Theme.fontSize - 1
            wrapMode: Text.WordWrap
        }

        onAccepted: if (root.ctrl) root.ctrl.revertToDisk()
    }

    // Окно настроек: разделы «Языковые серверы» (lsp.ini), «Python» (python.ini)
    // и «AI» (ai.ini). Одна точка входа в меню шапки и Ctrl+, вместо трёх шторок;
    // страницы разделов — SettingsLspPage/SettingsPythonPage/SettingsAiPage.
    SettingsDialog {
        id: settingsDialog
        controller: root.controller
        // «Правила подтверждений…» со страницы AI: настройки закрываются,
        // чтобы два модальных окна не лежали друг на друге.
        onApprovalsRequested: {
            settingsDialog.close()
            approvalsSheet.open()
        }
    }

    // «Информация о сессии»: модель, сервер, режим, токены хода и остаток
    // на счёте провайдера. Остаток спрашивается при открытии окна.
    SessionInfoSheet {
        id: sessionSheet
        chat: ChatController
    }

    // Разговоры с агентом: список тредов, переключение и удаление. Разговор —
    // файл в каталоге истории (ai/ChatThreads), а не память контроллера.
    ChatThreadsSheet {
        id: threadsSheet
        chat: ChatController
        // Поиск по разговорам открывает найденное на строке совпадения —
        // прокрутка и лента живут в панели чата.
        chatPanel: chatIsland
    }

    // Ревизия правок последнего хода: что тронул агент, дифф против снимка
    // FileHistory и «вернуть весь ход» — по одному файлу, в обратном порядке.
    TurnWritesSheet {
        id: writesSheet
        chat: ChatController
    }

    // «Вкладка и диск»: чем буфер отличается от файла на диске и «вернуть как
    // на диске». Сравнение считается при открытии окна — оно показывает то,
    // что на диске сейчас, а не то, что было когда-то посчитано.
    DiskDiffSheet {
        id: diskDiffSheet
        model: root.ctrl ? root.ctrl.diskDiff : null
        onRevertRequested: {
            if (root.ctrl && root.ctrl.revertToDisk())
                diskDiffSheet.close()
        }
    }

    // «История файла» (Local History): версии активной вкладки по времени и
    // дифф выбранной версии с диском. Окно остаётся открытым после
    // восстановления: список и дифф перечитываются, видно новый верхний слой —
    // только что записанное текущее состояние (восстановление обратимо).
    FileHistorySheet {
        id: historySheet
        model: root.ctrl ? root.ctrl.history : null
        onRestoreRequested: {
            if (root.ctrl)
                root.ctrl.restoreHistoryVersion()
        }
    }

    // «Правила подтверждений»: что агент прошёл без вопроса в этой сессии и
    // что одобрено навсегда (ai.ini). Форма снизу добавляет правило вручную.
    ApprovalsSheet {
        id: approvalsSheet
        chat: ChatController
    }

    // «Открыть проект…»: выбор папки — корень меняется тем же путём, что и
    // при запуске (ctrl.openProject), а папка встаёт в начало недавних.
    FolderDialog {
        id: projectDialog
        title: qsTr("Открыть проект")
        currentFolder: root.ctrl && root.ctrl.projectPath.length > 0
                       ? "file://" + root.ctrl.projectPath : ""
        onAccepted: root.openProject(root.localPath(selectedFolder))
    }

    FileDialog {
        id: saveDialog
        title: qsTr("Сохранить файл")
        fileMode: FileDialog.SaveFile
        currentFile: root.ctrl && root.ctrl.activeDocument ? root.ctrl.activeDocument.fileUrl : ""
        onAccepted: if (root.ctrl) root.ctrl.saveAs(selectedFile)
    }

    // Палитра файлов (Ctrl+P): строки и разбор префиксов — в FilePalette
    // (src/app), здесь — только открытие файла и переход к строке. Тот же путь,
    // что у панели «Проблемы»: `openPath` + `gotoLine`.
    FilePalette {
        id: filePalette
        model: root.ctrl ? root.ctrl.filePalette : null
        onChosen: (path, line) => {
            if (path.length > 0 && root.ctrl)
                root.ctrl.openPath(path)
            if (line > 0)
                editorPane.gotoLine(line)
        }
    }

    // «Недавние файлы» (Ctrl+Shift+E): тот же попап, что у палитры файлов, но строки —
    // из истории открытого (RecentFilesModel). Недавние помнят место каретки,
    // поэтому файл открывается там, где его закрыли.
    FilePalette {
        id: recentPalette
        namePrefix: "recentPalette"
        model: root.ctrl ? root.ctrl.recent : null
        onChosen: (path, line) => {
            if (path.length > 0 && root.ctrl)
                root.ctrl.openPath(path)
            // line = 0 — файл ни разу не закрывали, место неизвестно.
            if (line > 0)
                editorPane.gotoLine(line)
        }
    }

    // Палитра команд: тот же список, что в гамбургер-меню (CommandRegistry),
    // но с поиском и без мыши. Выбор выполняет runMenuAction — один путь на
    // меню и палитру, поэтому новая команда видна в обоих местах сразу.
    CommandPalette {
        id: commandPalette
        registry: CommandRegistry
        onChosen: (id) => root.runMenuAction(id)
    }

    // Ctrl+Shift+P — палитра команд, как в VS Code (Ctrl+P занят списком файлов).
    Shortcut { sequences: ["Ctrl+Shift+P"]; onActivated: root.openCommandPalette() }

    Shortcut { sequences: ["Ctrl+Shift+A"]; onActivated: root.chatVisible = !root.chatVisible }
    // Поиск по переписке: Ctrl+Shift+F занят поиском по проекту, Ctrl+F —
    // поиском в файле.
    Shortcut { sequences: ["Ctrl+Shift+K"]; onActivated: root.openChatSearch() }
    // Терминал: Ctrl+` (как в VS Code) — показать/скрыть нижнюю панель.
    Shortcut { sequences: ["Ctrl+`"]; onActivated: root.toggleTerminal() }
    Shortcut { sequences: ["Ctrl+S"]; onActivated: root.saveActive() }
    Shortcut { sequences: ["Ctrl+Shift+S"]; onActivated: saveDialog.open() }
    // Зум шрифта редактора — из самого редактора, как в чужих IDE: Ctrl+= и
    // Ctrl+− шагают по 1 px, Ctrl+0 возвращает значение по умолчанию. Размер
    // пишется в editor.ini (тот же, что у кнопок A−/A+ в настройках), а обратно
    // приезжает сигналом editorSettingsChanged — см. Connections ниже.
    Shortcut {
        sequences: ["Ctrl+=", "Ctrl++"]
        autoRepeat: false
        onActivated: if (root.ctrl) root.ctrl.zoomEditorFont(1)
    }
    Shortcut {
        sequences: ["Ctrl+-"]
        autoRepeat: false
        onActivated: if (root.ctrl) root.ctrl.zoomEditorFont(-1)
    }
    Shortcut {
        sequences: ["Ctrl+0"]
        autoRepeat: false
        onActivated: if (root.ctrl) root.ctrl.zoomEditorFont(0)
    }
    Shortcut { sequences: ["Ctrl+N"]; onActivated: if (root.ctrl) root.ctrl.newUntitled() }
    // Настройки — одно окно с разделами (AI, Python, языковые серверы).
    Shortcut { sequences: ["Ctrl+,"]; onActivated: settingsDialog.open() }
    // Поиск в файле. Само окно — внутри CodeEditorView; здесь только открытие.
    Shortcut { sequences: ["Ctrl+F"]; onActivated: editorPane.openFind() }
    // Поиск по проекту — в отличие от Ctrl+F ищет по всем файлам (ProjectIndex).
    Shortcut { sequences: ["Ctrl+Shift+F"]; onActivated: root.toggleProjectSearch() }
    // Диагностика языковых серверов — отдельная нижняя панель.
    Shortcut { sequences: ["Ctrl+Shift+M"]; onActivated: root.toggleProblems() }
    // F8 / Shift+F8 — следующая и предыдущая проблема (как в VS Code). Панель
    // при этом не открывается: переход ведёт в файл.
    Shortcut { sequences: ["F8"]; onActivated: root.stepProblem(1) }
    Shortcut { sequences: ["Shift+F8"]; onActivated: root.stepProblem(-1) }
    // Ctrl+G — переход к строке по номеру: поле открывает сам редактор.
    Shortcut { sequences: ["Ctrl+G"]; onActivated: editorPane.openGoto() }
    // Ctrl+Shift+O — карта файла островком (как «Перейти к символу в файле»
    // VS Code): та же карта, что у `@символ` в палитре и у крошек.
    Shortcut { sequences: ["Ctrl+Shift+O"]; onActivated: root.openOutline() }
    // F5 — активный файл: .py идёт через python, .js/.mjs/.cjs — через node
    // (разбирается в контроллере), Ctrl+Shift+T — тесты проекта.
    // Пока открыт терминал, то же сочетание — новая вкладка оболочки
    // (TerminalPanel): два активных Shortcut на одну клавишу Qt отдаёт
    // только одному, поэтому здесь оно выключено, а не «проигрывает молча».
    Shortcut { sequences: ["F5"]; onActivated: root.runFile() }
    Shortcut {
        sequences: ["Ctrl+Shift+T"]
        enabled: !root.terminalVisible
        onActivated: root.runTests()
    }
    Shortcut { sequences: ["F6"]; onActivated: root.toggleRun() }
    // Форматирование активного файла: Shift+Alt+F, как в VS Code. Для Python —
    // ruff, для прочих языков — сервер.
    Shortcut { sequences: ["Shift+Alt+F"]; onActivated: root.formatFile() }
    // Палитра файлов — быстрый переход к файлу по части имени.
    Shortcut { sequences: ["Ctrl+P"]; onActivated: root.openFilePalette() }
    // Сворачивание по отступу: Ctrl+Shift+[ — как в VS Code, у области у каретки.
    // Ctrl+Alt+[ и ] — все области разом (у VS Code это Ctrl+K Ctrl+0/J, а
    // двойных нажатий наш Shortcut не умеет).
    Shortcut { sequences: ["Ctrl+Shift+["]; onActivated: editorPane.foldAtCaret() }
    Shortcut { sequences: ["Ctrl+Alt+["]; onActivated: editorPane.foldAll() }
    Shortcut { sequences: ["Ctrl+Alt+]"]; onActivated: editorPane.unfoldAll() }
    // История сессии: Ctrl+Shift+T и Ctrl+PageUp/PageDown заняты терминалом,
    // поэтому «вернуть вкладку» — Ctrl+Shift+U (как отмена закрытия), а список
    // недавних — Ctrl+Shift+E: Ctrl+E без Shift уходит оболочке в терминале.
    Shortcut { sequences: ["Ctrl+Shift+U"]; onActivated: root.reopenClosedTab() }
    Shortcut { sequences: ["Ctrl+Shift+E"]; onActivated: root.openRecentFiles() }
    // «Сравнить с диском»: дифф буфера против файла и возврат к диску.
    Shortcut { sequences: ["Ctrl+Shift+D"]; onActivated: root.compareWithDisk() }
    // «Показать в дереве» — как в JetBrains. Панель проекта всегда на месте (её
    // лишь сменяет поиск), поэтому ничего не раскрываем — только путь.
    Shortcut { sequences: ["Alt+F1"]; onActivated: root.revealActiveFile() }
    // Undo/Redo живут в QTextDocument: TextEdit ловит их только при фокусе
    // целиком, а у нас фокус уходит внутрь (автодополнение, поле поиска).
    Shortcut { sequences: ["Ctrl+Z"]; onActivated: editorPane.undo() }
    Shortcut { sequences: ["Ctrl+Shift+Z", "Ctrl+Y"]; onActivated: editorPane.redo() }

    // ----------------------------------------------------------------
    // Края и углы для изменения размера окна
    // ----------------------------------------------------------------
    component ResizeEdge: Item {
        property int edges: 0
        DragHandler {
            target: null
            onActiveChanged: if (active && parent.edges) root.startSystemResize(parent.edges)
        }
    }

    ResizeEdge {
        edges: Qt.TopEdge
        anchors { top: parent.top; left: parent.left; right: parent.right }
        height: 4
    }
    ResizeEdge {
        edges: Qt.BottomEdge
        anchors { bottom: parent.bottom; left: parent.left; right: parent.right }
        height: 4
    }
    ResizeEdge {
        edges: Qt.LeftEdge
        anchors { left: parent.left; top: parent.top; bottom: parent.bottom }
        width: 4
    }
    ResizeEdge {
        edges: Qt.RightEdge
        anchors { right: parent.right; top: parent.top; bottom: parent.bottom }
        width: 4
    }
    ResizeEdge {
        edges: Qt.TopEdge | Qt.LeftEdge
        anchors { top: parent.top; left: parent.left }
        width: 8; height: 8
    }
    ResizeEdge {
        edges: Qt.TopEdge | Qt.RightEdge
        anchors { top: parent.top; right: parent.right }
        width: 8; height: 8
    }
    ResizeEdge {
        edges: Qt.BottomEdge | Qt.LeftEdge
        anchors { bottom: parent.bottom; left: parent.left }
        width: 8; height: 8
    }
    ResizeEdge {
        edges: Qt.BottomEdge | Qt.RightEdge
        anchors { bottom: parent.bottom; right: parent.right }
        width: 8; height: 8
    }

    // ----------------------------------------------------------------
    // Рабочая область: островки на общем фоне, проводник слева, редактор
    // справа, между ними перетаскиваемый сплиттер. Островки вплотную к шапке
    // и статусбару, но с боковыми отступами от краёв окна: слева от проводника
    // и справа от редактора видна фоновая щель (Theme.islandGap).
    //
    // Сверху — прежний горизонтальный ряд, снизу — терминал: невидимый
    // островок SplitView не раскладывает, и редактор забирает всё место.
    // ----------------------------------------------------------------
    SplitView {
        id: workspaceSplit
        anchors.fill: parent
        anchors.leftMargin: Theme.islandGap
        anchors.rightMargin: Theme.islandGap
        padding: 0
        spacing: 0
        orientation: Qt.Vertical

        handle: Rectangle {
            implicitWidth: 0
            implicitHeight: Theme.islandGap
            color: "transparent"

            Rectangle {
                anchors.centerIn: parent
                width: parent.width * 0.25
                height: 2
                radius: height / 2
                color: Theme.accent
                opacity: SplitHandle.hovered || SplitHandle.pressed ? 0.9 : 0
                Behavior on opacity { NumberAnimation { duration: 120 } }
            }
        }

        Item {
            id: workspaceHost
            SplitView.fillWidth: true
            SplitView.fillHeight: true
            SplitView.minimumHeight: 200

            SplitView {
                id: workspace
                anchors.fill: parent
                padding: 0
                // spacing = 0: щель между островками даёт сама ручка-сплиттер (её
                // implicitWidth), а не отступы SplitView — иначе сверху/снизу тоже
                // появились бы внешние поля, а островки должны касаться шапки/статусбара.
                spacing: 0
                orientation: Qt.Horizontal

                handle: Rectangle {
                    implicitWidth: Theme.islandGap
                    implicitHeight: 0
                    color: "transparent"

                    // Полоска-ручка появляется только под курсором, иначе между
                    // островами остаётся чистая фоновая щель.
                    Rectangle {
                        anchors.centerIn: parent
                        width: 2
                        height: parent.height * 0.25
                        radius: width / 2
                        color: Theme.accent
                        opacity: SplitHandle.hovered || SplitHandle.pressed ? 0.9 : 0
                        Behavior on opacity { NumberAnimation { duration: 120 } }
                    }
                }

                Island {
                    id: explorerIsland
                    objectName: "explorerIsland"
                    // Скрытый островок SplitView не раскладывает: место делят
                    // оставшиеся панели.
                    visible: root.explorerVisible
                    // Если на экране только проводник (и редактор, и чат
                    // скрыты), он забирает всю ширину, иначе справа пустота.
                    SplitView.fillWidth: !root.editorVisible && !root.chatVisible
                    SplitView.preferredWidth: 260
                    SplitView.minimumWidth: 160
                    SplitView.fillHeight: true
                    // Заголовок «Проводник» не нужен: фильтр и так первая строка.
                    headerVisible: false
                    backgroundColor: Theme.islandBg

                    ProjectPanel {
                        id: projectPanel
                        // Имя — для смоук-теста: «показать в дереве» зовётся
                        // без мыши и клавиатуры (runReveal в main.cpp).
                        objectName: "projectPanel"
                        anchors.fill: parent
                        controller: root.ctrl
                        visible: !root.projectSearchVisible
                        // «Открыть терминал в папке»: панель показывает новую
                        // вкладку в выбранном каталоге, а каталог панели
                        // (корень проекта) остаётся прежним.
                        onTerminalRequested: (directory) => root.openTerminalAt(directory)
                        // «Искать в этой папке»: панель поиска открывается с
                        // этой областью, а не со всем проектом.
                        onSearchInFolderRequested: (directory) => root.searchInFolder(directory)
                    }

                    // Результаты поиска по проекту — на месте дерева: островок
                    // не делится на две узкие панели, а показывает выбранное.
                    ProjectSearchPanel {
                        id: projectSearchPanel
                        anchors.fill: parent
                        objectName: "projectSearch"
                        controller: root.ctrl
                        visible: root.projectSearchVisible
                        // Закрыли — клавиатура возвращается редактору, а не
                        // остаётся у невидимого поля.
                        onClosed: {
                            root.projectSearchVisible = false
                            editorPane.focusEditor()
                        }
                        onActivated: (path, line) => {
                            if (root.ctrl)
                                root.ctrl.openPath(path)
                            editorPane.gotoLine(line)
                        }
                    }
                }

                Island {
                    id: editorIsland
                    objectName: "editorIsland"
                    // Скрыт — рабочую область целиком занимают соседи.
                    visible: root.editorVisible
                    SplitView.fillWidth: true
                    SplitView.minimumWidth: 240
                    SplitView.fillHeight: true
                    backgroundColor: Theme.islandBg

                    // Шапка редактора — полоса табов активных документов.
                    headerVisible: root.ctrl && root.ctrl.tabCount > 0
                    // Полоса табов цветом редактора — линия под ней не нужна.
                    headerSeparator: false
                    titleBar: tabHeader

                    Component {
                        id: tabHeader
                        TabStrip {
                            anchors.fill: parent
                            controller: root.ctrl
                        }
                    }

                    EditorPane {
                        id: editorPane
                        anchors.fill: parent
                        controller: root.ctrl
                        // «Спросить об этом» в меню редактора: выделение едет
                        // в композер чипом, а панель чата открывается — иначе
                        // клавиатура ушла бы в невидимое поле.
                        onAskAboutSelection: (selection) => {
                            root.chatVisible = true
                            chatIsland.askAboutSelection(selection)
                        }
                        // «Переписать выделенное…»: панель чата открывается по той
                        // же причине, а композер получает команду /rewrite —
                        // инструкцию к ней добавляет контроллер, а не QML.
                        onRewriteSelection: (selection) => {
                            root.chatVisible = true
                            chatIsland.rewriteSelection(selection)
                        }
                        // Shift+F12 в редакторе: запрос уже ушёл, осталось показать
                        // панель строк.
                        onReferencesRequested: root.showReferences()
                    }
                }

                // Правая третья панель — AI-чат. Скрывается из меню «Вид» и Ctrl+Shift+A:
                // SplitView не раскладывает невидимые элементы, поэтому островок уступает
                // место редактору без ручной арифметики.
                ChatPanel {
                    id: chatIsland
                    objectName: "chatIsland"
                    controller: root.controller
                    visible: root.chatVisible
                    // Редактор скрыт — чат занимает всё освободившееся место,
                    // а не жмётся к своим 340 px с пустотой справа.
                    SplitView.fillWidth: !root.editorVisible
                    SplitView.preferredWidth: 340
                    SplitView.minimumWidth: 260
                    SplitView.maximumWidth: root.editorVisible ? 560 : Number.POSITIVE_INFINITY
                    SplitView.fillHeight: true
                    activeDocument: root.ctrl ? root.ctrl.activeDocument : null
                    // Выделение редактора на момент отправки — в шапку шага
                    // модели: путь, строки и (при включённом контексте) текст.
                    // Через функцию, а не свойство: выделение нужно ровно в
                    // submit, а связывание пересчитывало бы его на каждое
                    // движение каретки.
                    selectionProvider: function(withText) {
                        return editorPane.selectionInfo(withText)
                    }

                    // Отправили вопрос — клавиатура возвращается редактору: композер
                    // не держит фокус, пока в него снова не ткнут.
                    onSubmitted: editorPane.focusEditor()
                    // «Перейти» в карточке инструмента: тот же путь, что у панели
                    // «Проблемы» — открыть файл и поставить каретку на строку.
                    onGotoRequested: (path, line) => {
                        if (root.ctrl)
                            root.ctrl.openPath(path)
                        editorPane.gotoLine(line)
                    }
                    // Скрыли панель с фокусом в композере — иначе клавиатура уходит
                    // в никуда вместе с невидимым полем.
                    onVisibleChanged: if (!visible) editorPane.focusEditor()
                }
            }
        }

        // Нижняя панель — терминал проекта: сессии вкладками, история
        // команд у каждого проекта своя. Рабочий каталог новых сессий
        // совпадает с корнем проекта: команды сборки запускаются там же,
        // где файлы.
        TerminalPanel {
            id: terminalIsland
            visible: root.terminalVisible
            SplitView.fillWidth: true
            SplitView.preferredHeight: 240
            SplitView.minimumHeight: 100
            workingDirectory: root.ctrl ? root.ctrl.projectPath : ""
            active: visible
            onCloseRequested: root.terminalVisible = false
            // Ctrl+клик по «файл:строка» в выводе оболочки: тот же переход,
            // что у панели «Проблемы», — открыть файл и поставить каретку.
            onLinkActivated: (path, line, column) => {
                if (root.ctrl)
                    root.ctrl.openPath(path)
                editorPane.gotoPlace(line, column)
            }
        }

        // Вывод запущенного: Python (файл, pytest, ruff) или node. Панель
        // показывает активный раннер — тот, что запускался последним.
        // Отдельная от терминала: оболочка и прогон читаются по-разному.
        RunPanel {
            id: runIsland
            visible: root.runVisible
            SplitView.fillWidth: true
            SplitView.preferredHeight: 220
            SplitView.minimumHeight: 100
            runner: root.ctrl ? root.ctrl.activeRunner : null
            pythonTools: root.ctrl ? !root.ctrl.nodeRunnerActive : false
            controller: root.ctrl
            onCloseRequested: root.runVisible = false
            onFailureActivated: (path) => {
                if (root.ctrl)
                    root.ctrl.openPath(path)
            }
            // Щелчок по «файл:строка» в выводе pytest/ruff/traceback: путь и
            // номера посчитаны на C++ (OutputLinks), здесь только открытие.
            onLinkActivated: (path, line, column) => {
                if (root.ctrl)
                    root.ctrl.openPath(path)
                editorPane.gotoPlace(line, column)
            }
        }

        // Диагностика серверов — своей панелью, а не в терминале: обе могут
        // быть открыты одновременно и закрываются по отдельности.
        // «Кто это использует» (Shift+F12): строки того же вида, что у поиска
        // по проекту; переход — тот же openPath + gotoLine.
        ReferencesPanel {
            id: referencesIsland
            visible: root.referencesVisible
            SplitView.fillWidth: true
            SplitView.preferredHeight: 160
            SplitView.minimumHeight: 80
            model: root.ctrl ? root.ctrl.referencesModel : null
            onCloseRequested: {
                root.referencesVisible = false
                if (root.ctrl)
                    root.ctrl.clearReferences()
            }
            onActivated: (path, line) => {
                if (root.ctrl)
                    root.ctrl.openPath(path)
                editorPane.gotoLine(line)
            }
        }

        DiagnosticsPanel {
            id: problemsIsland
            visible: root.problemsVisible
            SplitView.fillWidth: true
            SplitView.preferredHeight: 160
            SplitView.minimumHeight: 80
            // Модель панели — строки показа (папка → файл → строка), а не
            // плоский список: группировку и фильтр считает она.
            model: root.ctrl ? root.ctrl.diagnosticGroups : null
            // Быстрые правки: панель просит, контроллер спрашивает сервер и
            // пишет правку в файл — тем же путём, что инструмент агента.
            codeActions: root.ctrl ? root.ctrl.codeActions : []
            codeActionsNote: root.ctrl ? root.ctrl.codeActionsNote : ""
            onCloseRequested: root.problemsVisible = false
            onActivated: (path, line) => {
                if (root.ctrl)
                    root.ctrl.openPath(path)
                editorPane.gotoLine(line)
            }
            // «Спросить об этом»: панель чата открывается (иначе клавиатура
            // ушла бы в невидимое поле), а путь, строка и текст диагностики
            // становятся контекстом шага.
            onAskRequested: (path, line, diagnostic) => {
                root.chatVisible = true
                chatIsland.askAboutDiagnostic({ path: path, line: line, diagnostic: diagnostic })
            }
            onCodeActionsRequested: (row) => {
                if (root.ctrl)
                    root.ctrl.requestCodeActionsAt(row)
            }
            onCodeActionChosen: (index) => {
                if (root.ctrl)
                    root.ctrl.applyCodeAction(index)
            }
            // «Править в буфере»: проблемы — одним правимым буфером, правка
            // на месте, Ctrl+S раскладывает её по файлам (MultiBufferModel).
            onMultiBufferRequested: {
                if (root.ctrl)
                    root.ctrl.openDiagnosticsMultiBuffer()
            }
        }
    }

    footer: StatusBar {
        id: statusBar
        height: 24
        controller: root.ctrl
        onSessionInfoRequested: root.openSessionInfo()
        onReloadRequested: root.reloadFromDisk()
    }

    Connections {
        target: root.ctrl
        // Сохранили раздел «Редактор» — применяем сразу: файл уже прочитан
        // контроллером, здесь только раскладка по Theme.
        function onEditorSettingsChanged() {
            root.applyEditorSettings()
        }

        // Языковой сервер ответил, куда ведёт имя под кареткой (F12/Ctrl+клик).
        // Строка в LSP считается с нуля, gotoLine — с единицы.
        function onDefinitionTarget(path, line) {
            if (root.ctrl)
                root.ctrl.openPath(path)
            editorPane.gotoLine(line + 1)
        }
    }
}
