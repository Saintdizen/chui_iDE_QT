// Чужое окно для сценария: тянет файл из аргумента (после «--») настоящим
// QDrag — на X11 это XDND, как у файлового менеджера. Не фикстура, а отдельный
// процесс и отдельное окно: приложение видит бросок снаружи, а не от себя.
//
//   qml6 tools/scenarios/drag-source.qml -- /tmp/chui-drive-drag/source.txt
// qml6 tools/scenarios/drag-source.qml -- text:просто текст
//
// Второй вид — текст без файлов: его дерево проекта принимать не должно.
// Окно маленькое и лежит поверх приложения (Xvfb — 1280×800, приложение во весь
// экран): точка старта — внутри плашки «перетащить», цель броска — окно
// приложения, куда указывает шаг xdotool drag. Заголовок окна — по нему его
// находит клиент (`fromWindow`): chuiDragSource.
import QtQuick
import QtQuick.Window

Window {
    id: win
    width: 190
    height: 120
    x: 1060
    y: 620
    visible: true
    color: "#20304a"
    title: "chuiDragSource"

    // Что тянем: путь файла или "text:<строка>" — текст без единого url.
    readonly property string payload: {
        const args = Qt.application.arguments
        const cut = args.indexOf("--")
        return cut >= 0 && cut + 1 < args.length ? String(args[cut + 1]) : ""
    }
    readonly property bool textOnly: payload.indexOf("text:") === 0
    readonly property string filePath: textOnly ? "" : payload

    Text {
        anchors.horizontalCenter: parent.horizontalCenter
        y: 6
        color: "#c8d4e8"
        font.pixelSize: 11
        text: win.textOnly ? "текст" : (win.filePath.length ? win.filePath.split("/").pop() : "нет файла")
    }

    Rectangle {
        id: chip
        x: 25
        y: 34
        width: 140
        height: 46
        radius: 6
        color: mouse.pressed ? "#42639c" : "#2c4a7a"
        border.width: 1
        border.color: mouse.containsMouse ? "#88aaff" : "#4466aa"

        Text {
            anchors.centerIn: parent
            color: "white"
            font.pixelSize: 12
            text: "перетащить"
        }

        MouseArea {
            id: mouse
            anchors.fill: parent
            hoverEnabled: true
            drag.target: chip
        }

        Drag.active: mouse.drag.active
        Drag.hotSpot.x: 20
        Drag.hotSpot.y: 20
        Drag.dragType: Drag.Automatic
        Drag.supportedActions: Qt.CopyAction
        Drag.mimeData: win.textOnly
                       ? ({ "text/plain": win.payload.substring(5) })
                       : (win.filePath.length ? ({ "text/uri-list": "file://" + win.filePath }) : ({}))
    }
}
