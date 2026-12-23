pragma ComponentBehavior: Bound

import QtQuick
import QtWebEngine
import QtWebChannel
import ChuiIde

// Лента чата одной HTML-страницей: WebEngine рисует документ, который собирает
// ChatFeedHtml из той же модели, что рисовали QML-делегаты.
//
// Композер, «к новым», пустое состояние и диалоги остались в ChatPanel — здесь
// только сама лента. Наружу компонент отдаёт те же имена, что были у ListView
// (count, atYEnd, contentY, positionViewAtBeginning, positionViewAtIndex…):
// панель и отладочные хуки драйвера (main.cpp, chatLog) о подмене не знают.
//
// Корень — не сам WebEngineView, а обёртка с обрезкой и фоном: размер
// страницы (pageWidth/pageHeight) уходит в WebEngine сразу, вслед за ручкой
// сплита, без задержки. Кадр нового размера Chromium отдаёт на круг-два
// позже геометрии QML-элемента, поэтому на ходу Qt коротко растягивает
// прежнюю текстуру — но ждать остановки ручки лента не должна.
Item {
    id: root

    // ChatFeedModel — строки ленты.
    property var source: null
    // ChatPanel: буфер обмена, превью вложения, правка вопроса, переход к файлу.
    property var host: null
    // ChatController: раскрытия карточек, ответы на вопрос, «продолжить».
    property var controller: null
    // Вид ленты из ai.ini (compact | detailed): меняет только отступы.
    property string density: "normal"

    // ── имена прежнего ListView ────────────────────────────────────────────
    property bool autoScroll: true
    property bool atYEnd: true
    property int count: 0
    property int freshRow: -1
    property real contentY: 0

    // Страница уже загружена: до этого runJavaScript бил бы в пустоту.
    property bool pageReady: false
    // contentY пишет страница: её отчёт не должен вернуться назад командой.
    property bool reporting: false
    // Последняя прокрутка, о которой отчиталась страница: это значение-эхо,
    // возвращать его назад нельзя — пока команда ехала бы, страница уже успела
    // перекомпоноваться, и scrollTop прыгал бы на шаг назад.
    property real pageY: -1

    objectName: "chatLog"
    // Обрезка по краю ленты — как было у ListView: строка не вылезает за
    // пределы островка при прокрутке и при ресайзе.
    clip: true

    // Фон островка под страницей: пока документ не загружен, чужого цвета
    // в просвете между краем островка и страницей видно не должно быть.
    Rectangle {
        anchors.fill: parent
        color: Theme.islandBg
    }

    // ── размер страницы ────────────────────────────────────────────────────
    // Ширина и высота, по которым Chromium верстает документ. Идут за
    // геометрией обёртки сразу, без таймера: лента обязана переливаться
    // вместе с ручкой сплита.
    property real pageWidth: Math.max(0, Math.round(width))
    property real pageHeight: Math.max(0, Math.round(height))

    // ── страница ───────────────────────────────────────────────────────────
    WebEngineView {
        id: web

        x: 0
        y: 0
        width: root.pageWidth
        height: root.pageHeight

        webChannel: channel

        onLoadingChanged: function (loadRequest) {
            if (loadRequest.status !== WebEngineView.LoadSucceededStatus) {
                root.pageReady = false;
                return;
            }
            root.pageReady = true;
            // Страница только что получила документ; всё, что случилось за
            // время загрузки, доедет полным набором строк.
            builder.pageReloaded();
            // Плотность и обводка найденной строки — из состояния панели:
            // в свежем документе их ещё нет.
            root.applyDecor();
        }
    }

    ChatFeedHtml {
        id: builder
        source: root.source
        density: root.density
    }

    WebChannel {
        id: channel
        registeredObjects: [bridge]
    }

    // qwebchannel.js в мир страницы кладёт userScripts (см. Component.onCompleted):
    // без него новый мир не знает, что такое QWebChannel.
    QtObject {
        id: bridge
        objectName: "bridge"
        // Имя, под которым мост виден странице: без прикреплённого id
        // WebChannel не регистрирует объект.
        WebChannel.id: "bridge"

        // Отчёт страницы: приклеена ли лента к низу, где прокрутка, сколько строк.
        function report(stuck, y, rows) {
            root.reporting = true;
            root.atYEnd = !!stuck;
            // Отлипла лента от низа или нет — знает только страница (она
            // смотрит на расстояние до низа), а панели это нужно для плашки
            // «к новым» и её клика.
            root.autoScroll = !!stuck;
            root.pageY = Number(y);
            root.contentY = Number(y);
            root.count = Number(rows);
            root.reporting = false;
        }

        function copyCode(text) {
            if (root.host)
                root.host.copyToClipboard(String(text));
        }

        function toggleTool(row) {
            if (root.controller)
                root.controller.toggleTool(Number(row));
        }

        function toggleThinking(row) {
            if (root.controller)
                root.controller.toggleThinking(Number(row));
        }

        function toggleGroup(row) {
            if (root.controller)
                root.controller.toggleGroup(Number(row));
        }

        function toggleDiff(row) {
            if (root.controller)
                root.controller.toggleToolDiff(Number(row));
        }

        function acceptWrite(row) {
            if (root.controller)
                root.controller.acceptToolWrite(Number(row));
        }

        function revertWrite(row) {
            if (root.controller)
                root.controller.revertToolWrite(Number(row));
        }

        function continueAnswer(row) {
            if (root.controller)
                root.controller.continueAnswer(Number(row));
        }

        function answerPrompt(row, value) {
            if (root.controller)
                root.controller.answerPrompt(Number(row), String(value));
        }

        function openPath(path, line) {
            if (root.host)
                root.host.gotoRequested(String(path), Number(line));
        }

        function previewImage(url) {
            if (root.host)
                root.host.previewImage(String(url));
        }

        function editQuestion(row) {
            if (root.host)
                root.host.beginEditQuestion(Number(row));
        }

        function retryQuestion(row) {
            if (root.controller)
                root.controller.retryQuestion(Number(row));
        }
    }

    // ── загрузка и обновления ──────────────────────────────────────────────
    // Документ грузится один раз: перезагрузка страницы на каждом токене
    // сбрасывала бы прокрутку и выделение. Дальше идут только изменения.
    function reload() {
        pageReady = false;
        web.loadHtml(builder.document(), "chui://feed/");
    }

    function callPage(script) {
        if (pageReady)
            web.runJavaScript(script);
    }

    // Оформление, которое живёт не в разметке, а в состоянии панели:
    // плотность и обводка строки, к которой прыгнул поиск. После перезагрузки
    // страницы документ собран заново, и это надо вернуть.
    function applyDecor() {
        if (!pageReady)
            return;
        callPage("window.chui && window.chui.setDensity(" + JSON.stringify(density) + ")");
        callPage("window.chui && window.chui.setSearchHit("
                 + Number(host ? host.searchHitRow : -1) + ")");
        if (freshRow >= 0)
            callPage("window.chui && window.chui.setFresh(true)");
    }

    // Действие разметки по имени (data-act) и номеру строки: им драйвер окна
    // нажимает то, что в HTML-ленте нарисовано кнопкой или карточкой.
    function activate(act, row, value) {
        var r = (row === undefined || row === null || row === "") ? -1 : Number(row);
        var v = (value === undefined || value === null) ? "" : String(value);
        callPage("window.chui && window.chui.act(" + JSON.stringify(String(act)) + ", "
                 + r + ", " + JSON.stringify(v) + ")");
    }

    // Имена прежнего ListView: через них панель и драйвер управляют лентой.
    function positionViewAtBeginning() {
        autoScroll = true;
        callPage("window.chui && window.chui.scrollToTop()");
    }

    function positionViewAtEnd() {
        autoScroll = true;
        callPage("window.chui && window.chui.scrollToBottom(true)");
    }

    function positionViewAtIndex(row, mode) {
        callPage("window.chui && window.chui.scrollToModelRow(" + Number(row) + ")");
    }

    onContentYChanged: {
        if (reporting || !pageReady || contentY === pageY)
            return;
        var y = contentY;
        Qt.callLater(function () {
            // Пока вызов ждал, страница уже отчиталась своим значением или
            // панель уехала дальше: старое y вернуло бы ленту назад.
            if (root.reporting || !root.pageReady || root.contentY !== y
                    || y === root.pageY)
                return;
            root.callPage("window.chui && window.chui.scrollTo(" + Number(y) + ")");
        });
    }

    onAutoScrollChanged: callPage("window.chui && window.chui.setStick("
                                  + (autoScroll ? "true" : "false") + ")")

    onDensityChanged: callPage("window.chui && window.chui.setDensity("
                               + JSON.stringify(density) + ")")

    // Появление строки: свежая (её только что дописали в конец) въезжает на
    // 6 px снизу и проявляется — как было у делегата. В перевёрнутой модели
    // свежая запись — нулевая строка, а на странице она последняя.
    property int lastCount: 0
    onCountChanged: {
        if (count > lastCount && pageReady) {
            freshRow = 0;
            revealTimer.restart();
        }
        lastCount = count;
    }
    onFreshRowChanged: callPage("window.chui && window.chui.setFresh("
                                + (freshRow >= 0 ? "true" : "false") + ")")
    Timer {
        id: revealTimer
        interval: 220
        onTriggered: root.freshRow = -1
    }

    // Поиск по переписке: строка, к которой прыгнули, обведена акцентом —
    // иначе после перехода непонятно, какое из одинаковых сообщений нашлось.
    Connections {
        target: root.host
        function onSearchHitRowChanged() {
            root.callPage("window.chui && window.chui.setSearchHit("
                          + Number(root.host ? root.host.searchHitRow : -1) + ")");
        }
    }

    // Перезагрузка — отложенно: source приезжает биндингом ещё во время
    // сборки компонента, и звать сборку документа из обработчика сигнала
    // значит работать с недоделанным деревом.
    onSourceChanged: Qt.callLater(root.reload)

    Connections {
        target: builder
        function onSync(order, rows, removed) {
            if (!root.pageReady)
                return;
            var payload = JSON.stringify({ order: order, rows: rows, removed: removed });
            root.callPage("window.chui && window.chui.sync(" + payload + ")");
        }
    }

    Component.onCompleted: {
        // Скрипт моста — до первой загрузки документа. Список скриптов у
        // страницы только для чтения, поэтому он присваивается целиком через
        // collection: значение — значимый тип webEngineScript, а не элемент.
        web.userScripts.collection = [
                    {
                        name: "qwebchannel",
                        sourceUrl: "qrc:///qtwebchannel/qwebchannel.js",
                        injectionPoint: 2, // DocumentCreation
                        worldId: 0, // MainWorld
                        runsOnSubFrames: false
                    }
                ];
        Qt.callLater(root.reload);
    }
}
