import QtQuick
import QtQuick.Controls
import ChuiIde

// Счётчик в стиле приложения: поле 24 px по Theme.surface с рамкой
// Theme.border (в фокусе — accent), стрелки ▲▼ справа. Штатный SpinBox
// базового стиля рисовал голубые кнопки и чужую рамку; до этого та же
// вёрстка жила прямо внутри страницы настроек AI.
SpinBox {
    id: box

    implicitWidth: 110
    implicitHeight: 24
    padding: 0
    hoverEnabled: true
    font.family: Theme.uiFont
    font.pixelSize: 12
    font.variableAxes: Theme.textAxes

    contentItem: TextInput {
        id: edit
        text: box.textFromValue(box.value, box.locale)
        color: box.enabled ? Theme.text : Theme.textDisabled
        font: box.font
        leftPadding: 10
        rightPadding: box.up.indicator.width + 4
        selectionColor: Theme.accent
        selectedTextColor: Theme.text
        horizontalAlignment: Qt.AlignLeft
        verticalAlignment: TextInput.AlignVCenter
        readOnly: !box.editable
        validator: box.validator
        inputMethodHints: Qt.ImhFormattedNumbersOnly
        clip: true
        selectByMouse: true

        // Ввод руками заканчивается на уходе из поля: значение — из набранного,
        // а текст — обратно из value, если набрали мусор или вышли за пределы.
        onEditingFinished: {
            const typed = parseInt(text, 10);
            if (!isNaN(typed))
                box.value = Math.max(box.from, Math.min(box.to, typed));
            text = box.textFromValue(box.value, box.locale);
        }
    }

    // Пока поле не в фокусе, текст следует за value (кнопки, сброс настроек).
    Binding {
        target: edit
        property: "text"
        value: box.textFromValue(box.value, box.locale)
        when: !edit.activeFocus
        restoreMode: Binding.RestoreBindingOrValue
    }

    up.indicator: Item {
        x: box.width - width - 1
        y: 1
        width: 18
        height: box.height / 2 - 1

        Text {
            anchors.centerIn: parent
            text: "▲"
            color: box.up.pressed ? Theme.text : Theme.textTertiary
            font.pixelSize: 7
        }
    }

    down.indicator: Item {
        x: box.width - width - 1
        y: box.height / 2
        width: 18
        height: box.height / 2 - 1

        Text {
            anchors.centerIn: parent
            text: "▼"
            color: box.down.pressed ? Theme.text : Theme.textTertiary
            font.pixelSize: 7
        }
    }

    background: Rectangle {
        radius: Theme.radius
        color: Theme.surface
        border.width: 1
        border.color: box.activeFocus ? Theme.accent
                                      : box.hovered ? Theme.borderHover : Theme.border
        Behavior on border.color { ColorAnimation { duration: 90 } }
    }
}
