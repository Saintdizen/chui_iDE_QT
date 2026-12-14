import QtQuick
import ChuiIde

// Значок стадии хода агента: думает → инструмент → ответ.
// Рисуется Canvas'ом, а не берётся из набора иконок: у стадии свой цвет
// (акцент у текущей, тусклый у будущей), а SVG-файл цвет не отдаёт.
Item {
    id: icon
    // think | tool | answer — те же имена, что в turnPhase, кроме стадии
    // «думает»: она в контроллере называется thinking.
    property string kind: "think"
    property color tint: Theme.textDisabled

    implicitWidth: 12
    implicitHeight: 12

    Canvas {
        id: canvas
        anchors.fill: parent
        onPaint: icon.paint(canvas.getContext("2d"), width, height)
    }

    Connections {
        target: icon
        function onTintChanged() { canvas.requestPaint() }
        function onKindChanged() { canvas.requestPaint() }
    }

    // Сетка 12×12, толщина линии масштабируется вместе с размером значка.
    function paint(ctx, w, h) {
        const s = Math.min(w, h) / 12;
        const c = 6 * s;
        ctx.reset();
        ctx.strokeStyle = icon.tint;
        ctx.lineWidth = Math.max(1, 1.3 * s);
        ctx.lineCap = "round";
        ctx.lineJoin = "round";

        if (icon.kind === "think") {
            // Луч: модель разбирается с вопросом.
            for (let i = 0; i < 4; ++i) {
                const a = i * Math.PI / 4;
                const len = (i % 2 === 0 ? 4.6 : 2.6) * s;
                ctx.beginPath();
                ctx.moveTo(c - Math.cos(a) * len, c - Math.sin(a) * len);
                ctx.lineTo(c + Math.cos(a) * len, c + Math.sin(a) * len);
                ctx.stroke();
            }
        } else if (icon.kind === "tool") {
            // Шестерня: ход занят вызовом, а не разговором.
            ctx.beginPath();
            ctx.arc(c, c, 2 * s, 0, Math.PI * 2);
            ctx.stroke();
            for (let i = 0; i < 8; ++i) {
                const a = i * Math.PI / 4;
                ctx.beginPath();
                ctx.moveTo(c + Math.cos(a) * 3.3 * s, c + Math.sin(a) * 3.3 * s);
                ctx.lineTo(c + Math.cos(a) * 4.9 * s, c + Math.sin(a) * 4.9 * s);
                ctx.stroke();
            }
        } else {
            // Облачко с хвостиком: ход дошёл до ответа.
            ctx.beginPath();
            ctx.roundedRect(1.6 * s, 2.1 * s, 8.8 * s, 6.4 * s, 2 * s, 2 * s);
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(4.4 * s, 8.4 * s);
            ctx.lineTo(4.4 * s, 11 * s);
            ctx.lineTo(7 * s, 8.4 * s);
            ctx.stroke();
        }
    }
}
