import QtQuick
import ChuiIde

// Колесо мыши и тачпада для всего, что прокручивается в окне. Единственное
// место, где считается смещение: обёртки AppFlickable/AppScrollView/
// AppListView/AppTreeView ставят AppWheel внутрь себя, а шаг берут из
// Theme.scrollWheelLines (window.scrollWheelLines в editor.ini, страница
// «Редактор»). Поэтому «пошустрее» — это один счётчик в настройках, а не
// число в каждом файле.
//
// Обработчик принимает событие раньше штатного Flickable: обработчики
// получают колесо до QQuickItem::wheelEvent, а принятое событие дальше не
// идёт — своя прокрутка не складывается со штатной.
WheelHandler {
    id: handler

    // Что листаем: сам Flickable/ListView/TreeView, а у ScrollView — его
    // внутренний Flickable (contentItem). Пустой — обработчик молчит и отдаёт
    // событие дальше, как было до обёртки.
    property var flickTarget: null

    // Как у Qt: одна «строка» колеса — 12 px, системное умолчание — 3 строки
    // (36 px на щелчок, столько же листал Flickable до обёртки).
    readonly property real pixelPerLine: 12
    readonly property int lines: Math.max(1, Theme.scrollWheelLines)

    function clamp(value, from, to) {
        return Math.max(from, Math.min(value, to))
    }

    onWheel: (event) => {
        const f = handler.flickTarget
        if (!f || f.contentY === undefined) {
            // Отдать событие штатному Flickable (его шаг — системный).
            event.accepted = false
            return
        }

        // Тачпад присылает готовые пиксели — их масштабируем тем же
        // отношением к умолчанию, чтобы на плавной прокрутке шаг не прыгал.
        // Колесо присылает углы: 120 единиц — один щелчок.
        const factor = handler.lines / 3
        const pd = event.pixelDelta
        const ad = event.angleDelta
        let dx = 0
        let dy = 0
        if (pd.x !== 0 || pd.y !== 0) {
            dx = pd.x * factor
            dy = pd.y * factor
        } else {
            dx = ad.x / 120 * handler.lines * handler.pixelPerLine
            dy = ad.y / 120 * handler.lines * handler.pixelPerLine
        }

        // Shift+колесо — горизонталь, как в браузерах; но только если элемент
        // вообще листается вбок, иначе остаётся вертикаль.
        if ((event.modifiers & Qt.ShiftModifier) && dy !== 0 && f.contentWidth > f.width + 0.5) {
            dx += dy
            dy = 0
        }

        // originY/originX учитываются: у списка снизу вверх содержимое
        // начинается не с нуля.
        const minY = f.originY === undefined ? 0 : f.originY
        const minX = f.originX === undefined ? 0 : f.originX
        const nextY = handler.clamp(f.contentY - dy, minY,
                                  minY + Math.max(0, f.contentHeight - f.height))
        const nextX = handler.clamp(f.contentX - dx, minX,
                                  minX + Math.max(0, f.contentWidth - f.width))

        // Упёрлись в край — движение не принято: событие уходит дальше, к
        // объемлющему списку, иначе вложенная прокрутка съедала бы колесо.
        if (nextY === f.contentY && nextX === f.contentX) {
            event.accepted = false
            return
        }

        // Инерция после броска иначе тянула бы содержимое обратно.
        if (f.cancelFlick)
            f.cancelFlick()
        f.contentY = nextY
        f.contentX = nextX
        event.accepted = true
    }
}
