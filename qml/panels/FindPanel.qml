pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import ChuiIde

// ── Панель поиска и замены редактора ─────────────────────────────────────
// Две строки поверх текста: запрос со счётчиком и замена. Своё состояние —
// два поля; вхождения, история и сама замена — у редактора: только он
// знает документ.
//
// Наружу — сигналы: что набрал человек (needleEdited/replaceEdited) и что
// он попросил сделать (nextRequested, replaceRequested и прочие).
Rectangle {
    id: panel
    objectName: "editorFindPanel"

    // Запрос и строка замены. Ставятся и снаружи (история, прошлый запрос),
    // и из полей; поля обновляются программно, без обратного сигнала.
    property string needle: ""
    property string replaceText: ""
    // Сколько вхождений и какое из них текущее (-1 — ни одного).
    property int hitCount: 0
    property int current: -1
    // Шрифт редактора: поля должны совпадать с текстом по кеглю.
    property font listFont
    // Листание истории: передаёт редактор; false — листать нечего, и
    // клавиша идёт дальше в поле как обычно.
    property var cycleNeedle: function(delta) { return false }
    property var cycleReplace: function(delta) { return false }

    // Набрали (а не поставили программно) запрос/замену.
    signal needleEdited(string text)
    signal replaceEdited(string text)
    signal nextRequested()
    signal prevRequested()
    signal closeRequested()
    signal replaceRequested(string text)
    signal replaceAllRequested(string text)

    width: 460
    // Две строки: поиск и замена. Высота следует за содержимым, а не
    // константа — иначе вторая строка вылезала бы за рамку.
    height: 40 + 36
    radius: Theme.radiusLarge
    color: Theme.surfacePopup
    border.color: Theme.border
    border.width: 1
    z: 10

    onNeedleChanged: {
        if (findField.text !== needle)
            findField.text = needle
    }
    onReplaceTextChanged: {
        if (replaceField.text !== replaceText)
            replaceField.text = replaceText
    }

    // Фокус в поле запроса. Поля живут в самой панели всегда, а не создаются
    // при открытии, поэтому откладывать нечего: отложенный вызов (был
    // Qt.callLater) срабатывал уже после того, как фокус поставили в другое
    // поле, и уводил клавиши мимо него.
    function focusNeedle() {
        findField.forceActiveFocus()
    }
    // Строка замены из прошлого раза — только в пустое поле.
    function setReplaceIfEmpty(text) {
        if (replaceField.text.length === 0)
            replaceField.text = text
    }

    AppTextField {
        id: findField
        objectName: "editorFindField"
        anchors.left: parent.left
        anchors.leftMargin: 8
        anchors.verticalCenter: parent.verticalCenter
        width: parent.width - findCount.width - 76
        placeholderText: qsTr("Найти…")
        text: panel.needle
        selectByMouse: true
        font.family: panel.listFont.family
        font.pixelSize: panel.listFont.pixelSize

        // Контекстное меню — своё, в стиле окна.
        ContextMenu.menu: AppTextContextMenu { editor: findField }

        // Набор перезапускает поиск, но с паузой — это забота редактора
        // (searchTimer): пересчёт вхождений — проход по файлу и подсветка
        // до 2000 мест.
        onTextChanged: {
            if (text !== panel.needle)
                panel.needleEdited(text)
        }

        Keys.onPressed: (event) => {
            // Enter/F3 — следующее, Shift+Enter — предыдущее.
            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                    || event.key === Qt.Key_F3) {
                if (event.modifiers & Qt.ShiftModifier)
                    panel.prevRequested()
                else
                    panel.nextRequested()
                event.accepted = true
            } else if (event.key === Qt.Key_Up || event.key === Qt.Key_Down) {
                // Up/Down — по истории; листать нечего — клавиша идёт
                // дальше, в поле (каретка, выделение).
                if (panel.cycleNeedle(event.key === Qt.Key_Up ? 1 : -1))
                    event.accepted = true
            } else if (event.key === Qt.Key_Escape) {
                panel.closeRequested()
                event.accepted = true
            }
        }
    }

    Text {
        id: findCount
        anchors.right: closeButton.left
        anchors.rightMargin: 8
        anchors.verticalCenter: parent.verticalCenter
        // «3 / 17»: при пустом вводе — пусто, при нуле вхождений — «нет».
        text: panel.hitCount === 0
              ? (panel.needle.length > 0 ? qsTr("нет") : "")
              : (panel.current + 1) + " / " + panel.hitCount
        color: panel.hitCount === 0 && panel.needle.length > 0
               ? Theme.red : Theme.text
        font.family: panel.listFont.family
        font.pixelSize: 12
    }

    AppButton {
        id: closeButton
        outlined: false
        anchors.right: parent.right
        anchors.rightMargin: 4
        anchors.top: parent.top
        anchors.topMargin: 6
        width: 28
        height: 28
        leftPadding: 0
        rightPadding: 0
        text: "×"
        onClicked: panel.closeRequested()
    }

    Row {
        id: replaceRow
        // Не visible: false — строка показывается всегда, но при отсутствии
        // вхождений пустует. Прятать её — значит дёргать высоту панели на
        // каждом нажатии клавиши в поле поиска.
        visible: true
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 8
        anchors.rightMargin: 8
        anchors.top: parent.top
        anchors.topMargin: 42
        spacing: 6

        AppTextField {
            id: replaceField
            objectName: "editorReplaceField"
            // Ширина от панели, а не от Row: у Row width — сумма детей, и
            // parent.width здесь дал бы циклическую зависимость.
            width: panel.width - replaceOne.width - replaceAllButton.width - 30
            placeholderText: qsTr("Заменить на…")
            selectByMouse: true
            font.family: panel.listFont.family
            font.pixelSize: panel.listFont.pixelSize

            // Контекстное меню — своё, в стиле окна.
            ContextMenu.menu: AppTextContextMenu { editor: replaceField }

            // Набрали своё — редактор сбрасывает листание истории.
            onTextChanged: {
                if (text !== panel.replaceText)
                    panel.replaceEdited(text)
            }

            Keys.onPressed: (event) => {
                // Enter из поля замены — заменить текущее и перейти дальше,
                // это привычно по другим редакторам.
                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                    panel.replaceRequested(replaceField.text)
                    event.accepted = true
                } else if (event.key === Qt.Key_Up || event.key === Qt.Key_Down) {
                    // Тот же лист, что у поля запроса: Up — старее,
                    // Down — свежее; листать нечего — клавиша идёт дальше.
                    if (panel.cycleReplace(event.key === Qt.Key_Up ? 1 : -1))
                        event.accepted = true
                } else if (event.key === Qt.Key_Escape) {
                    panel.closeRequested()
                    event.accepted = true
                }
            }
        }

        AppButton {
            id: replaceOne
            text: qsTr("Заменить")
            enabled: panel.hitCount > 0
            onClicked: panel.replaceRequested(replaceField.text)
        }

        AppButton {
            id: replaceAllButton
            enabled: panel.hitCount > 0
            // Необратимая на вид операция — подтверждаем количеством:
            // «Все (17)» лучше, чем диалог на каждый случай.
            text: panel.hitCount > 1 ? qsTr("Все (%1)").arg(panel.hitCount) : qsTr("Все")
            onClicked: panel.replaceAllRequested(replaceField.text)
        }
    }
}
