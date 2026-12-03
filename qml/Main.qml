import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

ApplicationWindow {
    id: root
    width: 1280
    height: 800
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

    property string statusText: ""

    // Имя проекта для шапки: последний сегмент projectPath.
    readonly property string projectName: {
        const p = root.ctrl ? root.ctrl.projectPath : "";
        if (!p)
            return "";
        const i = p.lastIndexOf("/");
        return i >= 0 ? (p.substring(i + 1) || p) : p;
    }

    readonly property var ctrl: controller

    function toggleMaximize() {
        if (root.visibility === Window.Maximized)
            root.showNormal();
        else
            root.showMaximized();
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
            spacing: 4

            // --- Пункты меню ---
            Row {
                id: menuRow
                spacing: 2
                Layout.alignment: Qt.AlignVCenter
                Layout.preferredWidth: implicitWidth
                Repeater {
                    model: [
                        { label: qsTr("Файл"),  items: [
                            { t: qsTr("Новый файл"), k: "Новый", a: "new" },
                            { t: qsTr("Сохранить"),   k: "Сохранить", a: "save" },
                            { sep: true },
                            { t: qsTr("Выход"),       k: "", a: "quit" }
                        ] },
                        { label: qsTr("Вид"),   items: [
                            { t: qsTr("Развернуть"), k: "", a: "maximize" }
                        ] }
                    ]
                    delegate: Item {
                        id: menuItem
                        width: menuLabel.implicitWidth + 16
                        height: titleBar.height
                        property bool hovered: false

                        Text {
                            id: menuLabel
                            anchors.centerIn: parent
                            text: modelData.label
                            color: menuItem.hovered ? Theme.text : Theme.textDim
                            font.pixelSize: Theme.fontSize
                        }
                        HoverHandler {
                            onHoveredChanged: menuItem.hovered = hovered
                        }
                        TapHandler {
                            acceptedButtons: Qt.LeftButton
                            onTapped: {
                                var p = menuItem.mapToItem(menuPopup.parent, 0, menuItem.height);
                                menuPopup.items = modelData.items;
                                menuPopup.x = p.x;
                                menuPopup.y = p.y;
                                menuPopup.open();
                            }
                        }
                    }
                }
            }

            // --- Вкладки документов: живут в шапке островка редактора ---

            // Распорка: выталкивает кнопки управления к правому краю шапки.
            Item { Layout.fillWidth: true; Layout.preferredWidth: 0 }

            // --- Кнопки управления окном ---
            WindowControls {
                target: root
                Layout.fillHeight: true
            }
        }
    }

    // Всплывающее меню шапки (общий объект)
    Popup {
        id: menuPopup
        property var items: []
        padding: 0
        background: Rectangle {
            implicitWidth: 200
            color: Theme.surface
            border.color: Theme.border
            radius: 4
        }
        contentItem: Column {
            Repeater {
                model: menuPopup.items
                delegate: Item {
                    width: 200
                    height: modelData.sep ? 9 : 28
                    Rectangle {
                        visible: !!modelData.sep
                        anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter
                                  leftMargin: 8; rightMargin: 8 }
                        height: 1
                        color: Theme.border
                    }
                    Rectangle {
                        visible: !modelData.sep
                        anchors.fill: parent
                        color: mh.hovered ? Theme.background : "transparent"
                        Text {
                            anchors { left: parent.left; verticalCenter: parent.verticalCenter; leftMargin: 12 }
                            text: modelData.sep ? "" : modelData.t
                            color: Theme.text
                            font.pixelSize: Theme.fontSize
                        }
                        HoverHandler { id: mh }
                        TapHandler {
                            acceptedButtons: Qt.LeftButton
                            enabled: !modelData.sep
                            onTapped: {
                                menuPopup.close();
                                switch (modelData.a) {
                                case "new":      if (root.ctrl) root.ctrl.newUntitled(); break;
                                case "save":     if (root.ctrl) root.ctrl.save(); break;
                                case "quit":     Qt.quit(); break;
                                case "maximize": root.toggleMaximize(); break;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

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
    // справа, между ними перетаскиваемый сплиттер. Островки вплотную к шапке,
    // статусбару и краям окна — щели есть только между ними.
    // ----------------------------------------------------------------
    SplitView {
        id: workspace
        anchors.fill: parent
        padding: 0
        // spacing даёт щель по вертикали (между островками) и ширину сплиттера;
        // внешних отступов сверху/снизу из-за него быть не должно.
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
                radius: 1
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
                anchors.fill: parent
                controller: root.ctrl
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
            titleBar: tabHeader

            Component {
                id: tabHeader
                TabStrip {
                    anchors.fill: parent
                    controller: root.ctrl
                }
            }

            EditorPane {
                anchors.fill: parent
                controller: root.ctrl
            }
        }
    }

    footer: StatusBar {
        id: statusBar
        height: 24
        controller: root.ctrl
        message: root.statusText
    }

    Connections {
        target: root.ctrl
        function onStatusTextChanged() { root.statusText = root.ctrl ? root.ctrl.statusText : "" }
    }
}
