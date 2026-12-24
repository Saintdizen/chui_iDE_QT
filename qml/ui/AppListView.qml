import QtQuick
import ChuiIde

// ListView с общим шагом колеса (см. AppWheel и Theme.scrollWheelLines):
// в UI окна пишется AppListView вместо ListView. Список — сам Flickable,
// поэтому листаем его contentY/contentX, как и у AppFlickable.
ListView {
    id: root

    AppWheel { flickTarget: root }
}
