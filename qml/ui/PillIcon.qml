// colorizationColor читает tint снаружи, поэтому вложенный эффект объявлен
// связанным: id внешнего значка виден формально (qmllint, P1.9).
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Effects

// Значок пилюли композера: файл pill-<kind>.svg — белый контур на сетке
// 24×24, цвет приходит снаружи через tint. SVG-файл цвет не отдаёт, поэтому
// перекраска идёт MultiEffect'ом — тем же приёмом, что в ToolIcon.
Item {
    id: icon

    // bubble — вопрос, robot — агент, plan — план,
    // lock / key / lockOpen — доступ закрыт / по одному вызову / пол,
    // chip / bolt / sparkle — обычная, быстрая и думающая модель,
    // bulb — размышления,
    // copy / check / retry / edit — действия в ленте (копировать, готово,
    // ещё раз, править),
    // goto / diff / undo — шапка карточки вызова (перейти к файлу, дифф,
    // вернуть как было),
    // info — «Информация о сессии» в статусбаре.
    property string kind: ""
    property color tint: "transparent"

    implicitWidth: 12
    implicitHeight: 12
    // Пустой kind — значка нет: пилюля остаётся текстовой.
    visible: kind.length > 0

    Image {
        id: glyph
        objectName: "pillIconGlyph"
        anchors.fill: parent
        // Имя файла — ровно «pill-<kind>.svg»: те же имена, что в списке
        // видов выше и в icons.qrc, поэтому таблицы соответствия нет.
        source: icon.kind.length > 0 ? "qrc:/icons/pill-" + icon.kind + ".svg" : ""
        // Растр берём по размеру на экране: у значка 12 px штрих 2.6 из 24
        // становится теми же 1.3 px, что рисовал Canvas, и не мылится.
        sourceSize.width: width
        sourceSize.height: height
        fillMode: Image.PreserveAspectFit
        smooth: true
        layer.enabled: true
        layer.effect: MultiEffect {
            colorization: 1.0
            colorizationColor: icon.tint
        }
    }
}
