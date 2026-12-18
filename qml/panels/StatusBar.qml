pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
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

    // «Перечитать с диска»: спрашивать про несохранённые правки — дело окна
    // (диалоги живут в Main), а не статусбара.
    signal reloadRequested()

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

    // Правая сторона — одна цепочка справа налево: ⓘ ← строка хода ← иконки
    // стадий ← счётчики диагностики. Раньше счётчики и строка хода висели на
    // одном якоре (infoButton.left) и наложение было неизбежным: во время хода
    // цифры «0 ⚠ 898» ложились поверх значков стадий. Каждый следующий элемент
    // теперь привязан к левому краю предыдущего и только когда тот видим.

    // Стадия хода иконками: думает → инструмент → ответ. Текущая — акцентом,
    // пройденные — обычным текстом, будущие тусклые: ряд читается как ход,
    // а не как три тега. Слов в нём нет: подпись дублировала бы строку
    // рядом и отнимала место у имени инструмента.
    RowLayout {
        id: rowPhase
        objectName: "statusPhase"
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
        objectName: "statusTurn"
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
            // Имя для «глаз» (драйвер окна): строку хода спрашивают целиком —
            // «read_file +2 · параллельно», «ждёт подтверждения · run_command».
            objectName: "statusTurnText"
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
        objectName: "statusDiagnostics"
        // Левее иконок стадий, пока ход виден: место у ⓘ занято им.
        anchors.right: bar.turnVisible ? rowPhase.left : infoButton.left
        anchors.rightMargin: 12
        anchors.verticalCenter: parent.verticalCenter
        readonly property var diagnostics: bar.controller ? bar.controller.diagnostics : null
        visible: diagnostics !== null
                 && (diagnostics.errorCount > 0 || diagnostics.warningCount > 0)
        text: diagnostics
              ? "⛔ " + diagnostics.errorCount + " ⚠ " + diagnostics.warningCount
              : ""
        color: diagnostics && diagnostics.errorCount > 0 ? Theme.textError : Theme.warning
        font.pixelSize: Theme.fontSize - 1
    }

    // ── активная вкладка ─────────────────────────────────────────────────
    // Окно без системного заголовка, поэтому имя файла с пометкой изменения
    // живёт здесь. Рядом — вид записи: перевод строки и BOM принадлежат файлу,
    // а не тексту, и в буфере их не видно, а при записи они всё меняют.
    RowLayout {
        id: rowFile
        readonly property var fileDoc: bar.controller ? bar.controller.activeDocument : null

        anchors.left: parent.left
        anchors.leftMargin: 12
        anchors.verticalCenter: parent.verticalCenter
        spacing: 6
        visible: fileDoc !== null

        Text {
            id: fileName
            Layout.alignment: Qt.AlignVCenter
            Layout.maximumWidth: 260
            Layout.preferredWidth: Math.min(implicitWidth, 260)
            text: rowFile.fileDoc
                  ? rowFile.fileDoc.fileName + (rowFile.fileDoc.modified ? " •" : "")
                  : ""
            // Изменённая — обычным цветом, сохранённая — приглушённой: по цвету
            // видно, есть ли что сохранять, не читая пометку.
            color: rowFile.fileDoc && rowFile.fileDoc.modified ? Theme.text
                                                               : Theme.textSecondary
            font.family: Theme.uiFont
            font.pixelSize: Theme.fontSize - 2
            elide: Text.ElideMiddle

            HoverHandler { id: fileHover }
            ToolTip.text: rowFile.fileDoc ? rowFile.fileDoc.filePath : ""
            ToolTip.visible: fileHover.hovered && ToolTip.text !== ""
            ToolTip.delay: 700
        }

        // Перевод строки: в буфере всегда \n, поэтому важно только то, чем
        // файл ляжет на диск — и это напишет ближайшее сохранение.
        Chip {
            text: rowFile.fileDoc && rowFile.fileDoc.crlf ? "CRLF" : "LF"
            hint: rowFile.fileDoc && rowFile.fileDoc.crlf
                  ? qsTr("Перевод строки CRLF — переключить на LF")
                  : qsTr("Перевод строки LF — переключить на CRLF")
            onClicked: if (bar.controller && rowFile.fileDoc)
                           bar.controller.setActiveEol(!rowFile.fileDoc.crlf)
        }

        Chip {
            text: rowFile.fileDoc && rowFile.fileDoc.bom ? "BOM" : "UTF-8"
            hint: rowFile.fileDoc && rowFile.fileDoc.bom
                  ? qsTr("Файл с BOM — писать без BOM")
                  : qsTr("Файл без BOM — писать с BOM")
            onClicked: if (bar.controller && rowFile.fileDoc)
                           bar.controller.setActiveBom(!rowFile.fileDoc.bom)
        }

        // «Перечитать с диска»: у вкладки без файла читать нечего.
        Chip {
            text: "\u21BB"
            hint: qsTr("Перечитать с диска")
            visible: rowFile.fileDoc && rowFile.fileDoc.filePath !== ""
            onClicked: bar.reloadRequested()
        }
    }

    // Кнопка статусбара: пара символов или три буквы, высота — как у кнопки
    // «ⓘ» справа. Отдельным компонентом, потому что таких три.
    component Chip: Rectangle {
        id: chip
        property string text: ""
        property string hint: ""
        signal clicked()

        implicitWidth: chipLabel.implicitWidth + 10
        implicitHeight: 16
        radius: Theme.radius
        color: chipHover.hovered ? Theme.control : "transparent"
        border.width: 1
        border.color: chipHover.hovered ? Theme.borderHover : Theme.border

        Text {
            id: chipLabel
            anchors.centerIn: parent
            text: chip.text
            color: chipHover.hovered ? Theme.text : Theme.textDim
            font.family: Theme.uiFont
            font.pixelSize: Theme.fontSize - 3
        }

        HoverHandler { id: chipHover }
        TapHandler {
            acceptedButtons: Qt.LeftButton
            onTapped: chip.clicked()
        }
        ToolTip.text: chip.hint
        ToolTip.visible: chipHover.hovered && chip.hint !== ""
        ToolTip.delay: 700
    }

    // Кнопка «Информация о сессии»: модель, сервер, токены хода и остаток
    // на счёте провайдера. Значок, а не слово: место в статусбаре занимают
    // счётчики диагностики.
    Rectangle {
        id: infoButton
        objectName: "statusInfo"
        anchors.right: parent.right
        anchors.rightMargin: 12
        anchors.verticalCenter: parent.verticalCenter
        width: 18
        height: 16
        radius: Theme.radius
        color: infoHover.hovered ? Theme.control : "transparent"
        border.width: 1
        border.color: infoHover.hovered ? Theme.borderHover : Theme.border

        // Значок — файлом, как phase-* у стадий хода: перекрашивается тем же
        // MultiEffect и в том же кегле 12, поэтому кнопка не выпадает из ряда.
        PillIcon {
            anchors.centerIn: parent
            width: 12
            height: 12
            kind: "info"
            tint: infoHover.hovered ? Theme.accent : Theme.textSecondary

            Behavior on tint {
                ColorAnimation { duration: 120 }
            }
        }

        HoverHandler { id: infoHover }
        TapHandler {
            acceptedButtons: Qt.LeftButton
            onTapped: bar.sessionInfoRequested()
        }
    }
}
