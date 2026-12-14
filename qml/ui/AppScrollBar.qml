import QtQuick
import QtQuick.Controls
import ChuiIde

// Полоса прокрутки под тёмную тему. Штатная (Basic) берёт цвет бегунка из
// palette.mid: в тёмном окне он серый-на-сером, а при системной светлой
// палитре и вовсе выбивается из островка. Цвета здесь — Theme.
//
// Бегунок виден, когда мышь в полосе или ленту крутят: в покое списки чище,
// а наведение на правый край показывает, что прокрутка есть. Ширина элемента —
// поле наведения (12 px), сам бегунок уже (6 px): целиться в него не нужно,
// и оно же остаётся, пока бегунок не показан.
//
// Полосы нет совсем, когда содержимое помещается (size == 1): прозрачная
// полоса иначе молча съедала бы клики у правого края строк. policy AlwaysOn
// (блок кода в ленте чата) виден всегда — там полоса сама признак прокрутки.
//
// На ScrollView полосу кладут с геометрией из Basic/ScrollView.qml: у
// ScrollView внутри свой Flickable, и якоря полосе он не ставит.
ScrollBar {
    id: control

    hoverEnabled: true
    implicitWidth: 12
    implicitHeight: 12
    padding: 3
    background: null

    readonly property bool alwaysOn: control.policy === ScrollBar.AlwaysOn
    readonly property bool revealed: control.alwaysOn || control.hovered
                                     || control.pressed
                                     || (control.active && control.size < 1.0)

    visible: control.policy !== ScrollBar.AlwaysOff
             && (control.alwaysOn || control.size < 1.0)

    contentItem: Rectangle {
        implicitWidth: 6
        implicitHeight: 6
        radius: Math.min(width, height) / 2
        color: control.pressed || control.hovered
               ? Theme.scrollbarThumbHover : Theme.scrollbarThumb
        opacity: control.revealed ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: 120 } }
    }
}
