pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

Rectangle {
    id: strip
    // Табы живут в шапке островка, но по цвету сливаются с телом редактора.
    color: Theme.islandBg
    implicitHeight: Theme.headerHeight
    // Полоса табов — это шапка островка: её верхние углы повторяют дугу
    // островка, иначе фон табов закрашивает скругление.
    topLeftRadius: Theme.islandRadius - 1
    topRightRadius: Theme.islandRadius - 1

    property var controller: null
    // Вкладка, которую ждёт подтверждения на закрытие с потерей правок.
    property int pendingIndex: -1
    // Вкладка, по которой щёлкнули правой кнопкой: меню работает с ней, а не
    // с активной. Правый щелчок вкладку не переключает — так же, как в дереве
    // и в чужих IDE. Номер нужен командам «закрыть другие/все» и «копировать»
    // (путь берётся у той же вкладки).
    property int menuIndex: -1
    property string menuPath: ""

    ListView {
        id: tabList
        anchors.fill: parent
        // Отступ полосы от левого края островка — как у чипа сверху (3 px):
        // первая вкладка не липнет к скруглению шапки.
        anchors.leftMargin: 3
        orientation: ListView.Horizontal
        clip: true
        spacing: 4
        model: strip.controller ? strip.controller.documents : null
        currentIndex: strip.controller ? strip.controller.activeIndex : -1

        delegate: Item {
            id: tabItem
            required property int index
            // Роли DocumentModel: имя и несохранённые правки.
            required property string fileName
            required property bool modified

            readonly property bool current: strip.controller
                                            ? strip.controller.activeIndex === tabItem.index
                                            : false

            // Ширина по тексту, как у чипа композера: подпись не шире 150,
            // поля по 8 px и зазор 6 px до крестика.
            width: Math.max(58, Math.min(label.implicitWidth, 150) + 32)
            height: strip.height

            // Вкладка — чип композера: скругление 6, заливка Theme.control
            // у активной и под курсором, без обводки.
            Rectangle {
                id: pill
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
                elide: Text.ElideMiddle
                text: tabItem.fileName
                      ? (tabItem.modified ? "\u2022 " + tabItem.fileName : tabItem.fileName)
                      : ""
                color: tabItem.current ? Theme.text : Theme.textSecondary
                font.family: Theme.uiFont
                font.pixelSize: 11
            }

            MouseArea {
                id: tabMouse
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                onClicked: (m) => {
                    if (!strip.controller)
                        return
                    if (m.button === Qt.RightButton) {
                        strip.openTabMenu(tabItem.index)
                        return
                    }
                    strip.controller.setActiveIndex(tabItem.index)
                }
            }

            // Перестановка вкладки перетаскиванием вдоль полосы (как в чужих IDE):
            // переезд делает модель (moveTab), а полоса просто перерисовывается.
            // Обычный щелчок остаётся щелчком — обработчик включается только
            // после порога движения и забирает захват у MouseArea.
            DragHandler {
                id: tabDrag
                target: null
                property int fromIndex: -1

                onActiveChanged: if (active) fromIndex = tabItem.index
                onCentroidChanged: {
                    if (!active || !strip.controller)
                        return
                    // Координата курсора — в координатах содержимого списка,
                    // чтобы прокрутка полосы не сбивала попадание.
                    const point = strip.mapFromItem(null, tabDrag.centroid.scenePosition)
                    const target = strip.indexAt(point.x + tabList.contentX)
                    if (target < 0 || target === fromIndex)
                        return
                    if (strip.controller.moveTab(fromIndex, target))
                        fromIndex = target
                }
            }

            // Крестик как у чипа: 12 px, гаснет до textTertiary и светлеет
            // до Theme.text под своим курсором.
            Text {
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                text: "\u00d7"
                color: crossMouse.containsMouse ? Theme.text : Theme.textTertiary
                font.pixelSize: 12

                MouseArea {
                    id: crossMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    anchors.margins: -4
                    onClicked: {
                        if (!strip.controller)
                            return
                        strip.requestClose(tabItem.index)
                    }
                }
            }
        }
    }

    // Закрытие вкладки с подтверждением, если есть несохранённые правки.
    function requestClose(index) {
        if (!controller || index < 0)
            return
        const doc = controller.documentAt(index)
        if (doc && doc.modified) {
            pendingIndex = index
            closeDialog.open()
            return
        }
        controller.closeTab(index)
    }

    Shortcut { sequences: ["Ctrl+W"]; onActivated: strip.requestClose(strip.controller ? strip.controller.activeIndex : -1) }

    // Переключение вкладок с клавиатуры. Ctrl+Tab идёт по истории активаций —
    // туда, где работали, — а Ctrl+1..9 берёт номер в полосе (как в чужих IDE).
    Shortcut {
        sequences: ["Ctrl+Tab"]
        autoRepeat: false
        onActivated: if (strip.controller) strip.controller.cycleTab(1)
    }
    Shortcut {
        sequences: ["Ctrl+Shift+Tab"]
        autoRepeat: false
        onActivated: if (strip.controller) strip.controller.cycleTab(-1)
    }
    Shortcut { sequences: ["Ctrl+1"]; onActivated: if (strip.controller) strip.controller.activateTabNumber(1) }
    Shortcut { sequences: ["Ctrl+2"]; onActivated: if (strip.controller) strip.controller.activateTabNumber(2) }
    Shortcut { sequences: ["Ctrl+3"]; onActivated: if (strip.controller) strip.controller.activateTabNumber(3) }
    Shortcut { sequences: ["Ctrl+4"]; onActivated: if (strip.controller) strip.controller.activateTabNumber(4) }
    Shortcut { sequences: ["Ctrl+5"]; onActivated: if (strip.controller) strip.controller.activateTabNumber(5) }
    Shortcut { sequences: ["Ctrl+6"]; onActivated: if (strip.controller) strip.controller.activateTabNumber(6) }
    Shortcut { sequences: ["Ctrl+7"]; onActivated: if (strip.controller) strip.controller.activateTabNumber(7) }
    Shortcut { sequences: ["Ctrl+8"]; onActivated: if (strip.controller) strip.controller.activateTabNumber(8) }
    Shortcut { sequences: ["Ctrl+9"]; onActivated: if (strip.controller) strip.controller.activateTabNumber(9) }

    // ------------------------------------------------------------------
    // Копирование пути и имени вкладки
    // ------------------------------------------------------------------
    // Меню правой кнопки. Текст и причину отказа считает C++ (PathText): те же
    // три формы, что в меню дерева, — иначе «копировать путь» из дерева и из
    // вкладки давало бы разные строки для одного файла.
    function openTabMenu(index) {
        if (!controller || index < 0)
            return
        const doc = controller.documentAt(index)
        menuIndex = index
        menuPath = doc ? doc.filePath : ""
        tabMenu.popup()
    }

    // Номер вкладки под координатой полосы (в координатах содержимого списка):
    // перетаскивание считает цель по центрам вкладок — так же чувствуется
    // и в чужих IDE. Не созданная (прокрученная) вкладка в счёт не идёт.
    function indexAt(x) {
        let best = -1
        let bestDistance = Number.MAX_VALUE
        for (let i = 0; i < tabList.count; ++i) {
            const item = tabList.itemAtIndex(i)
            if (!item)
                continue
            const distance = Math.abs(item.x + item.width / 2 - x)
            if (distance < bestDistance) {
                bestDistance = distance
                best = i
            }
        }
        return best
    }

    // Корень проекта — у контроллера (у вкладки "своего дерева" нет).
    // Несохранённый буфер пути не имеет — так и говорим словами.
    function copyPath(form) {
        const root = strip.controller && strip.controller.projectPath
              ? strip.controller.projectPath : ""
        const result = ClipboardHelper.copyPath(strip.menuPath, form, root)
        // Подтверждение — прикреплённая подсказка: она встаёт под полосой сама
        // (координаты не угадываются) и гаснет сама, не сдвигая ни вкладки,
        // ни текст под ними.
        ToolTip.text = result.ok ? qsTr("Скопировано: %1").arg(result.text) : result.reason
        ToolTip.visible = true
    }

    AppMenu {
        id: tabMenu

        AppMenuItem {
            objectName: "tabCopyPath"
            text: qsTr("Копировать путь")
            enabled: strip.menuPath.length > 0
            onTriggered: strip.copyPath("path")
        }
        AppMenuItem {
            objectName: "tabCopyRelative"
            text: qsTr("Копировать относительный путь")
            enabled: strip.menuPath.length > 0
            onTriggered: strip.copyPath("relative")
        }
        AppMenuItem {
            objectName: "tabCopyName"
            text: qsTr("Копировать имя")
            enabled: strip.menuPath.length > 0
            onTriggered: strip.copyPath("name")
        }
        AppMenuSeparator {}
        // Закрытие пачкой: изменённые вкладки при этом не теряются — их
        // оставляет контроллер и говорит об этом в статусе.
        AppMenuItem {
            objectName: "tabClose"
            text: qsTr("Закрыть")
            enabled: strip.menuIndex >= 0
            onTriggered: strip.requestClose(strip.menuIndex)
        }
        AppMenuItem {
            objectName: "tabCloseOthers"
            text: qsTr("Закрыть другие")
            enabled: strip.controller && strip.controller.tabCount > 1
            onTriggered: if (strip.controller) strip.controller.closeOtherTabs(strip.menuIndex)
        }
        AppMenuItem {
            objectName: "tabCloseSaved"
            text: qsTr("Закрыть сохранённые")
            enabled: strip.controller && strip.controller.tabCount > 0
            onTriggered: if (strip.controller) strip.controller.closeSavedTabs()
        }
        AppMenuItem {
            objectName: "tabCloseAll"
            text: qsTr("Закрыть все")
            enabled: strip.controller && strip.controller.tabCount > 0
            onTriggered: if (strip.controller) strip.controller.closeAllTabs()
        }
        AppMenuSeparator {}
        AppMenuItem {
            objectName: "tabSaveAll"
            text: qsTr("Сохранить все")
            enabled: strip.controller && strip.controller.tabCount > 0
            onTriggered: if (strip.controller) strip.controller.saveAll()
        }
    }

    // Своей строки сообщений у редактора нет: подтверждение копирования говорит
    // подсказкой и гаснет само.
    ToolTip.delay: 0
    ToolTip.timeout: 2500

    Dialog {
        id: closeDialog
        parent: Overlay.overlay
        anchors.centerIn: Overlay.overlay
        modal: true
        width: 360
        title: qsTr("Есть несохранённые изменения")
        standardButtons: Dialog.NoButton

        background: Rectangle {
            color: Theme.surface
            radius: Theme.popupRadius
            border.color: Theme.border
        }

        Label {
            width: parent.width
            text: qsTr("Закрыть вкладку без сохранения?")
            wrapMode: Text.WordWrap
            color: Theme.text
        }

        footer: Row {
            anchors.right: parent.right
            spacing: 8

            Button {
                text: qsTr("Отмена")
                onClicked: closeDialog.close()
            }
            Button {
                text: qsTr("Закрыть без сохранения")
                onClicked: {
                    if (strip.controller)
                        strip.controller.closeTab(strip.pendingIndex)
                    closeDialog.close()
                }
            }
        }
    }
}
