import QtQuick
import ChuiIde

// Вкладка документа — атом второго уровня: чип с именем файла, отметкой
// несохранённых правок и крестиком закрытия. Ничего не знает о модели и
// контроллере: полоса вкладок (TabStrip) собирается из этих атомов и сама
// решает, что делать по clicked/closeClicked.
//
// Снаружи открыто только содержимое вкладки: title, modified, current,
// closable. Скругление, цвета, шрифт и ширины зашиты темой.
Item {
    id: tab

    property string title: ""
    property bool modified: false
    property bool current: false
    property bool closable: true

    signal clicked()
    signal closeClicked()

    readonly property bool hovered: tabMouse.containsMouse

    // Ширина по тексту, как у чипа композера: подпись не шире 150,
    // поля по 8 px и зазор 6 px до крестика.
    implicitWidth: Math.max(58, labelWidth + (tab.closable ? 32 : 16))
    implicitHeight: Theme.headerHeight

    // Полная подпись без обрезки — мера для ширины вкладки. Видимый label
    // элайдится, и его implicitWidth для расчёта не годится.
    Text {
        id: measure
        visible: false
        text: tab.modified && tab.title.length > 0 ? "\u2022 " + tab.title : tab.title
        font.family: Theme.uiFont
        font.pixelSize: 11
    }

    readonly property real labelWidth: Math.min(measure.implicitWidth, 150)

    // Вкладка — чип композера: скругление 6, заливка Theme.control у
    // активной и под курсором, без обводки.
    Rectangle {
        anchors.fill: parent
        anchors.topMargin: 3
        anchors.bottomMargin: 3
        radius: Theme.radiusLarge
        color: tab.current || tab.hovered ? Theme.control : "transparent"

        Behavior on color { ColorAnimation { duration: 90 } }
    }

    Text {
        id: label
        anchors.left: parent.left
        anchors.leftMargin: 8
        anchors.right: parent.right
        anchors.rightMargin: tab.closable ? 24 : 8
        anchors.verticalCenter: parent.verticalCenter
        elide: Text.ElideMiddle
        text: tab.modified && tab.title.length > 0 ? "\u2022 " + tab.title : tab.title
        color: tab.current ? Theme.text : Theme.textSecondary
        font.family: Theme.uiFont
        font.pixelSize: 11
    }

    // Крестик как у чипа: 12 px, гаснет до textTertiary и светлеет до
    // Theme.text под своим курсором.
    Text {
        id: closeBtn
        visible: tab.closable
        anchors.right: parent.right
        anchors.rightMargin: 8
        anchors.verticalCenter: parent.verticalCenter
        text: "\u00d7"
        color: crossMouse.containsMouse ? Theme.text : Theme.textTertiary
        font.pixelSize: 12

        MouseArea {
            id: crossMouse
            anchors.fill: parent
            anchors.margins: -4
            hoverEnabled: true
            onClicked: tab.closeClicked()
        }
    }

    MouseArea {
        id: tabMouse
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton
        onClicked: tab.clicked()
    }
}
