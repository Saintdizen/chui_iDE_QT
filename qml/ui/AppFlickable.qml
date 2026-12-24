import QtQuick
import ChuiIde

// Flickable с общим шагом колеса: в UI окна пишется AppFlickable вместо
// Flickable, чтобы скорость прокрутки правилась в одном месте (AppWheel и
// Theme.scrollWheelLines), а не в каждом файле. Всё остальное — как у
// Flickable: это он и есть.
Flickable {
    id: root

    AppWheel { flickTarget: root }
}
