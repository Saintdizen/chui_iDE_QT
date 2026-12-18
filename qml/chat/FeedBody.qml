pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// Тело записи: markdown-блоки ответа, вывод инструмента, текст уведомления.
//
// Общее для всех видов, у которых есть текст (свой вопрос, ответ, карточка
// вызова, уведомление, ошибка). Карточка вопроса и цена шага рисуют текст
// сами — их делегаты этот компонент не ставят.
//
// Тело едет по высоте, а не прыгает: у карточки инструмента оно
// разворачивается и сворачивается по клику, у остальных строк высота нулевая
// или полная. Свёрнутое тело отпускает блоки не сразу, а когда доедет
// высота: иначе при сворачивании текст пропадал бы рывком, а пустота ещё
// 160 мс сокращалась. Как таймер отзвенел — Content (Repeater) отпускает
// делегаты.
Item {
    id: bodyBox

    property string text: ""
    property var blocks: null
    property bool pending: false
    property bool isError: false
    property bool notice: false
    property bool isTool: false
    property bool toolExpanded: false
    // Свой пузырь: заливка акцентная, поэтому текст белый, а не серый.
    property bool own: false
    // Панель чата — ради буфера обмена: у тела ответа его нет.
    property var host: null

    anchors.left: parent.left
    anchors.right: parent.right
    visible: shown || bodyHide.running
    height: shown ? messageBody.implicitHeight : 0
    clip: true

    readonly property bool shown: !isTool || toolExpanded

    // Видимость — от `shown`, а не от `height > 0`: Column-позиционер внутри
    // невидимого элемента implicitHeight не пересчитывает, высота оставалась
    // нулевой и текст в пузыре не рисовался вовсе. Таймер держит тело видимым,
    // пока едет высота сворачивания.
    onShownChanged: if (!shown)
                        bodyHide.restart()

    Timer {
        id: bodyHide
        interval: 180
    }

    // Едет только разворот карточки инструмента. У остальных строк смена
    // содержимого — это переиспользованный делегат (reuseItems), и анимация
    // высоты там была бы дрожью при прокрутке.
    Behavior on height {
        enabled: bodyBox.isTool
        NumberAnimation {
            duration: 160
            easing.type: Easing.OutCubic
        }
    }

    MessageBody {
        id: messageBody
        // Анкоры, а не `parent.width`: у плоского полотна ширина колонки не
        // задана, и тело схлопывалось в нулевую ширину — текст ответа агента
        // просто не рисовался.
        anchors.left: parent.left
        anchors.right: parent.right
        visible: bodyBox.shown || bodyHide.running
        blocks: bodyBox.blocks
        text: bodyBox.text
        pending: bodyBox.pending
        isError: bodyBox.isError
        notice: bodyBox.notice
        isTool: bodyBox.isTool
        toolExpanded: bodyBox.toolExpanded
        own: bodyBox.own
        onCopyRequested: function (code) {
            if (bodyBox.host)
                bodyBox.host.copyToClipboard(code)
        }
    }
}
