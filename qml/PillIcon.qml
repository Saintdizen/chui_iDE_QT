import QtQuick

// Значок пилюли композера: рисунок на сетке 12×12, цвет приходит снаружи.
// Рисуется Canvas'ом, а не берётся из набора иконок: у одного и того же
// рисунка в композере разные цвета («Авто» — серое, «Высокая» — фиолетовое),
// а SVG-файл цвет не отдаёт. Приём тот же, что в PhaseIcon.
Item {
    id: icon

    // bubble — вопрос, robot — агент, plan — план,
    // lock / key / lockOpen — доступ закрыт / по одному вызову / полный,
    // chip / bolt / sparkle — обычная, быстрая и думающая модель,
    // bulb — размышления.
    property string kind: ""
    property color tint: "transparent"

    implicitWidth: 12
    implicitHeight: 12
    // Пустой kind — значка нет: пилюля остаётся текстовой.
    visible: kind.length > 0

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

    // Сетка 12×12: толщина линии масштабируется вместе с размером значка.
    function paint(ctx, w, h) {
        const s = Math.min(w, h) / 12;
        ctx.reset();
        ctx.strokeStyle = icon.tint;
        ctx.fillStyle = icon.tint;
        ctx.lineWidth = Math.max(1, 1.3 * s);
        ctx.lineCap = "round";
        ctx.lineJoin = "round";

        if (icon.kind === "bubble") {
            // Облачко с хвостиком: ассистент объясняет, файлов не трогает.
            ctx.beginPath();
            ctx.roundedRect(1.8 * s, 2.4 * s, 8.4 * s, 6.0 * s, 2 * s, 2 * s);
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(4.2 * s, 8.2 * s);
            ctx.lineTo(4.2 * s, 10.8 * s);
            ctx.lineTo(6.8 * s, 8.2 * s);
            ctx.stroke();
        } else if (icon.kind === "robot") {
            // Голова с антенной и двумя глазами: агент сам берётся за дело.
            ctx.beginPath();
            ctx.roundedRect(2.2 * s, 3.4 * s, 7.6 * s, 6.6 * s, 1.8 * s, 1.8 * s);
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(6 * s, 3.4 * s);
            ctx.lineTo(6 * s, 1.9 * s);
            ctx.stroke();
            ctx.beginPath();
            ctx.arc(6 * s, 1.6 * s, 0.7 * s, 0, Math.PI * 2);
            ctx.fill();
            ctx.beginPath();
            ctx.arc(4.5 * s, 6.4 * s, 0.75 * s, 0, Math.PI * 2);
            ctx.fill();
            ctx.beginPath();
            ctx.arc(7.5 * s, 6.4 * s, 0.75 * s, 0, Math.PI * 2);
            ctx.fill();
        } else if (icon.kind === "plan") {
            // Список с отметками: сначала план, правка — потом.
            const rows = [3.2, 6.0, 8.8];
            for (let i = 0; i < rows.length; ++i) {
                const y = rows[i] * s;
                ctx.beginPath();
                ctx.roundedRect(1.8 * s, y - 0.9 * s, 1.6 * s, 1.6 * s, 0.5 * s, 0.5 * s);
                ctx.stroke();
                ctx.beginPath();
                ctx.moveTo(4.4 * s, y);
                ctx.lineTo(10.2 * s, y);
                ctx.stroke();
            }
        } else if (icon.kind === "lock") {
            // Закрытый замок: доступ выдаётся по одному подтверждению.
            ctx.beginPath();
            ctx.roundedRect(2.4 * s, 5.6 * s, 7.2 * s, 5.0 * s, 1.4 * s, 1.4 * s);
            ctx.stroke();
            ctx.beginPath();
            ctx.arc(6 * s, 5.6 * s, 2.2 * s, Math.PI, Math.PI * 2);
            ctx.stroke();
        } else if (icon.kind === "key") {
            // Ключ: доступ выдаётся не целиком, а по одному вызову.
            ctx.beginPath();
            ctx.arc(4.0 * s, 6.0 * s, 2.4 * s, 0, Math.PI * 2);
            ctx.stroke();
            ctx.beginPath();
            ctx.arc(4.0 * s, 6.0 * s, 0.9 * s, 0, Math.PI * 2);
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(6.4 * s, 6.0 * s);
            ctx.lineTo(10.4 * s, 6.0 * s);
            ctx.moveTo(8.7 * s, 6.0 * s);
            ctx.lineTo(8.7 * s, 8.0 * s);
            ctx.moveTo(10.4 * s, 6.0 * s);
            ctx.lineTo(10.4 * s, 7.4 * s);
            ctx.stroke();
        } else if (icon.kind === "lockOpen") {
            // Дужка сдвинута вбок и висит над корпусом: замок открыт.
            ctx.beginPath();
            ctx.roundedRect(1.6 * s, 6.0 * s, 6.8 * s, 4.6 * s, 1.4 * s, 1.4 * s);
            ctx.stroke();
            ctx.beginPath();
            ctx.arc(8.0 * s, 6.0 * s, 2.3 * s, Math.PI, Math.PI * 2);
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(10.3 * s, 6.0 * s);
            ctx.lineTo(10.3 * s, 7.4 * s);
            ctx.stroke();
        } else if (icon.kind === "chip") {
            // Кристалл с ножками: обычная модель провайдера.
            ctx.beginPath();
            ctx.roundedRect(3.0 * s, 3.0 * s, 6.0 * s, 6.0 * s, 1.4 * s, 1.4 * s);
            ctx.stroke();
            const pins = [4.5, 7.5];
            for (let i = 0; i < pins.length; ++i) {
                const p = pins[i] * s;
                ctx.beginPath();
                ctx.moveTo(p, 3.0 * s);
                ctx.lineTo(p, 1.4 * s);
                ctx.moveTo(p, 9.0 * s);
                ctx.lineTo(p, 10.6 * s);
                ctx.moveTo(3.0 * s, p);
                ctx.lineTo(1.4 * s, p);
                ctx.moveTo(9.0 * s, p);
                ctx.lineTo(10.6 * s, p);
                ctx.stroke();
            }
        } else if (icon.kind === "bolt") {
            // Молния: быстрая модель без долгих раздумий.
            ctx.beginPath();
            ctx.moveTo(7.2 * s, 1.4 * s);
            ctx.lineTo(3.4 * s, 6.8 * s);
            ctx.lineTo(5.9 * s, 6.8 * s);
            ctx.lineTo(4.8 * s, 10.6 * s);
            ctx.lineTo(8.6 * s, 5.2 * s);
            ctx.lineTo(6.1 * s, 5.2 * s);
            ctx.closePath();
            ctx.fill();
        } else if (icon.kind === "sparkle") {
            // Четырёхлучевая звезда: у модели есть размышления.
            ctx.beginPath();
            ctx.moveTo(6 * s, 1.4 * s);
            ctx.quadraticCurveTo(6.8 * s, 5.2 * s, 10.6 * s, 6 * s);
            ctx.quadraticCurveTo(6.8 * s, 6.8 * s, 6 * s, 10.6 * s);
            ctx.quadraticCurveTo(5.2 * s, 6.8 * s, 1.4 * s, 6 * s);
            ctx.quadraticCurveTo(5.2 * s, 5.2 * s, 6 * s, 1.4 * s);
            ctx.closePath();
            ctx.fill();
        } else if (icon.kind === "bulb") {
            // Лампочка: сколько модель думает, столько и тратит на размышления.
            ctx.beginPath();
            ctx.arc(6 * s, 4.9 * s, 2.7 * s, 0, Math.PI * 2);
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(4.4 * s, 8.7 * s);
            ctx.lineTo(7.6 * s, 8.7 * s);
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(4.9 * s, 10.2 * s);
            ctx.lineTo(7.1 * s, 10.2 * s);
            ctx.stroke();
        }
    }
}
