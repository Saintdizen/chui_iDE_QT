// Стиль — не часть модуля ChuiIde, а отдельный ресурс (qml/style/style.qrc),
// поэтому qmllint без -I build не находит импорт ChuiIde и считает обращения
// к Theme «неквалифицированным доступом»; с -I build файл чистый. Запрет
// снимается, когда стиль станет полноценным QML-модулем сборки.
/* qmllint disable import unqualified */
import QtQuick
import QtQuick.Templates as T
import ChuiIde 1.0

// Тултип в стиле приложения — единственный контрол, который приложение берёт
// из своего стиля Qt Quick Controls.
//
// Иначе никак: прикреплённую подсказку (ToolTip.text у элемента) из QML не
// перекрасить — её экземпляр создаёт сам Qt, а фон и текст берутся из
// текущего стиля. Системный стиль (Breeze, Fusion) рисует светлую плашку,
// которая на тёмном окне выглядит чужой.
//
// Файл лежит отдельным модулем ChuiStyle и подключается в src/main.cpp:
// QQuickStyle::setStyle("ChuiStyle"), а системный стиль становится запасным
// (setFallbackStyle) — остальные контролы рисуются им, как и раньше.
T.ToolTip {
    id: control

    // Место подсказки (под элементом, по центру) задаёт стиль: прикреплённая
    // подсказка своих координат не считает.
    x: parent ? (parent.width - implicitWidth) / 2 : 0
    y: -implicitHeight - 3

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)

    margins: 6
    padding: 6
    horizontalPadding: 8

    // Шрифт задан у текста, а не у контрола: прикреплённая подсказка
    // переписывает шрифт контрола шрифтом элемента, у которого её позвали.
    // Кегль — как у пунктов меню (AppMenuItem): подсказка такой же попап.
    contentItem: Text {
        text: control.text
        font.family: Theme.uiFont
        font.pixelSize: Theme.fontSize - 1
        wrapMode: Text.Wrap
        color: Theme.text
    }

    background: Rectangle {
        color: Theme.popup
        radius: Theme.radius
        border.width: 1
        border.color: Theme.border
    }
}
/* qmllint enable import unqualified */
