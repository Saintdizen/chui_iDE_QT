import QtQuick
import QtQuick.Controls

// TreeView с общим шагом колеса (см. AppWheel и Theme.scrollWheelLines):
// в UI окна пишется AppTreeView вместо TreeView. Дерево — тоже Flickable
// (QQuickTableView), так что шаг тот же, что у списков и панелей.
TreeView {
    id: root

    AppWheel { flickTarget: root }
}
