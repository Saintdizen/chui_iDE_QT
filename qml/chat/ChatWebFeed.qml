pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtWebEngine
import QtWebChannel
import ChuiIde

// Лента чата одной HTML-страницей: WebEngine рисует документ, который собирает
// ChatFeedHtml из строк ChatFeedModel.
//
// Композер, «к новым», пустое состояние и диалоги остались в ChatPanel — здесь
// только сама лента. Наружу она отдаёт своё состояние (rowCount, scrollY,
// scrollHeight, atBottom, autoScroll) и прокрутку (scrollToTop, scrollToBottom,
// scrollToModelRow): ими пользуются панель и хуки драйвера (main.cpp, chatLog).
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

    // ── состояние ленты ────────────────────────────────────────────────────
    // autoScroll — лента приклеена к низу и едет за свежими строками.
    property bool autoScroll: true
    // atBottom — страница у нижней кромки (по её же отчёту).
    property bool atBottom: true
    // rowCount — сколько строк в документе.
    property int rowCount: 0
    // freshRow — строка, которая только что въехала.
    property int freshRow: -1
    // scrollY — прокрутка страницы, scrollHeight — высота документа.
    property real scrollY: 0
    property real scrollHeight: 0

    // Страница уже загружена: до этого runJavaScript бил бы в пустоту.
    property bool pageReady: false
    // scrollY пишет страница: её отчёт не должен вернуться назад командой.
    property bool reporting: false
    // Последняя прокрутка, о которой отчиталась страница: это значение-эхо,
    // возвращать его назад нельзя — пока команда ехала бы, страница уже успела
    // перекомпоноваться, и scrollTop прыгал бы на шаг назад.
    property real pageY: -1

    // ── полоса прокрутки ───────────────────────────────────────────────────
    // scrolling — ленту крутят (колесо, клавиши, отчёт страницы): бегунок
    // показывается на время прокрутки, как у Flickable в остальном окне.
    property bool scrolling: false
    // barSyncing — размер и место бегунка сейчас пишет страница, а не человек.
    property bool barSyncing: false

    objectName: "chatLog"
    // Обрезка по краю ленты: строка не вылезает за пределы островка при
    // прокрутке и при ресайзе.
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

        // Страница — это текст модели, а не наш код: файлы и сеть ей не нужны,
        // а доступ к file:// из локального документа показал бы ей чужие файлы.
        settings.localContentCanAccessFileUrls: false
        settings.localContentCanAccessRemoteUrls: false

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

        // Своё меню вместо штатного: у WebEngine оно английское, со светлым
        // системным попапом и пунктами «Назад/Вперёд/Сохранить страницу»,
        // которые на странице переписки не значат ничего. Точка щелчка приходит
        // в координатах вьюпорта — попапу нужны координаты корня ленты.
        onContextMenuRequested: function (request) {
            request.accepted = true;
            feedMenu.prepare(request);
            var at = web.mapToItem(root, request.position.x, request.position.y);
            feedMenu.popup(root, at.x, at.y);
        }
    }

    // ── полоса прокрутки ───────────────────────────────────────────────────
    // Своя AppScrollBar, как у списков и редактора: узкий бегунок в поле
    // наведения 12 px, видный при наведении на правый край и во время
    // прокрутки. Штатную полосу Chromium страница не рисует (pageCss),
    // поэтому место бегунка ведёт отчёт страницы, а перетаскивание двигает
    // саму страницу.
    Item {
        id: scrollBarField
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.right: parent.right
        width: 12
        visible: feedBar.size < 1.0

        // Колесо над полем полосы: до WebEngineView под наложенным полем
        // событие не доходит, поэтому его доводим странице сами.
        WheelHandler {
            onWheel: function (event) {
                var steps = event.angleDelta.y / 120;
                if (steps !== 0)
                    // Шаг колеса — как у самой страницы: три строки по 27 px.
                    root.callPage("window.chui && window.chui.scrollBy("
                                  + (-steps * 80) + ")");
                event.accepted = true;
            }
        }

        AppScrollBar {
            id: feedBar
            anchors.fill: parent
            orientation: Qt.Vertical
            policy: ScrollBar.AsNeeded
            active: root.scrolling

            // Штатная арифметика Qt: position — доля всего содержимого
            // (0..1-size), а не доля запаса прокрутки, поэтому страницу ведёт
            // position * scrollHeight: на 1 - size бегунок уже у нижнего края.
            onPositionChanged: {
                if (root.barSyncing || !pressed)
                    return;
                var content = root.scrollHeight;
                if (content <= root.pageHeight)
                    return;
                var y = feedBar.position * content;
                root.callPage("window.chui && window.chui.scrollTo("
                              + Math.min(content - root.pageHeight, y) + ")");
            }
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

        // Отчёт страницы: приклеена ли лента к низу, где прокрутка, сколько
        // строк и какова высота документа.
        function report(stuck, y, rows, height) {
            root.reporting = true;
            root.atBottom = !!stuck;
            // Отлипла лента от низа или нет — знает только страница (она
            // смотрит на расстояние до низа), а панели это нужно для плашки
            // «к новым» и её клика.
            root.autoScroll = !!stuck;
            var moved = Number(y) !== root.pageY;
            root.pageY = Number(y);
            root.scrollY = Number(y);
            root.rowCount = Number(rows);
            root.scrollHeight = Number(height);
            // Полоса поверх страницы: размер и место бегунка — из отчёта.
            // Пока бегунок тянут, страницу ведёт он сам, и отчёт ему не указ.
            if (!feedBar.pressed) {
                root.syncScrollBar();
                if (moved)
                    root.revealBar();
            }
            root.reporting = false;
        }

        function copyCode(text) {
            if (root.host)
                root.host.copyToClipboard(String(text));
        }

        // Номер строки приходит из атрибута разметки, то есть со страницы, а
        // она показывает текст модели: отрицательное, дробное и NaN дальше
        // моста не идут (Number('abc') иначе превратилось бы в строку 0).
        function rowArg(row) {
            var n = Number(row);
            return isFinite(n) && n >= 0 ? Math.floor(n) : -1;
        }

        function toggleTool(row) {
            var r = rowArg(row);
            if (root.controller && r >= 0)
                root.controller.toggleTool(r);
        }

        function toggleThinking(row) {
            var r = rowArg(row);
            if (root.controller && r >= 0)
                root.controller.toggleThinking(r);
        }

        function toggleGroup(row) {
            var r = rowArg(row);
            if (root.controller && r >= 0)
                root.controller.toggleGroup(r);
        }

        function toggleDiff(row) {
            var r = rowArg(row);
            if (root.controller && r >= 0)
                root.controller.toggleToolDiff(r);
        }

        function acceptWrite(row) {
            var r = rowArg(row);
            if (root.controller && r >= 0)
                root.controller.acceptToolWrite(r);
        }

        function revertWrite(row) {
            var r = rowArg(row);
            if (root.controller && r >= 0)
                root.controller.revertToolWrite(r);
        }

        function continueAnswer(row) {
            var r = rowArg(row);
            if (root.controller && r >= 0)
                root.controller.continueAnswer(r);
        }

        function answerPrompt(row, value) {
            var r = rowArg(row);
            if (root.controller && r >= 0)
                root.controller.answerPrompt(r, String(value));
        }

        function openPath(path, line) {
            // Путь и строка со страницы: пустой путь и нулевой байт — мимо,
            // строка меньше первой считается отсутствующей (0).
            var target = String(path || "").trim();
            var n = Number(line);
            if (!root.host || target.length === 0 || target.indexOf("\u0000") >= 0)
                return;
            root.host.gotoRequested(target, isFinite(n) && n > 0 ? Math.floor(n) : 0);
        }

        function previewImage(url) {
            if (root.host)
                root.host.previewImage(String(url));
        }

        function editQuestion(row) {
            var r = rowArg(row);
            if (root.host && r >= 0)
                root.host.beginEditQuestion(r);
        }

        function retryQuestion(row) {
            var r = rowArg(row);
            if (root.controller && r >= 0)
                root.controller.retryQuestion(r);
        }
    }

    // ── загрузка и обновления ──────────────────────────────────────────────
    // Документ грузится один раз: перезагрузка страницы на каждом токене
    // сбрасывала бы прокрутку и выделение. Дальше идут только изменения.
    function reload() {
        pageReady = false;
        web.loadHtml(builder.document(), "chui://feed/");
    }

    // Полоса получает размер и место от страницы: отчёт идёт на каждый сдвиг
    // прокрутки, поэтому бегунок едет вместе с текстом.
    function syncScrollBar() {
        var view = Math.max(1, pageHeight);
        var content = Math.max(scrollHeight, view);
        barSyncing = true;
        feedBar.size = Math.min(1, view / content);
        // position — доля всего содержимого: внизу она равна 1 - size,
        // ровно тот предел, который держит сама полоса.
        feedBar.position = Math.min(1, Math.max(0, scrollY / content));
        barSyncing = false;
    }

    // Высота ленты меняется ручкой сплита и окном, а отчёт страницы по этому
    // поводу молчит (его строка та же) — размер бегунка обновляем сами.
    onPageHeightChanged: if (feedBar && !feedBar.pressed) syncScrollBar()
    onScrollHeightChanged: if (feedBar && !feedBar.pressed) syncScrollBar()

    function revealBar() {
        scrolling = true;
        barRevealTimer.restart();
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

    // Прокрутка ленты: панель и драйвер ходят только сюда.
    function scrollToTop() {
        autoScroll = true;
        callPage("window.chui && window.chui.scrollToTop()");
    }

    function scrollToBottom() {
        autoScroll = true;
        callPage("window.chui && window.chui.scrollToBottom(true)");
    }

    // row — номер строки модели ленты (ChatFeedModel), не строки контроллера.
    function scrollToModelRow(row) {
        callPage("window.chui && window.chui.scrollToModelRow(" + Number(row) + ")");
    }

    onScrollYChanged: {
        if (reporting || !pageReady || scrollY === pageY)
            return;
        var y = scrollY;
        Qt.callLater(function () {
            // Пока вызов ждал, страница уже отчиталась своим значением или
            // панель уехала дальше: старое y вернуло бы ленту назад.
            if (root.reporting || !root.pageReady || root.scrollY !== y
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
    // 6 px снизу и проявляется. В перевёрнутой модели свежая запись — нулевая
    // строка, а на странице она последняя.
    property int lastRowCount: 0
    onRowCountChanged: {
        if (rowCount > lastRowCount && pageReady) {
            freshRow = 0;
            revealTimer.restart();
        }
        lastRowCount = rowCount;
    }
    onFreshRowChanged: callPage("window.chui && window.chui.setFresh("
                                + (freshRow >= 0 ? "true" : "false") + ")")
    Timer {
        id: barRevealTimer
        interval: 700
        onTriggered: root.scrolling = false
    }

    Timer {
        id: revealTimer
        interval: 220
        onTriggered: root.freshRow = -1
    }

    // Контекстное меню ленты — тот же AppMenu, что и в остальном приложении:
    // тёмная плашка темы, русские подписи. Состав под ленту: она только для
    // чтения, поэтому буфер обмена, ссылка (если щёлкнули по ней) и выделение.
    // Попап один на все щелчки, а запрос каждый раз новый — его состояние
    // кладут в свойства перед открытием.
    AppMenu {
        id: feedMenu

        property string selectedText: ""
        property string linkUrl: ""

        function prepare(request) {
            selectedText = request.selectedText ? String(request.selectedText) : "";
            linkUrl = request.linkUrl ? String(request.linkUrl) : "";
        }

        AppMenuItem {
            text: qsTr("Копировать")
            enabled: feedMenu.selectedText.length > 0
            onTriggered: root.host.copyToClipboard(feedMenu.selectedText)
        }

        AppMenuItem {
            text: qsTr("Копировать ссылку")
            visible: feedMenu.linkUrl.length > 0
            onTriggered: root.host.copyToClipboard(feedMenu.linkUrl)
        }

        AppMenuSeparator {
            visible: feedMenu.linkUrl.length > 0
        }

        // Выделение живёт в DOM страницы — пункт меню зовёт страницу, а не QML.
        AppMenuItem {
            text: qsTr("Выделить всё")
            enabled: root.pageReady
            onTriggered: root.callPage("window.chui && window.chui.selectAll()")
        }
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
        // Первую загрузку заказывает onSourceChanged выше: source приезжает
        // биндингом (null → модель) ещё при сборке компонента, и его
        // отложенный reload — тот же единственный. Второй вызов здесь собирал
        // документ и грузил страницу дважды.
    }
}
