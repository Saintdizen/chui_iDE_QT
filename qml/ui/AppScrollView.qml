import QtQuick
import QtQuick.Controls
import ChuiIde

// ScrollView с общим шагом колеса (см. AppWheel и Theme.scrollWheelLines).
// Свой Flickable у ScrollView спрятан во contentItem — колесо вешаем на сам
// ScrollView и листаем именно его: обработчик на внешнем элементе получает
// событие раньше внутреннего Flickable.
ScrollView {
    id: root

    AppWheel { flickTarget: root.contentItem }
}
