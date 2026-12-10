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

    // UI-шрифт приложения — Inter (embedded, см. Theme.uiFont).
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

    // Правая третья панель: переписка с AI. Скрывается из меню «Вид»
    // и с Ctrl+Shift+A; SplitView просто выкидывает невидимый островок.
    property bool chatVisible: true

    // Нижняя панель терминала: скрывается из меню «Вид» и по Ctrl+`.
    property bool terminalVisible: false

    // Панель поиска по проекту занимает место проводника: две панели на
    // одном островке, видимая решает, что показывать — дерево или результаты.
    property bool projectSearchVisible: false

    // Нижняя панель «Проблемы»: диагностика языковых серверов.
    property bool problemsVisible: false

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
    }

    Component.onCompleted: applyEditorSettings()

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
            font.bold: true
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

                // Структура меню: раздел верхнего уровня (t) со своими пунктами
                // (items). Пункт — { t: текст, k: сочетание клавиш, a: ключ
                // действия для root.runMenuAction }; разделитель — { sep: true }.
                // На верхнем уровне видны только разделы, их пункты — в подменю
                // справа (menuPopup → submenuPopup).
                readonly property var sections: [
                    { t: qsTr("Файл"), items: [
                            { t: qsTr("Новый файл"), k: "Ctrl+N", a: "new" },
                            { t: qsTr("Сохранить"), k: "Ctrl+S", a: "save" },
                            { t: qsTr("Сохранить как…"), k: "Ctrl+Shift+S", a: "saveAs" },
                            { sep: true },
                            { t: qsTr("Выход"), k: "", a: "quit" }
                        ] },
                    { t: qsTr("Вид"), items: [
                            { t: qsTr("AI-чат"), k: "Ctrl+Shift+A", a: "chat" },
                            { t: qsTr("Терминал"), k: "Ctrl+`", a: "terminal" },
                            { t: qsTr("Поиск по проекту"), k: "Ctrl+Shift+F", a: "projectSearch" },
                            { t: qsTr("Проблемы"), k: "Ctrl+Shift+M", a: "problems" },
                            { t: qsTr("Вывод"), k: "", a: "runPanel" },
                            { sep: true },
                            { t: qsTr("Развернуть"), k: "", a: "maximize" }
                        ] },
                    // Форматирование — для любого языка: .py идёт через ruff,
                    // остальным зовётся форматирование языкового сервера.
                    { t: qsTr("Правка"), items: [
                            { t: qsTr("Форматировать файл"), k: "Shift+Alt+F", a: "format" }
                        ] },
                    { t: qsTr("Python"), items: [
                            { t: qsTr("Запустить файл"), k: "F5", a: "runFile" },
                            { t: qsTr("Тесты (pytest)"), k: "Ctrl+Shift+T", a: "runTests" },
                            { t: qsTr("Линт (ruff check)"), k: "", a: "lint" }
                        ] },
                    { t: qsTr("NodeJS"), items: [
                            { t: qsTr("Запустить файл (node)"), k: "", a: "runNodeFile" },
                            { t: qsTr("Остановить"), k: "", a: "stopRun" }
                        ] },
                    { t: qsTr("AI"), items: [
                            { t: qsTr("Очистить переписку"), k: "", a: "aiClear" },
                            { t: qsTr("Поиск по переписке"), k: "Ctrl+Shift+K", a: "aiFind" },
                            { t: qsTr("Разговоры…"), k: "", a: "aiThreads" },
                            { t: qsTr("Правки хода…"), k: "", a: "aiWrites" }
                        ] },
                    { t: qsTr("Настройки"), items: [
                            { t: qsTr("Настройки…"), k: "Ctrl+,", a: "settings" }
                        ] }
                ]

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
                    // Верхний уровень — только разделы: их пункты раскроются в
                    // подменю при наведении (submenuPopup).
                    menuPopup.items = sections
                    const p = menuButton.mapToItem(menuPopup.parent, 0, menuButton.height)
                    menuPopup.x = Math.round(p.x)
                    menuPopup.y = Math.round(p.y)
                    menuPopup.open()
                }
            }

            // --- Вкладки документов: живут в шапке островка редактора ---

            // Распорка: выталкивает кнопки управления к правому краю шапки.
            Item { Layout.fillWidth: true; Layout.preferredWidth: 0 }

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

    // Действие пункта меню. Ключ a приходит из списка разделов
    // (menuButton.sections) — список остаётся данными, а не разметкой: тем же
    // списком объявит свои команды палитра (Ctrl+Shift+P, TASKS.md).
    function runMenuAction(a) {
        switch (a) {
        case "new": if (root.ctrl) root.ctrl.newUntitled(); break;
        case "save": root.saveActive(); break;
        case "saveAs": saveDialog.open(); break;
        case "quit": root.requestQuit(); break;
        case "maximize": root.toggleMaximize(); break;
        case "chat": root.chatVisible = !root.chatVisible; break;
        case "terminal": root.toggleTerminal(); break;
        case "projectSearch": root.toggleProjectSearch(); break;
        case "problems": root.toggleProblems(); break;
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

    // Показать/скрыть терминал. Первый показ сразу поднимает оболочку,
    // иначе панель выглядела бы пустой рамкой без объяснений.
    function toggleTerminal() {
        root.terminalVisible = !root.terminalVisible
        if (root.terminalVisible) {
            terminalIsland.ensureStarted()
            Qt.callLater(terminalIsland.focusTerminal)
        }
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

    // «Форматировать файл»: .py — через ruff (вывод в панели), остальные —
    // языковым сервером (textDocument/formatting), там панель не нужна: правки
    // пишутся в файл, а итог виден в строке состояния.
    function formatFile() {
        if (!root.ctrl)
            return
        if (root.ctrl.activeDocument && root.ctrl.activeDocument.filePath.endsWith(".py"))
            root.runVisible = true
        root.ctrl.formatActive()
    }

    function saveActive() {
        if (!root.ctrl || !root.ctrl.activeDocument)
            return false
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

    // Окно настроек: разделы «Языковые серверы» (lsp.ini), «Python» (python.ini)
    // и «AI» (ai.ini). Одна точка входа в меню шапки и Ctrl+, вместо трёх шторок;
    // страницы разделов — SettingsLspPage/SettingsPythonPage/SettingsAiPage.
    SettingsDialog {
        id: settingsDialog
        controller: root.controller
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

    FileDialog {
        id: saveDialog
        title: qsTr("Сохранить файл")
        fileMode: FileDialog.SaveFile
        currentFile: root.ctrl && root.ctrl.activeDocument ? root.ctrl.activeDocument.fileUrl : ""
        onAccepted: if (root.ctrl) root.ctrl.saveAs(selectedFile)
    }

    // Палитра файлов: плоский список из FileTreeModel::listFiles. Дерево для
    // этого не годится — в нём только раскрытые узлы, и файл в свёрнутой папке
    // ненайдётся.
    Popup {
        id: filePalette
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(parent.width - 120, 620)
        padding: 0
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape

        property string needle: ""
        property var rows: []
        property int current: 0

        function refresh() {
            // Без запроса показываем меньше строк: полный обход проекта для
            // списка, который сейчас всё равно прокрутят, — лишняя работа.
            // trim(), а не trimmed(): QML-строка — это JS String, и qt-шных
            // методов QString (trimmed) ни движок, ни qmllint у неё не знают.
            rows = (root.ctrl && root.ctrl.fileTree) ? root.ctrl.fileTree.listFiles(needle, needle.trim().length > 0 ? 200 : 50) : []
            if (current >= rows.length)
                current = rows.length > 0 ? rows.length - 1 : 0
        }

        onNeedleChanged: {
            // Сбиваем фокус в начало только когда фильтр поменялся: иначе
            // после стрелки вниз следующая буква отбрасывала бы выбор наверх.
            current = 0
            refresh()
        }

        function open() {
            needle = ""
            current = 0
            field.text = ""
            refresh()
            visible = true
            field.forceActiveFocus()
        }

        function accept() {
            if (current < 0 || current >= rows.length)
                return
            const path = rows[current].path
            visible = false
            if (root.ctrl)
                root.ctrl.openPath(path)
        }

        onOpened: field.forceActiveFocus()

        background: Rectangle {
            color: Theme.surfacePopup
            border.color: Theme.border
            radius: Theme.popupRadius
        }

        contentItem: Column {
            spacing: 0

            TextField {
                id: field
                width: parent.width
                placeholderText: qsTr("Имя файла или путь…")
                selectByMouse: true
                font.pixelSize: 15
                leftPadding: 12
                rightPadding: 12

                // Контекстное меню — своё, в стиле окна.
                ContextMenu.menu: AppTextContextMenu { editor: field }

                onTextChanged: {
                    filePalette.needle = text
                    filePalette.refresh()
                }

                Keys.onPressed: (event) => {
                    if (event.key === Qt.Key_Down) {
                        filePalette.current = Math.min(filePalette.current + 1, filePalette.rows.length - 1)
                        list.positionViewAtIndex(filePalette.current, ListView.Contain)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Up) {
                        filePalette.current = Math.max(filePalette.current - 1, 0)
                        list.positionViewAtIndex(filePalette.current, ListView.Contain)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        filePalette.accept()
                        event.accepted = true
                    }
                }
            }

            Rectangle {
                width: parent.width
                height: 1
                color: Theme.border
            }

            ListView {
                id: list
                width: parent.width
                // Высота по числу строк, но с потолком: иначе палитра
                // растягивалась бы на весь экран на широком фильтре.
                height: Math.min(contentHeight, 380)
                clip: true
                model: filePalette.rows
                currentIndex: filePalette.current

                delegate: Rectangle {
                    id: fileRow
                    required property int index
                    required property var modelData

                    width: list.width
                    height: 40
                    color: fileRow.index === filePalette.current ? Theme.accentFill
                                                                 : "transparent"

                    Column {
                        anchors.left: parent.left
                        anchors.leftMargin: 12
                        anchors.right: parent.right
                        anchors.rightMargin: 12
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 1

                        Text {
                            text: fileRow.modelData.name
                            color: Theme.text
                            font.pixelSize: 14
                            elide: Text.ElideRight
                            width: parent.width
                        }

                        Text {
                            // Каталог — подписью: имена совпадают по всему
                            // проекту, различает их только путь.
                            text: fileRow.modelData.dir
                            color: Theme.textSecondary
                            font.pixelSize: 11
                            elide: Text.ElideLeft
                            width: parent.width
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        onClicked: {
                            filePalette.current = fileRow.index
                            filePalette.accept()
                        }
                    }
                }
            }

            Text {
                visible: filePalette.rows.length === 0
                width: parent.width
                height: visible ? 48 : 0
                text: qsTr("Ничего не найдено")
                color: Theme.textSecondary
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
        }
    }

    Shortcut { sequences: ["Ctrl+Shift+A"]; onActivated: root.chatVisible = !root.chatVisible }
    // Поиск по переписке: Ctrl+Shift+F занят поиском по проекту, Ctrl+F —
    // поиском в файле.
    Shortcut { sequences: ["Ctrl+Shift+K"]; onActivated: root.openChatSearch() }
    // Терминал: Ctrl+` (как в VS Code) — показать/скрыть нижнюю панель.
    Shortcut { sequences: ["Ctrl+`"]; onActivated: root.toggleTerminal() }
    Shortcut { sequences: ["Ctrl+S"]; onActivated: root.saveActive() }
    Shortcut { sequences: ["Ctrl+Shift+S"]; onActivated: saveDialog.open() }
    Shortcut { sequences: ["Ctrl+N"]; onActivated: if (root.ctrl) root.ctrl.newUntitled() }
    // Настройки — одно окно с разделами (AI, Python, языковые серверы).
    Shortcut { sequences: ["Ctrl+,"]; onActivated: settingsDialog.open() }
    // Поиск в файле. Само окно — внутри CodeEditorView; здесь только открытие.
    Shortcut { sequences: ["Ctrl+F"]; onActivated: editorPane.openFind() }
    // Поиск по проекту — в отличие от Ctrl+F ищет по всем файлам (ProjectIndex).
    Shortcut { sequences: ["Ctrl+Shift+F"]; onActivated: root.toggleProjectSearch() }
    // Диагностика языковых серверов — отдельная нижняя панель.
    Shortcut { sequences: ["Ctrl+Shift+M"]; onActivated: root.toggleProblems() }
    // F5 — активный файл: .py идёт через python, .js/.mjs/.cjs — через node
    // (разбирается в контроллере), Ctrl+Shift+T — тесты проекта.
    Shortcut { sequences: ["F5"]; onActivated: root.runFile() }
    Shortcut { sequences: ["Ctrl+Shift+T"]; onActivated: root.runTests() }
    Shortcut { sequences: ["F6"]; onActivated: root.toggleRun() }
    // Форматирование активного файла: Shift+Alt+F, как в VS Code. Для Python —
    // ruff, для прочих языков — сервер.
    Shortcut { sequences: ["Shift+Alt+F"]; onActivated: root.formatFile() }
    // Палитра файлов — быстрый переход к файлу по части имени.
    Shortcut { sequences: ["Ctrl+P"]; onActivated: filePalette.open() }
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
                    SplitView.preferredWidth: 260
                    SplitView.minimumWidth: 160
                    SplitView.fillHeight: true
                    // Заголовок «Проводник» не нужен: фильтр и так первая строка.
                    headerVisible: false
                    backgroundColor: Theme.islandBg

                    ProjectPanel {
                        id: projectPanel
                        anchors.fill: parent
                        controller: root.ctrl
                        visible: !root.projectSearchVisible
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
                    }
                }

                // Правая третья панель — AI-чат. Скрывается из меню «Вид» и Ctrl+Shift+A:
                // SplitView не раскладывает невидимые элементы, поэтому островок уступает
                // место редактору без ручной арифметики.
                ChatPanel {
                    id: chatIsland
                    controller: root.controller
                    visible: root.chatVisible
                    SplitView.preferredWidth: 340
                    SplitView.minimumWidth: 260
                    SplitView.maximumWidth: 560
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
        }

        // Диагностика серверов — своей панелью, а не в терминале: обе могут
        // быть открыты одновременно и закрываются по отдельности.
        DiagnosticsPanel {
            id: problemsIsland
            visible: root.problemsVisible
            SplitView.fillWidth: true
            SplitView.preferredHeight: 160
            SplitView.minimumHeight: 80
            model: root.ctrl ? root.ctrl.diagnostics : null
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
        }
    }

    footer: StatusBar {
        id: statusBar
        height: 24
        controller: root.ctrl
        onSessionInfoRequested: root.openSessionInfo()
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
