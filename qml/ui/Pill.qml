pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls

// Пилюля композера: показывает выбранное значение и раскрывает меню вариантов.
// options: [{ key, title }], выбор уходит наружу сигналом picked(key).
// Пилюля, у которой выбирать нечего (selectable = false или options пуст),
// остаётся подписью: меню не открывается, а hint объясняет почему. Это не
// Item.enabled — выключенный элемент не получает и наведения, а hint нужен.
//
// Значок — у каждого варианта свой (options: {key, title, icon, tint}),
// поэтому по пилюле видно не только «Авто», но и о чём она; у невыбранного
// варианта в меню значок того же цвета, что и в пилюле.
Rectangle {
    id: root

    property var options: []
    property string currentKey: ""
    property string caption: "" // необязательная подпись перед значением
    // Есть ли что выбирать вообще: false — пилюля только показывает состояние
    // (например, «Размышления», когда у провайдера нет думающей модели).
    property bool selectable: true
    property string placeholder: "" // текст вместо значения, когда выбора нет
    property string hint: ""        // подсказка при наведении
    // Значок всей пилюли: имя фигуры (см. PillIcon.kind) и цвет. Нужен там,
    // где рисунок не зависит от варианта — например, лампочка «Размышлений»
    // остаётся и при placeholder «нет модели».
    property string icon: ""
    property color tint: "transparent"
    // Прятать ли подпись, оставив только значок. Так живёт пилюля доступа:
    // замок говорит сам за себя, а «Полный доступ» занимал ширину трёх
    // соседних пилюль. Подсказка (hint) и меню вариантов остаются.
    property bool showLabel: true

    signal picked(string key)

    readonly property bool clickable: selectable && options.length > 0
    readonly property var current: {
        for (let i = 0; i < options.length; ++i) {
            if (options[i].key === currentKey)
                return options[i];
        }
        return null;
    }
    readonly property string valueText: current
                                        ? String(current.title)
                                        : (placeholder.length ? placeholder
                                                              : (currentKey || "—"))
    readonly property string label: caption.length ? caption + ": " + valueText : valueText
    // Цвет варианта (tint в options) — приходит строкой, property color его
    // приводит сам. Тот же цвет берёт подпись (labelColor). У выключенной
    // пилюли значок тусклый, как и подпись.
    readonly property string iconKind: icon.length > 0
                                      ? icon
                                      : (current && current.icon ? String(current.icon) : "")
    readonly property color iconColor: tint.a > 0
                                       ? tint
                                       : (current && current.tint ? current.tint
                                                                  : (clickable ? Theme.textSecondary
                                                                               : Theme.textDisabled))
    // Подпись красится тем же цветом, что значок: цвет варианта — это его
    // подпись, а не только рисунок. У выключенной пилюли подпись тусклая.
    readonly property color labelColor: clickable ? iconColor : Theme.textTertiary
    // Без значка прятать нечего: пустое пятно вместо пилюли ничего не скажет,
    // поэтому одинокий текст показывается всегда.
    readonly property bool labelVisible: label.length > 0
                                         && (showLabel || iconKind.length === 0)

    // Пилюля без подписи — квадрат по высоте (значок 12 в 22): ряд не прыгает.
    implicitWidth: labelVisible ? content.implicitWidth + 18 : 22
    implicitHeight: 22
    // Скругление — общее с «+» и отправкой: ряд управления читается как
    // одна полоса, а не «пилюли + квадратные кнопки».
    radius: Theme.radiusLarge
    color: (clickable && (hover.hovered || menu.visible)) ? Theme.controlHover : Theme.control
    border.width: 1
    border.color: menu.visible ? Theme.accent : "transparent"

    Row {
        id: content
        anchors.centerIn: parent
        spacing: 4

        PillIcon {
            anchors.verticalCenter: parent.verticalCenter
            kind: root.iconKind
            tint: root.iconColor
        }

        Text {
            id: labelItem
            anchors.verticalCenter: parent.verticalCenter
            visible: root.labelVisible
            text: root.label
            color: root.labelColor
            font.family: Theme.uiFont
            font.pixelSize: 11
        }
    }

    HoverHandler {
        id: hover
        cursorShape: root.clickable ? Qt.PointingHandCursor : Qt.ArrowCursor
    }

    ToolTip.visible: root.hint.length > 0 && hover.hovered
    ToolTip.text: root.hint
    ToolTip.delay: 600

    TapHandler {
        onTapped: if (root.clickable)
                       menu.visible ? menu.close() : menu.open()
    }

    Popup {
        id: menu
        parent: root
        x: 0
        y: -height - 4
        width: Math.max(root.width, 168)
        padding: 4

        background: Rectangle {
            color: Theme.popup
            radius: Theme.radius
            border.width: 1
            border.color: Theme.border
        }

        contentItem: Column {
            spacing: 1

            Repeater {
                model: root.options

                delegate: Rectangle {
                    id: item
                    required property var modelData
                    // Имя пункта меню для драйвера окна: по ключу варианта,
                    // а не по порядку — «выбрать «Высокую» в пилюле уровня».
                    objectName: "pillOption_" + String(modelData.key)

                    width: menu.width - 8
                    height: 24
                    radius: Theme.radius
                    color: (itemHover.hovered || item.modelData.key === root.currentKey)
                           ? Theme.control : "transparent"

                    // Значок в меню: видно, что означает каждый вариант, ещё
                    // до выбора — тем же цветом, что и в пилюле.
                    PillIcon {
                        anchors.verticalCenter: parent.verticalCenter
                        x: 8
                        width: 12
                        height: 12
                        kind: item.modelData.icon ? String(item.modelData.icon) : ""
                        tint: item.modelData.tint ? item.modelData.tint
                                                  : Theme.textSecondary
                    }

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        x: item.modelData.icon ? 26 : 8
                        width: parent.width - (item.modelData.icon ? 34 : 16)
                        text: String(item.modelData.title)
                        elide: Text.ElideRight
                        color: item.modelData.key === root.currentKey ? Theme.text
                                                                      : Theme.textSecondary
                        font.family: Theme.uiFont
                        font.pixelSize: 12
                    }

                    HoverHandler {
                        id: itemHover
                        cursorShape: Qt.PointingHandCursor
                    }

                    TapHandler {
                        onTapped: {
                            menu.close();
                            root.picked(String(item.modelData.key));
                        }
                    }
                }
            }
        }
    }
}
