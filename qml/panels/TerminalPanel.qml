pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Нижняя панель рабочей области — интерактивный терминал.
//
// Экран и разбор escape-последовательностей живут в C++ (VtScreen),
// псевдотерминал — в TerminalProcess, сессии и история команд — в TerminalTabs,
// а QML даёт рамку островка, шапку с вкладками и кнопки. Ввод с клавиатуры и
// отрисовку сетки ведёт TerminalItem: он показывает текущую сессию, поэтому
// вкладок может быть сколько угодно, а экран один.
Island {
    id: panel

    // Каталог, в котором стартуют новые оболочки: обычно корень проекта.
    // Он же ключ истории команд — у каждого проекта свой список.
    property string workingDirectory: ""
    // Панель показана: при первом показе терминал запускается сам.
    property bool active: false

    signal closeRequested()
    // Ctrl+клик по ссылке «файл:строка» в выводе оболочки: путь абсолютный
    // (относительные посчитаны от корня проекта — тот же ProjectPath, что у
    // панели «Вывод»). Открывает вкладку Main.
    signal linkActivated(string path, int line, int column)

    backgroundColor: Theme.islandBg
    // Шапка сливается с телом островка, как полоса табов у редактора.
    headerColor: Theme.islandBg
    headerVisible: true
    headerSeparator: false

    // Оболочка поднимается сама только у нетронутой сессии: у завершившейся
    // statusText занят причиной («процесс завершён, код 1»), и перезапуск
    // остаётся за пользователем — как и было с одной сессией.
    function ensureStarted() {
        if (!active)
            return
        if (tabs.count === 0)
            tabs.addTab()
        const session = tabs.current
        if (session && !session.running && session.statusText.length === 0)
            session.start()
    }

    function newTab() {
        tabs.addTab()
        ensureStarted()
        Qt.callLater(focusTerminal)
    }

    // Терминал в конкретной папке — «Открыть терминал в папке» из проводника.
    // Каталог панели при этом не меняется: следующая вкладка по Ctrl+Shift+T
    // снова начнёт в корне проекта, как в чужих IDE. Пустой каталог — обычная
    // новая вкладка.
    function openAt(directory) {
        if (directory.length > 0)
            tabs.addTabIn(directory)
        else
            tabs.addTab()
        ensureStarted()
        Qt.callLater(focusTerminal)
    }

    // Последняя вкладка закрывает панель целиком: пустой островок без
    // терминала только отнимает высоту у редактора.
    function closeTab(index) {
        if (tabs.count <= 1) {
            closeRequested()
            return
        }
        tabs.closeTab(index)
        ensureStarted()
        Qt.callLater(focusTerminal)
    }

    function restartSession() {
        if (tabs.count === 0)
            tabs.addTab()
        if (tabs.current)
            tabs.current.restart()
        Qt.callLater(focusTerminal)
    }

    function focusTerminal() {
        view.focusTerminal()
    }

    // Пункт истории вставляет команду в строку ввода, но не запускает её:
    // так же ведут себя подсказки в обычном терминале — Enter остаётся за
    // пользователем.
    function useHistory(command) {
        if (tabs.current)
            tabs.current.sendText(command)
        focusTerminal()
    }

    // ── Поиск по экрану и истории ─────────────────────────────────────
    // Своё состояние, а не свойство TerminalItem: игла и попадания живут в C++
    // (там же подсветка), панель только знает, открыто ли поле.
    property bool findOpen: false

    function openFind() {
        findOpen = true
        findField.text = ""
        view.clearSearch()
        findField.forceActiveFocus()
        findField.selectAll()
    }

    // Закрыли — подсветка снимается, клавиатура возвращается оболочке: иначе
    // набранное после Esc уходило бы в поле поиска, а не в команду.
    function closeFind() {
        findOpen = false
        view.clearSearch()
        focusTerminal()
    }

    function openHistory(anchor) {
        if (historyPopup.visible) {
            historyPopup.close()
            return
        }
        const point = anchor.mapToItem(historyPopup.parent, 0, anchor.height)
        historyPopup.x = Math.max(4, point.x + anchor.width - historyPopup.width)
        historyPopup.y = point.y + 2
        historyPopup.open()
    }

    onActiveChanged: {
        if (active)
            Qt.callLater(ensureStarted)
    }
    // Панель ушла (Ctrl+` или крестик) — список истории не должен остаться
    // висеть над окном: он живёт в Overlay, а не в островке.
    onVisibleChanged: if (!visible && historyPopup.visible) historyPopup.close()
    Component.onCompleted: if (active) Qt.callLater(ensureStarted)

    // ── Сессии и история ──────────────────────────────────────────────
    TerminalTabs {
        id: tabs
        objectName: "terminalTabs"
        workingDirectory: panel.workingDirectory

        // Оболочка стартовала — клавиатура сразу в терминале, как в обычном
        // терминале IDE: печатать можно, не кликая.
        onCurrentChanged: {
            if (current && current.running && panel.active)
                Qt.callLater(panel.focusTerminal)
        }
    }

    // Ctrl+Shift+T — новая вкладка, Ctrl+PageUp/PageDown — переключение.
    // Панель скрыта — клавиши не перехватываем.
    Shortcut {
        sequences: ["Ctrl+Shift+T"]
        enabled: panel.active
        onActivated: panel.newTab()
    }
    Shortcut {
        sequences: ["Ctrl+PageUp"]
        enabled: panel.active && tabs.count > 1
        onActivated: tabs.currentIndex = Math.max(0, tabs.currentIndex - 1)
    }
    Shortcut {
        sequences: ["Ctrl+PageDown"]
        enabled: panel.active && tabs.count > 1
        onActivated: tabs.currentIndex = Math.min(tabs.count - 1, tabs.currentIndex + 1)
    }
    // Ctrl+Shift+G — поиск по экрану и истории. Не Ctrl+F: он принадлежит
    // оболочке (в терминале это «вперёд по строке»), а Ctrl+Shift+F занят
    // поиском по проекту.
    Shortcut {
        sequences: ["Ctrl+Shift+G"]
        enabled: panel.active
        onActivated: panel.findOpen ? panel.closeFind() : panel.openFind()
    }

    // ── Шапка островка ────────────────────────────────────────────────
    component HeaderButton: Item {
        id: headerButton

        property string glyph: ""
        property string tip: ""
        signal clicked()

        implicitWidth: 22
        implicitHeight: 20

        Rectangle {
            anchors.fill: parent
            radius: Theme.radius
            color: headerHover.hovered ? Theme.control : "transparent"
        }
        Text {
            anchors.centerIn: parent
            text: headerButton.glyph
            color: headerHover.hovered ? Theme.text : Theme.textDim
            font.pixelSize: 12
        }
        HoverHandler { id: headerHover }
        TapHandler { onTapped: headerButton.clicked() }

        ToolTip.visible: headerHover.hovered && headerButton.tip.length > 0
        ToolTip.text: headerButton.tip
        ToolTip.delay: 600
    }

    titleBar: Component {
        RowLayout {
            anchors.fill: parent
            // Отступы и зазор — как у полосы табов редактора: первая вкладка
            // не липнет к скруглению шапки.
            anchors.leftMargin: 3
            anchors.rightMargin: 4
            spacing: 4

            // Вкладки сессий: заголовок из терминала (OSC), иначе имя оболочки
            // с номером. Полоса прокручивается, когда вкладок много.
            AppListView {
                id: tabList
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                Layout.fillHeight: true
                Layout.preferredHeight: Theme.headerHeight
                orientation: ListView.Horizontal
                clip: true
                spacing: 4
                model: tabs.titles
                currentIndex: tabs.currentIndex

                delegate: Item {
                    id: tabItem
                    required property var modelData
                    required property int index

                    readonly property bool current: tabList.currentIndex === tabItem.index

                    // Ширина по тексту, как у чипа композера и вкладки
                    // редактора; потолок — 150: заголовок оболочки бывает
                    // длинным («user@host: ~/длинный/путь»).
                    width: Math.max(58, Math.min(label.implicitWidth, 150) + 32)
                    height: tabList.height

                    // Вкладка — тот же чип, что в полосе табов редактора:
                    // скругление 6, заливка Theme.control у активной и под
                    // курсором, без обводки.
                    Rectangle {
                        anchors.fill: parent
                        anchors.topMargin: 3
                        anchors.bottomMargin: 3
                        radius: Theme.radiusLarge
                        color: tabItem.current || tabMouse.containsMouse ? Theme.control
                                                                         : "transparent"
                    }

                    Text {
                        id: label
                        anchors.left: parent.left
                        anchors.leftMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - 32
                        text: tabItem.modelData
                        elide: Text.ElideMiddle
                        color: tabItem.current ? Theme.text : Theme.textSecondary
                        font.family: Theme.uiFont
                        font.pixelSize: 11
                    }

                    // MouseArea, а не TapHandler: нажатие на крестик не должно
                    // заодно выбирать вкладку (дочерняя MouseArea съедает клик).
                    MouseArea {
                        id: tabMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: tabs.currentIndex = tabItem.index
                    }

                    // Крестик как у чипа: 12 px, гаснет до textTertiary и
                    // светлеет до Theme.text под своим курсором.
                    Text {
                        anchors.right: parent.right
                        anchors.rightMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        text: "\u00d7"
                        color: closeMouse.containsMouse ? Theme.text : Theme.textTertiary
                        font.pixelSize: 12

                        MouseArea {
                            id: closeMouse
                            anchors.fill: parent
                            anchors.margins: -4
                            hoverEnabled: true
                            onClicked: panel.closeTab(tabItem.index)
                        }
                    }
                }
            }

            Text {
                Layout.maximumWidth: 160
                Layout.minimumWidth: 0
                visible: text.length > 0
                text: tabs.current ? tabs.current.statusText : ""
                color: Theme.textTertiary
                font.pixelSize: 11
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }
            HeaderButton {
                glyph: "+"
                tip: qsTr("Новая вкладка (Ctrl+Shift+T)")
                onClicked: panel.newTab()
            }
            HeaderButton {
                id: findButton
                glyph: "\u2315"
                tip: qsTr("Поиск по экрану и истории (Ctrl+Shift+G)")
                onClicked: panel.findOpen ? panel.closeFind() : panel.openFind()
            }
            HeaderButton {
                id: historyButton
                glyph: "\u25f4"
                tip: qsTr("История команд проекта")
                onClicked: panel.openHistory(historyButton)
            }
            HeaderButton {
                glyph: "\u21bb"
                tip: qsTr("Перезапустить оболочку")
                onClicked: panel.restartSession()
            }
            HeaderButton {
                glyph: "\u232b"
                tip: qsTr("Очистить экран")
                onClicked: if (tabs.current) tabs.current.clear()
            }
            HeaderButton {
                glyph: "\u2715"
                tip: qsTr("Скрыть терминал (Ctrl+`)")
                onClicked: panel.closeRequested()
            }
        }
    }

    // ── Экран ─────────────────────────────────────────────────────────
    TerminalItem {
        id: view
        // Для смоука (CHUI_DEBUG_UI=links): экран ищется по имени.
        objectName: "terminalItem"
        anchors.fill: parent
        anchors.margins: 6
        visible: !!tabs.current
        session: tabs.current
        // Рабочий каталог вкладки — он же корень проекта: по нему считаются
        // относительные пути в ссылках, как у панели «Вывод».
        projectRoot: panel.workingDirectory
        onLinkActivated: (path, line, column) => panel.linkActivated(path, line, column)
        fontFamily: Theme.monoFont
        pixelSize: 13
        backgroundColor: Theme.islandBg
        foregroundColor: Theme.text
        cursorColor: Theme.accent
        selectionColor: Theme.selection
    }

    // Оболочка не запущена (вышла или не стартовала) — поверх экрана
    // предложение запустить заново с причиной из statusText.
    Rectangle {
        visible: !tabs.current || !tabs.current.running
        anchors.fill: parent
        color: Qt.rgba(0, 0, 0, 0.45)

        ColumnLayout {
            anchors.centerIn: parent
            width: Math.min(parent.width - 40, 420)
            spacing: 10

            Text {
                Layout.fillWidth: true
                text: tabs.current && tabs.current.statusText.length > 0
                      ? tabs.current.statusText
                      : qsTr("Терминал не запущен")
                color: Theme.textSecondary
                font.pixelSize: Theme.fontSize
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
            }
            AppButton {
                Layout.alignment: Qt.AlignHCenter
                text: qsTr("Запустить заново")
                primary: true
                onClicked: panel.restartSession()
            }
        }
    }

    // ── Поиск по экрану и истории ─────────────────────────────────────
    // Панель поверх экрана, как поиск в редакторе (CodeEditorView.findPanel):
    // поле, «N / M», Enter — следующее, Shift+Enter — предыдущее, Esc — закрыть.
    // Подсветку совпадений и сам переход по истории делает TerminalItem:
    // строки — его сетка, а не QML-модель.
    Rectangle {
        id: findPanel
        visible: panel.findOpen
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.margins: 10
        width: Math.min(parent.width - 20, 380)
        height: 34
        radius: Theme.radiusLarge
        color: Theme.surfacePopup
        border.color: Theme.border
        border.width: 1
        z: 10

        AppTextField {
            id: findField
            anchors.left: parent.left
            anchors.leftMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width - findCount.width - 34
            placeholderText: qsTr("Найти в истории…")
            selectByMouse: true
            font.family: Theme.monoFont
            font.pixelSize: Theme.fontSize

            // Контекстное меню — своё, в стиле окна.
            ContextMenu.menu: AppTextContextMenu { editor: findField }

            // Набор в поле перезапускает поиск: подсветка и переход идут за
            // кареткой (TerminalItem::search).
            onTextChanged: view.search(text)

            Keys.onPressed: (event) => {
                // Enter/F3 — следующее, Shift+Enter — предыдущее.
                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                        || event.key === Qt.Key_F3) {
                    if (event.modifiers & Qt.ShiftModifier)
                        view.findPrev()
                    else
                        view.findNext()
                    event.accepted = true
                } else if (event.key === Qt.Key_Escape) {
                    panel.closeFind()
                    event.accepted = true
                }
            }
        }

        Text {
            id: findCount
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            // «3 / 17»: при пустом вводе — прочерк, а не «0 / 0».
            text: view.searchCount === 0
                  ? (findField.text.length > 0 ? qsTr("нет") : "")
                  : (view.searchCurrent + 1) + " / " + view.searchCount
            color: view.searchCount === 0 && findField.text.length > 0 ? Theme.red : Theme.text
            font.family: Theme.monoFont
            font.pixelSize: 12
        }
    }

    // ── История команд ────────────────────────────────────────────────
    // Своя всплывающая панель, а не Menu: список приходит из C++ готовым
    // (новые сначала) и растёт вместе с историей проекта.
    Popup {
        id: historyPopup
        parent: Overlay.overlay
        width: 340
        padding: 6
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        background: Rectangle {
            color: Theme.popup
            radius: Theme.radius
            border.width: 1
            border.color: Theme.border
        }

        contentItem: Column {
            width: historyPopup.availableWidth
            spacing: 2

            Text {
                width: parent.width
                leftPadding: 6
                text: qsTr("История команд: %1").arg(panel.workingDirectory)
                color: Theme.textTertiary
                font.pixelSize: 10
                elide: Text.ElideMiddle
            }

            Text {
                visible: tabs.history.length === 0
                width: parent.width
                leftPadding: 6
                bottomPadding: 4
                text: qsTr("Пока пусто: команда попадает сюда после Enter в этой панели.")
                color: Theme.textDim
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }

            AppListView {
                id: historyList
                width: parent.width
                // Высота по числу строк, но не выше разумного: история бывает
                // длинной, и прокрутка остаётся внутри списка.
                height: Math.min(260, contentHeight)
                visible: tabs.history.length > 0
                clip: true
                model: tabs.history
                ScrollBar.vertical: AppScrollBar { }

                delegate: Item {
                    id: historyRow
                    required property var modelData

                    width: historyList.width
                    height: 24

                    Rectangle {
                        anchors.fill: parent
                        radius: Theme.radius
                        color: entryMouse.containsMouse ? Theme.control : "transparent"
                    }

                    Text {
                        anchors.left: parent.left
                        anchors.leftMargin: 6
                        anchors.right: parent.right
                        anchors.rightMargin: 28
                        anchors.verticalCenter: parent.verticalCenter
                        text: historyRow.modelData
                        color: Theme.textSecondary
                        elide: Text.ElideRight
                        font.family: Theme.monoFont
                        font.pixelSize: Theme.fontSize - 1
                    }

                    // Клик по строке вставляет команду, крестик — забывает её;
                    // вложенная MouseArea не даёт клику уйти в строку.
                    MouseArea {
                        id: entryMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: {
                            historyPopup.close()
                            panel.useHistory(historyRow.modelData)
                        }
                    }

                    Item {
                        anchors.right: parent.right
                        anchors.rightMargin: 4
                        anchors.verticalCenter: parent.verticalCenter
                        width: 18
                        height: 18

                        Text {
                            anchors.centerIn: parent
                            text: "\u00d7"
                            color: forgetMouse.containsMouse ? Theme.text : Theme.textDim
                            font.pixelSize: 12
                        }
                        MouseArea {
                            id: forgetMouse
                            anchors.fill: parent
                            anchors.margins: -2
                            hoverEnabled: true
                            onClicked: tabs.forgetCommand(historyRow.modelData)
                        }
                    }
                }
            }

            Item {
                visible: tabs.history.length > 0
                width: parent.width
                height: 26

                Rectangle {
                    anchors.fill: parent
                    radius: Theme.radius
                    color: clearHover.hovered ? Theme.control : "transparent"
                }
                Text {
                    anchors.left: parent.left
                    anchors.leftMargin: 6
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Очистить историю проекта")
                    color: Theme.textDim
                    font.pixelSize: 11
                }
                HoverHandler { id: clearHover }
                TapHandler {
                    onTapped: {
                        tabs.clearHistory()
                        historyPopup.close()
                    }
                }
            }
        }
    }
}
