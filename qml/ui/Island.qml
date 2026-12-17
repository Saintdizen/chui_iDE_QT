import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Island — «островок»: скруглённая панель на фоне окна.
//
// Даёт общую рамку/фон/отступ и слот заголовка (title). Содержимое кладётся
// внутрь content: Layout-контейнера, который уже растягивается на всю площадь
// под заголовком.
Rectangle {
    id: island

    property string title: ""
    property Component titleBar: null
    // Содержимое островка: сюда кладут проводник / редактор.
    default property alias content: body.data

    // Заголовок можно спрятать — например, у редактора он свой (табы).
    property bool headerVisible: true
    // Фон островка: по умолчанию панельный, но можно переопределить.
    property color backgroundColor: Theme.panel
    // Фон шапки: по умолчанию попап-ступень, но шапка может сливаться
    // с телом — так живёт полоса табов терминала, как у редактора.
    property color headerColor: Theme.panelAlt

    color: backgroundColor
    radius: Theme.islandRadius
    border.color: Theme.border
    border.width: 1
    clip: true

    // Линия под шапкой: выключаем, когда шапка сливается с телом (полоса табов).
    property bool headerSeparator: true

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 1
        spacing: 0

        Rectangle {
            id: header
            Layout.fillWidth: true
            implicitHeight: Theme.headerHeight
            visible: island.headerVisible
            color: island.headerColor
            // clip режет по прямоугольнику: верхние углы шапки скругляем сами,
            // иначе она закрашивает дугу островка квадратом.
            topLeftRadius: Theme.islandRadius - 1
            topRightRadius: Theme.islandRadius - 1

            // Кастомный заголовок — заменяет собой стандартный Label.
            Loader {
                anchors.fill: parent
                visible: island.titleBar !== null
                sourceComponent: island.titleBar
            }

            Label {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                visible: island.titleBar === null
                text: island.title
                elide: Text.ElideMiddle
                color: Theme.textDim
                font.variableAxes: Theme.boldAxes
                font.pixelSize: 11
                verticalAlignment: Text.AlignVCenter
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Theme.border
                visible: island.headerSeparator
            }
        }

        Item {
            id: body
            Layout.fillWidth: true
            Layout.fillHeight: true
        }
    }
}
