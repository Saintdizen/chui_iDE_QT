pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// Чип вложения вопроса: файл — именем, картинка — миниатюрой 40×40 с
// кликом на превью. Раньше это был inline-компонент ChatPanel; вынесен в
// отдельный файл вместе с разделением строк ленты по видам (Feed*Row.qml):
// свои inline-компоненты файл отдаёт только себе, а строка ленты теперь
// живёт в своём файле.
Rectangle {
    id: feedChip
    property string label: ""
    property string previewUrl: ""
    readonly property bool image: previewUrl.length > 0
    signal previewed()

    implicitWidth: feedChip.image ? 40 : Math.min(feedLabel.implicitWidth + 14, 194)
    implicitHeight: feedChip.image ? 40 : 20
    radius: Theme.radiusLarge
    color: Theme.control
    // Обводки нет и у картинки: вложение читается самой миниатюрой.
    border.width: 0

    Image {
        anchors.fill: parent
        anchors.margins: 1
        source: feedChip.previewUrl
        fillMode: Image.PreserveAspectCrop
        // Миниатюра, а не полноразмер: 40 px в вёрстке — 40 px в памяти.
        sourceSize.width: 40
        sourceSize.height: 40
        asynchronous: true
        cache: false
        visible: feedChip.image
    }

    TapHandler {
        enabled: feedChip.image
        onTapped: feedChip.previewed()
    }

    Label {
        id: feedLabel
        anchors.centerIn: parent
        width: Math.min(implicitWidth, 180)
        visible: !feedChip.image
        text: feedChip.label
        elide: Text.ElideMiddle
        color: Theme.textSecondary
        font.family: Theme.uiFont
        font.pixelSize: 10
    }
}
