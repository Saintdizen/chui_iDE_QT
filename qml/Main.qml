import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

ApplicationWindow {
    id: root
    width: 1280
    height: 800
    visible: true
    title: root.ctrl && root.ctrl.activeFileName !== "" ? root.ctrl.activeFileName : qsTr("chui_iDE")
    color: Theme.background

    // Кастомная шапка: убираем нативную рамку окна
    flags: Qt.Window | Qt.FramelessWindowHint

    property string statusText: ""

    readonly property var ctrl: controller

    function toggleMaximize() {
        if (root.visibility === Window.Maximized)
            root.showNormal();
        else
            root.showMaximized();
    }

    // ----------------------------------------------------------------
    // Шапка окна: меню, вкладки, кнопки управления
    // ----------------------------------------------------------------
    header: Rectangle {
        id: titleBar
        implicitHeight: 36
        color: Theme.background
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

            // --- Вкладки документов ---
            TabStrip {
                Layout.fillWidth: true
                Layout.preferredHeight: titleBar.height
                Layout.minimumWidth: 120
                controller: root.ctrl
            }

            // --- Кнопки управления окном ---
            Row {
                spacing: 0
                height: titleBar.height

                component WinButton: Rectangle {
                    id: btn
                    property string glyph
                    property bool danger: false
                    signal clicked()
                    width: 46
                    height: titleBar.height
                    color: hoverHandler.hovered
                           ? (btn.danger ? "#e81123" : Theme.surface)
                           : "transparent"
                    Text {
                        anchors.centerIn: parent
                        text: btn.glyph
                        color: btn.danger && hoverHandler.hovered ? "#ffffff" : Theme.text
                        font.pixelSize: Theme.fontSize + 2
                    }
                    HoverHandler { id: hoverHandler }
                    TapHandler {
                        acceptedButtons: Qt.LeftButton
                        onTapped: btn.clicked()
                    }
                }

                WinButton { glyph: "\u2014"; onClicked: root.showMinimized() }
                WinButton {
                    glyph: root.visibility === Window.Maximized ? "\u2750" : "\u25A1"
                    onClicked: root.toggleMaximize()
                }
                WinButton { glyph: "\u2715"; danger: true; onClicked: root.close() }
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

    RowLayout {
        anchors.fill: parent
        spacing: 0

        ProjectPanel {
            Layout.preferredWidth: 240
            Layout.fillHeight: true
            controller: root.ctrl
        }

        EditorPane {
            Layout.fillWidth: true
            Layout.fillHeight: true
            controller: root.ctrl
        }
    }

    footer: StatusBar {
        height: 24
        controller: root.ctrl
        message: root.statusText
    }

    Connections {
        target: root.ctrl
        function onStatusTextChanged() { root.statusText = root.ctrl ? root.ctrl.statusText : "" }
    }
}
