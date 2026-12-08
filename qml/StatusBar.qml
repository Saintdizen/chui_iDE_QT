pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import ChuiIde

Rectangle {
    id: bar
    // Прозрачна: фон и скругления рисует слой окна, иначе статусбар
    // закрывал бы нижние углы своим прямоугольником.
    color: "transparent"

    property var controller: null

    // Нажали ⓘ — окно «Информация о сессии» открывает Main: статусбар знает
    // только про контроллер документа, а окно — про чат и счёт провайдера.
    signal sessionInfoRequested()

    // ── ход агента ───────────────────────────────────────────────────────
    // Переехало из композера: там эти строки отнимали высоту у поля ввода,
    // а состояние хода — такая же общая справка, как счётчики диагностики.
    property int turnSeconds: 0

    readonly property int phase: ChatController.turnPhase === "thinking" ? 0
                                : ChatController.turnPhase === "tool" ? 1
                                : ChatController.turnPhase === "answer" ? 2
                                : -1
    // Пауза ask_user ставит busy = false, но ход жив. А «ответ» busy гасит
    // в том же обработчике, поэтому третью стадию держит таймер.
    readonly property bool turnVisible: phase >= 0
                                        && (ChatController.busy
                                            || ChatController.promptPending
                                            || answerFlash.running)

    Timer {
        id: answerFlash
        interval: 1500
    }

    // Секунды хода: тикают, только пока агент работает.
    Timer {
        id: turnClock
        interval: 1000
        repeat: true
        running: ChatController.busy
        onRunningChanged: if (!running) bar.turnSeconds = 0
        onTriggered: bar.turnSeconds += 1
    }

    Connections {
        target: ChatController
        function onTurnPhaseChanged() {
            if (ChatController.turnPhase === "answer")
                answerFlash.restart();
        }
    }

    // Стадия хода иконками: думает → инструмент → ответ. Текущая — акцентом,
    // пройденные — обычным текстом, будущие тусклые: ряд читается как ход,
    // а не как три тега. Слов в нём нет: подпись дублировала бы строку
    // рядом и отнимала место у имени инструмента.
    RowLayout {
        id: rowPhase
        anchors.right: bar.turnVisible ? rowTurn.left : infoButton.left
        anchors.rightMargin: 10
        anchors.verticalCenter: parent.verticalCenter
        spacing: 5
        visible: bar.turnVisible

        Repeater {
            model: ["think", "tool", "answer"]
            delegate: PhaseIcon {
                required property int index
                required property string modelData
                kind: modelData
                tint: index === bar.phase ? Theme.accent
                      : index < bar.phase ? Theme.textSecondary
                                          : Theme.textDisabled
            }
        }
    }

    // Спиннер, инструмент, токены и время хода. При паузе ask_user вращение
    // стоит (busy гаснет), но строка остаётся: ход не завершён. Номера шага
    // здесь нет — он есть в ленте, а сюда влезает только суть.
    RowLayout {
        id: rowTurn
        anchors.right: infoButton.left
        anchors.rightMargin: 12
        anchors.verticalCenter: parent.verticalCenter
        spacing: 6
        visible: bar.turnVisible

        Item {
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: 12
            implicitHeight: 12

            Canvas {
                anchors.fill: parent
                onPaint: {
                    const ctx = getContext("2d");
                    ctx.reset();
                    ctx.strokeStyle = Theme.accent;
                    ctx.lineWidth = 1.6;
                    ctx.lineCap = "round";
                    ctx.beginPath();
                    ctx.arc(width / 2, height / 2, width / 2 - 1.4,
                            0, Math.PI * 1.4);
                    ctx.stroke();
                }
            }

            RotationAnimator on rotation {
                from: 0
                to: 360
                duration: 900
                loops: Animation.Infinite
                running: ChatController.busy
            }
        }

        Text {
            id: turnText
            Layout.alignment: Qt.AlignVCenter
            Layout.maximumWidth: 340
            Layout.preferredWidth: Math.min(implicitWidth, 340)
            text: ChatController.statusText
                  + (bar.turnSeconds > 0 ? " · " + bar.turnSeconds + " с" : "")
            color: Theme.textTertiary
            font.family: Theme.uiFont
            font.pixelSize: Theme.fontSize - 2
            elide: Text.ElideLeft
        }
    }

    // Счётчики диагностики: видны всегда, даже когда панель «Проблемы» скрыта,
    // иначе ошибка сервера потеряется в закрытой панели.
    Text {
        id: diagnosticsText
        anchors.right: infoButton.left
        anchors.rightMargin: 12
        anchors.verticalCenter: parent.verticalCenter
        readonly property var diagnostics: bar.controller ? bar.controller.diagnostics : null
        visible: diagnostics !== null
                 && (diagnostics.errorCount > 0 || diagnostics.warningCount > 0)
        text: diagnostics
              ? "⛔ " + diagnostics.errorCount + "  ⚠ " + diagnostics.warningCount
              : ""
        color: diagnostics && diagnostics.errorCount > 0 ? Theme.textError : Theme.warning
        font.pixelSize: Theme.fontSize - 1
    }

    // Кнопка «Информация о сессии»: модель, сервер, токены хода и остаток
    // на счёте провайдера. Значок, а не слово: место в статусбаре занимают
    // счётчики диагностики.
    Rectangle {
        id: infoButton
        anchors.right: parent.right
        anchors.rightMargin: 12
        anchors.verticalCenter: parent.verticalCenter
        width: 18
        height: 16
        radius: Theme.radius
        color: infoHover.hovered ? Theme.control : "transparent"
        border.width: 1
        border.color: infoHover.hovered ? Theme.borderHover : Theme.border

        Text {
            anchors.centerIn: parent
            text: "ⓘ"
            color: Theme.textDim
            font.pixelSize: Theme.fontSize - 2
        }

        HoverHandler { id: infoHover }
        TapHandler {
            acceptedButtons: Qt.LeftButton
            onTapped: bar.sessionInfoRequested()
        }
    }
}
