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
WebEngineView {
    id: view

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
    // пределы островка при прокрутке.
    clip: true

    ChatFeedHtml {
        id: builder
        source: view.source
        density: view.density
    }

    webChannel: channel

    WebChannel {
        id: channel
        registeredObjects: [bridge]
    }

    // qwebchannel.js в мир страницы: без него мост не поднять. В Qt 6.11
    // WebEngineScript стал значимым типом: не элемент QML, а значение, и
    // список скриптов у страницы только для чтения — скрипт добавляется в
    // collection (см. Component.onCompleted ниже).

    // ── связь со страницей ─────────────────────────────────────────────────
    // Мост для кликов: страница зовёт функции моста, разметка при этом ничего
    // не знает ни о панели, ни о контроллере.
    QtObject {
        id: bridge
        objectName: "bridge"
        // Имя, под которым мост виден странице: без прикреплённого id
        // WebChannel не регистрирует объект.
        WebChannel.id: "bridge"

        // Отчёт страницы: приклеена ли лента к низу, где прокрутка, сколько строк.
        function report(stuck, y, rows) {
            view.reporting = true;
            view.atYEnd = !!stuck;
            // Отлипла лента от низа или нет — знает только страница (она
            // смотрит на расстояние до низа), а панели это нужно для плашки
            // «к новым» и её клика.
            view.autoScroll = !!stuck;
            view.pageY = Number(y);
            view.contentY = Number(y);
            view.count = Number(rows);
            view.reporting = false;
        }

        function copyCode(text) {
            if (view.host)
                view.host.copyToClipboard(String(text));
        }

        function toggleTool(row) {
            if (view.controller)
                view.controller.toggleTool(Number(row));
        }

        function toggleThinking(row) {
            if (view.controller)
                view.controller.toggleThinking(Number(row));
        }

        function toggleGroup(row) {
            if (view.controller)
                view.controller.toggleGroup(Number(row));
        }

        function toggleDiff(row) {
            if (view.controller)
                view.controller.toggleToolDiff(Number(row));
        }

        function acceptWrite(row) {
            if (view.controller)
                view.controller.acceptToolWrite(Number(row));
        }

        function revertWrite(row) {
            if (view.controller)
                view.controller.revertToolWrite(Number(row));
        }

        function continueAnswer(row) {
            if (view.controller)
                view.controller.continueAnswer(Number(row));
        }

        function answerPrompt(row, value) {
            if (view.controller)
                view.controller.answerPrompt(Number(row), String(value));
        }

        function openPath(path, line) {
            if (view.host)
                view.host.gotoRequested(String(path), Number(line));
        }

        function previewImage(url) {
            if (view.host)
                view.host.previewImage(String(url));
        }

        function editQuestion(row) {
            if (view.host)
                view.host.beginEditQuestion(Number(row));
        }

        function retryQuestion(row) {
            if (view.controller)
                view.controller.retryQuestion(Number(row));
        }
    }

    // ── загрузка и обновления ──────────────────────────────────────────────
    // Документ грузится один раз: перезагрузка страницы на каждом токене
    // сбрасывала бы прокрутку и выделение. Дальше идут только изменения.
    function reload() {
        pageReady = false;
        loadHtml(builder.document(), "chui://feed/");
    }

    function callPage(script) {
        if (pageReady)
            runJavaScript(script);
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
            if (view.reporting || !view.pageReady || view.contentY !== y
                    || y === view.pageY)
                return;
            view.callPage("window.chui && window.chui.scrollTo(" + Number(y) + ")");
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
        onTriggered: view.freshRow = -1
    }

    // Поиск по переписке: строка, к которой прыгнули, обведена акцентом —
    // иначе после перехода непонятно, какое из одинаковых сообщений нашлось.
    Connections {
        target: view.host
        function onSearchHitRowChanged() {
            view.callPage("window.chui && window.chui.setSearchHit("
                          + Number(view.host ? view.host.searchHitRow : -1) + ")");
        }
    }

    // Перезагрузка — отложенно: source приезжает биндингом ещё во время
    // сборки компонента, и звать сборку документа из обработчика сигнала
    // значит работать с недоделанным деревом.
    onSourceChanged: Qt.callLater(view.reload)

    Connections {
        target: builder
        function onSync(order, rows, removed) {
            if (!view.pageReady)
                return;
            var payload = JSON.stringify({ order: order, rows: rows, removed: removed });
            view.runJavaScript("window.chui && window.chui.sync(" + payload + ")");
        }
    }

    onLoadingChanged: function (loadRequest) {
        if (loadRequest.status !== WebEngineView.LoadSucceededStatus) {
            pageReady = false;
            return;
        }
        pageReady = true;
        // Страница только что получила документ; всё, что случилось за время
        // загрузки, доедет полным набором строк.
        builder.pageReloaded();
        // Плотность и обводка найденной строки — из состояния панели:
        // в свежем документе их ещё нет.
        applyDecor();
    }

    Component.onCompleted: {
        // Скрипт моста — до первой загрузки документа. Список скриптов у
        // страницы только для чтения, поэтому он присваивается целиком через
        // collection: значение — значимый тип webEngineScript, а не элемент.
        userScripts.collection = [
                    {
                        name: "qwebchannel",
                        sourceUrl: "qrc:///qtwebchannel/qwebchannel.js",
                        injectionPoint: 2, // DocumentCreation
                        worldId: 0, // MainWorld
                        runsOnSubFrames: false
                    }
                ];
        Qt.callLater(view.reload);
    }
}
