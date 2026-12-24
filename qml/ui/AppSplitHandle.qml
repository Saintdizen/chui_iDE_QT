import QtQuick
import QtQuick.Controls
import ChuiIde

// Разделитель областей — ручка SplitView: щель в islandGap, в которой на
// наведении и перетаскивании проступает акцентная полоска. Ставится в
// handle: и повторяет orientation родителя, иначе полоска встанет поперёк
// щели.
Item {
    id: handle

    // Ориентация родительского SplitView: Qt.Horizontal — ручка
    // вертикальная (делит левое и правое), Qt.Vertical — горизонтальная
    // (делит верх и низ).
    property int orientation: Qt.Horizontal

    readonly property bool horizontalBar: handle.orientation === Qt.Vertical

    implicitWidth: horizontalBar ? 0 : Theme.islandGap
    implicitHeight: horizontalBar ? Theme.islandGap : 0

    Rectangle {
        anchors.centerIn: parent
        width: handle.horizontalBar ? parent.width * 0.25 : 2
        height: handle.horizontalBar ? 2 : parent.height * 0.25
        radius: Math.min(width, height) / 2
        color: Theme.accent
        opacity: SplitHandle.pressed ? 1 : SplitHandle.hovered ? 0.7 : 0

        Behavior on opacity { NumberAnimation { duration: 110 } }
    }
}
