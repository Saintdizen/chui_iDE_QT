pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import ChuiIde
import QtQuick.Layouts

// Третья панель рабочей области — переписка с AI-ассистентом.
// Вид повторяет остальные островки (Island + Theme), а история и сеть живут
// в ChatController: QML только показывает и отправляет.
Island {
    id: panel
    // Имя для «глаз» без дисплея (CHUI_DEBUG_UI): по нему инспектор находит
    // панель, чтобы позвать beginEditQuestion из смоука.
    objectName: "chatPanel"

    // Контроллер приложения — обычным свойством от Main: из него берутся
    // список файлов проекта и путь проекта для подсказок композера.
    property var controller: null
    // Документ активной вкладки — источник контекста для вопроса.
    property var activeDocument: null
    property bool useContext: true
    // Выделение в редакторе на момент отправки: {path, from, to, empty, text}.
    // Заполняет Main.qml — композер редактора не видит, а знать о нём должен
    // только момент отправки: между вопросом и ответом человек двигает каретку.
    property var selectionProvider: null
    // Выделение, пришедшее из меню редактора («Спросить об этом»): в запрос
    // уходит именно оно, а не выделение в момент отправки — человек успевает
    // сдвинуть каретку, пока набирает вопрос. Чип в композере показывает,
    // о чём спросят, и снимается крестиком.
    property var pinnedSelection: null

    readonly property string contextFile: {
        const doc = panel.activeDocument;
        if (!doc || !doc.filePath)
            return "";
        const parts = String(doc.filePath).split("/");
        return parts[parts.length - 1];
    }

    // Открыть контекстное меню композера (отладочный хук CHUI_DEBUG_TEXTMENU):
    // правый клик в offscreen мышью не сделать, а вид меню проверяется глазами.
    function openInputMenu() {
        inputMenu.popup(input, 8, input.height)
    }

    // Контекст активного файла — первый чип в общем ряду с вложениями:
    // в запрос он уходит тем же блоком (ChatController::contextBlock).
    readonly property bool hasContextChip: useContext && contextFile.length > 0
                                           && activeDocument !== null
    readonly property string contextChipLabel: "контекст: " + contextFile

    // Подпись чипа выделения: «выделено: файл.cpp:12–20» («:12» без второй
    // строки — каретка). Считает панель, чтобы строка не разъезжалась между
    // чипом и отладочным дампом.
    readonly property string selectionChipLabel: {
        if (!pinnedSelection)
            return "";
        const name = baseName(pinnedSelection.path);
        if (pinnedSelection.from === pinnedSelection.to)
            return "выделено: " + name + ":" + pinnedSelection.from;
        return "выделено: " + name + ":" + pinnedSelection.from
                + "–" + pinnedSelection.to;
    }

    // Выделение из меню редактора: становится контекстом вопроса, поле ввода
    // забирает клавиатуру — дальше человек пишет, о чём спросить.
    function askAboutSelection(selection) {
        if (!selection || !selection.path)
            return;
        pinnedSelection = selection;
        focusComposer();
    }

    // «Переписать выделенное…» из меню редактора: выделение — то же, но в поле
    // ввода уже стоит команда /rewrite — человеку остаётся дописать просьбу.
    // Сама правка идёт обычным ходом агента (edit_file), поэтому у неё сразу есть
    // снимок, дифф в ленте и «Вернуть как было»; отдельного потока нет.
    function rewriteSelection(selection) {
        if (!selection || !selection.path)
            return;
        pinnedSelection = selection;
        input.text = "/rewrite ";
        input.cursorPosition = input.text.length;
        focusComposer();
    }

    // «Спросить об этом» из панели «Проблемы»: то же, что выделение из меню
    // редактора, только вместо текста строки едет сама диагностика (её текст
    // и путь со строкой). Заодно подставляем вопрос в композер: без него
    // человек должен сам догадаться, что спросить про это место.
    function askAboutDiagnostic(info) {
        if (!info || !info.path)
            return;
        pinnedSelection = {
            path: info.path,
            from: info.line,
            to: info.line,
            empty: true,
            text: "",
            diagnostic: info.diagnostic
        };
        input.text = "Что не так в этом месте и как это починить?";
        input.cursorPosition = input.text.length;
        focusComposer();
    }

    function focusComposer() {
        input.forceActiveFocus();
    }

    // Композер не держит клавиатуру: после вопроса фокус уходит наружу
    // (в редактор), чтобы дальше работать горячими клавишами, не кликая.
    signal submitted()

    // Переход к «путь:строка» из шапки карточки инструмента. Делает это Main:
    // у контроллера чата нет ни вкладок, ни редактора (см. EditorPane.gotoLine).
    signal gotoRequested(string path, int line)

    // ── Состояние композера ───────────────────────────────────────────
    // Вложения и упоминания живут в массивах, а не в тексте поля: текст
    // остаётся вопросом, файлы — отдельным payload (их читает C++).
    property var attachments: []
    property var mentions: []
    // Подсказки «/» (команды) и «@» (файлы проекта).
    property bool suggestOpen: false
    property string suggestKind: ""
    property int suggestIndex: 0
    property var suggestItems: []
    // Разовая подсказка композера: «не больше 8 файлов», «файл великоват»…
    property string composerNotice: ""
    // Правка своего вопроса: строка ленты, которую правим (−1 — обычный ввод).
    // Состояние панели, а не делегата: делегаты переиспользуются (reuseItems),
    // и локальный флаг переехал бы на соседнее сообщение.
    property int editRow: -1

    // Правка вопроса начинается с его текста в поле ввода: отправка заменит
    // строку в ленте и перезапустит ход с неё (ChatController::sendRequest,
    // ключ rewindRow), а не добавит вторую пару «вопрос-ответ».
    function beginEditQuestion(row) {
        const text = ChatController.questionText(row)
        if (text.length === 0)
            return
        editRow = row
        input.text = text
        input.cursorPosition = input.text.length
        suggestOpen = false
        input.forceActiveFocus()
    }

    function cancelEdit() {
        editRow = -1
        input.text = ""
        suggestOpen = false
    }

    // ── Поиск по переписке ────────────────────────────────────────────
    // Поиск — навигация, а не фильтр: лента не переписывается, поэтому
    // закрытие поиска ничего не теряет. Совпадения считает контроллер
    // (searchMessages): он один знает строки ленты целиком, включая
    // вывод инструментов и размышления.
    property bool searchOpen: false
    property var searchHits: []
    property int searchIndex: -1
    // Строка, к которой прокрутили: в делегате она обведена акцентом, иначе
    // после перехода непонятно, какое из одинаковых сообщений нашлось.
    property int searchHitRow: -1

    readonly property string searchCountText: {
        if (searchField.text.trim().length === 0)
            return "";
        if (searchHits.length === 0)
            return "не найдено";
        return (searchIndex + 1) + " из " + searchHits.length;
    }

    function openSearch() {
        searchOpen = true;
        searchField.forceActiveFocus();
        searchField.selectAll();
        if (searchField.text.trim().length > 0)
            runSearch();
    }

    // Поиск с готовым запросом (отладочный хук CHUI_DEBUG_CHATFIND): в offscreen
    // мышью в поле не набрать, а вид полоски и обводка найденной строки
    // проверяются глазами.
    function openSearchWith(query) {
        searchOpen = true;
        searchField.text = query;
        runSearch();
    }

    function closeSearch() {
        searchOpen = false;
        searchHitRow = -1;
        searchHits = [];
        searchIndex = -1;
        searchField.text = "";
    }

    function runSearch() {
        searchHits = ChatController.searchMessages(searchField.text);
        searchIndex = searchHits.length > 0 ? 0 : -1;
        revealSearchHit();
    }

    // Переход к совпадению: лента перестаёт липнуть к низу (иначе следующая
    // запись агента утащила бы её вниз от найденного) и встаёт на строку.
    function revealSearchHit() {
        if (searchIndex < 0 || searchIndex >= searchHits.length) {
            searchHitRow = -1;
            return;
        }
        const row = searchHits[searchIndex].row;
        searchHitRow = row;
        log.autoScroll = log.atYEnd;
        log.positionViewAtIndex(row, ListView.Beginning);
    }

    function stepSearch(delta) {
        if (searchHits.length === 0)
            return;
        searchIndex = (searchIndex + delta + searchHits.length) % searchHits.length;
        revealSearchHit();
    }

    // Переход к строке ленты снаружи — поиск по разговорам открыл найденное:
    // та же прокрутка, что у поиска по переписке, только без подсветки.
    function revealRow(row) {
        if (row < 0 || row >= log.count)
            return
        log.autoScroll = false
        log.positionViewAtIndex(row, ListView.Beginning)
    }

    // Отложенный вопрос (набран в занятом ходе): строка композера, а не статус —
    // статус занят ходом («edit_file · 1200 ток.»), а без строки набранный текст
    // исчезал бы молча. Саму отправку делает ChatController::flushQueued.
    readonly property string queuedHint: {
        const text = String(ChatController.queuedText).replace(/\s+/g, " ").trim();
        if (text.length === 0)
            return "";
        const short = text.length > 42 ? text.substring(0, 41) + "…" : text;
        return "ждёт конца хода: «" + short + "»";
    }

    // Жёлтым — только то, что мешает отправке (настройки, vision): ожидание
    // очереди — пояснение, а не тревога.
    readonly property bool composerHintWarning: {
        if (composerNotice.length > 0 || queuedHint.length > 0)
            return false;
        return !ChatController.configured || (hasImageAttachment && !ChatController.vision);
    }

    // Есть ли среди вложений картинка: от этого зависит предупреждение
    // «модель не понимает изображения» — такие вложения в запрос не уходят.
    readonly property bool hasImageAttachment: {
        for (let i = 0; i < attachments.length; ++i) {
            if (attachments[i].type === "image")
                return true;
        }
        return false;
    }

    // Подсказка под полем ввода. Разовая новость важнее постоянных
    // предупреждений: иначе ответ на Ctrl+V («вложено из буфера») затрёт
    // предупреждение о выключенном vision.
    readonly property string composerHint: {
        if (composerNotice.length > 0)
            return composerNotice;
        if (queuedHint.length > 0)
            return queuedHint;
        if (!ChatController.configured)
            return "ключ не задан";
        if (hasImageAttachment && !ChatController.vision)
            return "картинка не уйдёт: включите «Модель понимает изображения» в настройках AI";
        return "";
    }

    readonly property var composerCommands: [
        { key: "/explain", title: "Объяснить код", hint: "что делает, риски" },
        { key: "/fix", title: "Найти и исправить ошибку", hint: "причина и правка" },
        { key: "/tests", title: "Тесты на изменение", hint: "что и как проверять" },
        { key: "/review", title: "Ревью кода", hint: "баги, краевые случаи" },
        { key: "/plan", title: "План шагами", hint: "без правок" },
        { key: "/rewrite", title: "Переписать выделенное", hint: "правка по просьбе" }
    ]

    // Команда — первое слово вопроса, если оно из списка. Проверяет и C++,
    // здесь она нужна, чтобы подсветить и не отправить мусор.
    function composerCommand(text) {
        const first = String(text).split(/\s+/)[0].toLowerCase();
        for (let i = 0; i < composerCommands.length; ++i) {
            if (composerCommands[i].key === first)
                return first;
        }
        return "";
    }

    function notice(text) {
        composerNotice = text;
        if (text.length > 0)
            noticeTimer.restart();
    }

    function pathOfUrl(url) {
        var text = String(url);
        if (text.indexOf("file://") === 0)
            text = decodeURIComponent(text.substring(7));
        return text;
    }

    function baseName(path) {
        const parts = String(path).split("/");
        return parts[parts.length - 1] || String(path);
    }

    // Одно вложение по пути: диалог, перетаскивание и буфер обмена идут сюда,
    // поэтому путь — единственный общий вид у всех источников. Тип, размер и
    // превью спрашиваем у ClipboardHelper: картинка из буфера уже сохранена
    // во временный PNG, поэтому её видно миниатюрой, а не именем.
    function addAttachmentPath(path) {
        if (attachments.length >= 8) {
            notice("не больше 8 файлов на вопрос");
            return false;
        }
        const text = String(path);
        for (let i = 0; i < attachments.length; ++i) {
            if (attachments[i].path === text)
                return false;
        }
        const info = ClipboardHelper.validateFile(text);
        if (!info.ok) {
            notice(info.error.length > 0 ? info.error
                                         : "файл не подходит: " + baseName(text));
            return false;
        }
        const next = attachments.slice();
        // width/height/tokens нужны ChatImages: по ним считается бюджет хода
        // и не приходится ещё раз читать файл ради двух чисел.
        next.push({ name: info.name, path: info.path, type: info.type,
                      previewUrl: info.previewUrl, sizeBytes: info.sizeBytes,
                      width: info.width || 0, height: info.height || 0,
                      tokens: info.tokens || 0 });
        attachments = next;
        return true;
    }

    function addAttachment(url) {
        addAttachmentPath(pathOfUrl(url));
    }

    // Файлы и картинки из буфера: QClipboard живёт в C++, QML его не видит.
    // Разбор один на все входы (Ctrl+V, «+», Ctrl+Shift+V) — classify().
    // Фокус при этом не трогаем: вложение можно добавить, не забирая
    // клавиатуру у редактора.
    function attachFromClipboard() {
        const found = ClipboardHelper.classify();
        const list = found.attachments || [];
        var added = 0;
        for (let i = 0; i < list.length; ++i) {
            if (attachments.length >= 8) {
                notice("не больше 8 файлов на вопрос");
                return added;
            }
            if (addAttachmentPath(list[i].path))
                ++added;
        }
        if (added > 0) {
            // Браузерное «копировать картинку» кладёт в буфер ещё и текст:
            // без подсказки человек не догадается, что текст вставляется
            // обходным путём — Ctrl+Alt+V (см. Keys.onPressed ниже).
            notice("вложено из буфера: " + filesCountText(added)
                   + ((found.hasText || false) ? " · Ctrl+Alt+V — вставить текст" : ""));
            return added;
        }
        // Ничего не добавили — объясняем, что в буфере: молчащий Ctrl+V
        // выглядит как поломка.
        if (found.error && found.error.length > 0)
            notice(found.error);
        else if (found.type === "text")
            notice("в буфере текст, а не файл или картинка");
        else if (found.type === "none")
            notice("буфер пуст");
        else
            notice("эти вложения уже добавлены");
        return 0;
    }

    // Вложение из буфера — это файл или картинка? Нужно и Ctrl+V (перехватывать
    // ли вставку), и меню «+» (гасить ли пункт).
    function clipboardHasAttachment() {
        const found = ClipboardHelper.classify();
        return found.type === "file" || found.type === "image";
    }

    // «1 файл / 2 файла / 5 файлов» — подсказка в меню «+» и в извещении
    // композера; в QML нет ни plural, ни tr с числом.
    function filesCountText(n) {
        if (n === 0)
            return "нет файлов";
        const tail = n % 100;
        if (tail >= 11 && tail <= 14)
            return n + " файлов";
        if (n % 10 === 1)
            return n + " файл";
        if (n % 10 === 2 || n % 10 === 3 || n % 10 === 4)
            return n + " файла";
        return n + " файлов";
    }

    // Что лежит в буфере — читаем при открытии меню «+», а не на каждом кадре:
    // обращение к QClipboard дёргает систему, а картинка ещё и кодируется в PNG.
    property var clipboardInfo: ({ type: "none", attachments: [], error: "" })

    function refreshClipboardFiles() {
        clipboardInfo = ClipboardHelper.classify();
        return clipboardInfo.attachments || [];
    }

    // Подсказка пункта «Из буфера обмена»: у картинки нет числа файлов.
    function clipboardHint() {
        if (clipboardInfo.type === "image")
            return "изображение";
        if (clipboardInfo.type === "file")
            return filesCountText((clipboardInfo.attachments || []).length);
        if (clipboardInfo.type === "text")
            return "текст";
        return "пусто";
    }

    function removeAttachment(index) {
        const next = attachments.slice();
        next.splice(index, 1);
        attachments = next;
    }

    function addMention(item) {
        for (let i = 0; i < mentions.length; ++i) {
            if (mentions[i].path === item.path)
                return;
        }
        const next = mentions.slice();
        next.push({ name: item.name, path: item.path, relPath: item.relPath });
        mentions = next;
    }

    function removeMention(index) {
        const next = mentions.slice();
        next.splice(index, 1);
        mentions = next;
    }

    // Токен под курсором: «/…» в начале строки или «@…» после пробела.
    function suggestionToken() {
        const pos = input.cursorPosition;
        const head = input.text.substring(0, pos);
        const match = head.match(/(^|\s)([\/@])([^\s]*)$/);
        if (!match)
            return null;
        if (match[2] === "/" && match.index !== 0)
            return null;
        return { trigger: match[2], query: match[3],
            start: match.index + match[1].length, end: pos };
    }

    function refreshSuggestions() {
        const token = suggestionToken();
        if (!token || !input.activeFocus) {
            suggestOpen = false;
            fileDebounce.stop();
            return;
        }
        if (token.trigger === "@") {
            // Поиск файлов обходит проект синхронно — ждём паузу в наборе,
            // чтобы не сканировать дерево на каждую букву.
            suggestKind = "file";
            fileDebounce.restart();
            return;
        }
        fileDebounce.stop();

        const query = token.query.toLowerCase();
        var items = [];
        for (let i = 0; i < composerCommands.length; ++i) {
            const command = composerCommands[i];
            // Ключ команды хранится с «/», запрос — без него.
            if (query.length === 0 || command.key.substring(1).indexOf(query) === 0)
                items.push({ key: command.key, title: command.title, hint: command.hint });
        }
        suggestKind = "command";
        suggestItems = items;
        suggestIndex = 0;
        suggestOpen = items.length > 0;
    }

    function loadFileSuggestions() {
        const token = suggestionToken();
        if (!token || token.trigger !== "@" || !input.activeFocus) {
            suggestOpen = false;
            return;
        }
        const query = token.query.toLowerCase();
        var items = [];
        // Файлы ищет дерево проекта: у него уже есть потолок и пропуск build/.
        if (typeof controller !== "undefined" && controller && controller.fileTree) {
            const files = controller.fileTree.listFiles(query, 8);
            for (let i = 0; i < files.length; ++i) {
                items.push({ path: files[i].path, relPath: files[i].relPath,
                               name: files[i].name, title: files[i].name,
                               hint: files[i].relPath });
            }
        }
        suggestItems = items;
        suggestIndex = 0;
        suggestOpen = items.length > 0;
    }

    function applySuggestion(index) {
        const token = suggestionToken();
        if (!token || index < 0 || index >= suggestItems.length)
            return;
        const item = suggestItems[index];
        var insert = "";
        if (suggestKind === "command") {
            insert = item.key + " ";
        } else {
            insert = "@" + item.relPath + " ";
            addMention(item);
        }
        input.text = input.text.substring(0, token.start) + insert
                + input.text.substring(token.end);
        input.cursorPosition = token.start + insert.length;
        suggestOpen = false;
        input.forceActiveFocus();
    }

    function submit() {
        const text = input.text.trim();
        if (text.length === 0)
            return;

        // Один словарь на весь запрос: вопрос, команда, вложения, упоминания
        // и контекст активного файла. Что из этого уйдёт модели, решает C++.
        var payload = {
            text: text,
            command: composerCommand(text),
            attachments: attachments,
            mentions: mentions
        };
        if (panel.useContext && panel.contextFile.length > 0 && panel.activeDocument) {
            payload.contextName = panel.contextFile;
            payload.contextText = panel.activeDocument.text;
        }
        // Шапка шага: путь и строки едут всегда, текст выделения — только при
        // включённом контексте активного файла (по флагу, как договорено).
        // Выделение из меню («Спросить об этом») главнее текущего: его человек
        // выбрал намеренно, и текст в нём есть всегда.
        const selection = panel.pinnedSelection
              ? panel.pinnedSelection
              : (typeof panel.selectionProvider === "function"
                 ? panel.selectionProvider(panel.useContext) : null);
        if (selection && selection.path)
            payload.editor = selection;
        // Правка вопроса: та же отправка, но с точкой отката — контроллер
        // снимет хвост ленты и заменит текст вопроса, а не добавит новый.
        if (panel.editRow >= 0)
            payload.rewindRow = panel.editRow;
        ChatController.sendRequest(payload);
        panel.editRow = -1;

        input.text = "";
        attachments = [];
        mentions = [];
        pinnedSelection = null;
        suggestOpen = false;
        composerNotice = "";
        imagePreview.close();
        // Композер клавиатуру не держит: гасим фокус поля, а Main.qml отдаёт
        // его редактору — дальше работают горячие клавиши, без лишнего клика.
        input.focus = false;
        panel.submitted();
    }

    // Вложение в ленте: тот же чип, но без крестика — отправленный файл из
    // вопроса не убрать. Картинка — миниатюрой (клик открывает превью), файл —
    // именем. Данные — из строки (Message::attachments), поэтому чипы есть и у
    // перечитанного разговора.
    component FeedAttachmentChip: Rectangle {
        id: feedChip
        property string label: ""
        property string previewUrl: ""
        readonly property bool image: previewUrl.length > 0
        signal previewed()

        implicitWidth: feedChip.image ? 40 : Math.min(feedLabel.implicitWidth + 14, 194)
        implicitHeight: feedChip.image ? 40 : 20
        radius: Theme.radiusLarge
        color: Theme.control
        border.width: feedChip.image ? 1 : 0
        border.color: Theme.border

        Image {
            anchors.fill: parent
            anchors.margins: 1
            source: feedChip.previewUrl
            fillMode: Image.PreserveAspectCrop
            // Миниатюра, а не полноразмер: 40 px в вёрстке — 40 px в памяти.
            sourceSize.width: 40
            sourceSize.height: 40
            asynchronous: true
            cache: false
            visible: feedChip.image
        }

        TapHandler {
            enabled: feedChip.image
            onTapped: feedChip.previewed()
        }

        Label {
            id: feedLabel
            anchors.centerIn: parent
            width: Math.min(implicitWidth, 180)
            visible: !feedChip.image
            text: feedChip.label
            elide: Text.ElideMiddle
            color: Theme.textSecondary
            font.family: Theme.uiFont
            font.pixelSize: 10
        }
    }

    // Чип файла в композере: вложение или упоминание. Крестик убирает файл
    // из запроса, текст вопроса при этом не трогается. У картинки чип —
    // миниатюра 64×64 с тем же крестиком и кликом на превью.
    component ComposerChip: Rectangle {
        id: chip
        property string label: ""
        property string previewUrl: ""
        readonly property bool image: previewUrl.length > 0
        signal removed()
        signal previewed()

        implicitWidth: chip.image ? 64 : chipRow.implicitWidth + 16
        implicitHeight: chip.image ? 64 : 22
        radius: Theme.radiusLarge
        color: Theme.control
        border.width: chip.image ? 1 : 0
        border.color: Theme.border

        // Миниатюра: PreserveAspectCrop заполняет квадрат без полей, а
        // кладём её только для картинок — у файла остаётся текстовый чип.
        Image {
            id: thumb
            anchors.fill: parent
            source: chip.previewUrl
            fillMode: Image.PreserveAspectCrop
            asynchronous: true
            cache: false
            visible: chip.image
            // Скругление углов не обрезает Image, но рамка чипа закрывает
            // разницу: миниатюра утоплена на пиксель.
            anchors.margins: 1
        }

        HoverHandler { id: chipHover }

        TapHandler {
            enabled: chip.image
            onTapped: chip.previewed()
        }

        // Крестик поверх миниатюры: у картинки нет строки, куда его поставить.
        Rectangle {
            visible: chip.image
            width: 14
            height: 14
            radius: width / 2
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.margins: 2
            color: Theme.popup
            opacity: removeHover.hovered ? 1 : 0.85

            Label {
                anchors.centerIn: parent
                text: "×"
                color: removeHover.hovered ? Theme.text : Theme.textSecondary
                font.pixelSize: 10
            }

            HoverHandler { id: removeHover }
            TapHandler { onTapped: chip.removed() }
        }

        RowLayout {
            id: chipRow
            anchors.centerIn: parent
            spacing: 6
            visible: !chip.image

            Label {
                text: chip.label
                color: Theme.textSecondary
                font.family: Theme.uiFont
                font.pixelSize: 11
                elide: Text.ElideMiddle
                Layout.maximumWidth: 150
            }

            Label {
                text: "×"
                color: chipHover.hovered ? Theme.text : Theme.textTertiary
                font.pixelSize: 12

                TapHandler { onTapped: chip.removed() }
            }
        }
    }

    // Пункт меню композера: 24 px, подпись слева, подсказка справа.
    // Недоступный пункт гаснет, но остаётся на месте — меню не прыгает.
    component ComposerMenuItem: Rectangle {
        id: menuItem
        property string label: ""
        property string hint: ""
        property bool available: true
        signal tapped()

        height: 24
        radius: Theme.radius
        color: (menuItemHover.hovered && available) ? Theme.control : "transparent"

        Text {
            anchors.verticalCenter: parent.verticalCenter
            anchors.left: parent.left
            anchors.leftMargin: 8
            anchors.right: hintItem.left
            anchors.rightMargin: 8
            text: menuItem.label
            elide: Text.ElideRight
            color: menuItem.available ? Theme.textSecondary : Theme.textDisabled
            font.family: Theme.uiFont
            font.pixelSize: 12
        }

        Text {
            id: hintItem
            anchors.verticalCenter: parent.verticalCenter
            anchors.right: parent.right
            anchors.rightMargin: 8
            text: menuItem.hint
            color: Theme.textTertiary
            font.family: Theme.uiFont
            font.pixelSize: 10
        }

        HoverHandler {
            id: menuItemHover
            cursorShape: menuItem.available ? Qt.PointingHandCursor : Qt.ArrowCursor
        }

        TapHandler {
            onTapped: if (menuItem.available) menuItem.tapped()
        }
    }

    // Ctrl+Shift+V — вложить файлы из буфера, не трогая поле ввода: обычный
    // Ctrl+V остаётся за полем, он вставляет текст. В редакторе это сочетание
    // ничего не делает, поэтому конфликта нет.
    Shortcut {
        sequences: ["Ctrl+Shift+V"]
        enabled: panel.visible
        onActivated: panel.attachFromClipboard()
    }

    Timer {
        id: noticeTimer
        interval: 4000
        onTriggered: panel.composerNotice = ""
    }

    // Заметки о настройках (бюджет урезан окном модели, уровень сброшен) живут
    // в ChatController; раньше их было видно только в разделе AI окна
    // «Настройки». Подсказка разовая, как и остальные новости композера:
    // постоянная строка под полем читалась бы как часть интерфейса.
    Connections {
        target: ChatController
        function onSettingsNoteChanged() {
            if (ChatController.settingsNote.length > 0)
                panel.notice(ChatController.settingsNote);
        }
    }

    // Пауза в наборе перед поиском файлов для «@»: обход проекта не на каждую букву.
    Timer {
        id: fileDebounce
        interval: 140
        onTriggered: panel.loadFileSuggestions()
    }

    // Пауза перед поиском по переписке: лента бывает длинной, а каждая буква —
    // проход по всем строкам.
    Timer {
        id: searchDebounce
        interval: 140
        onTriggered: panel.runSearch()
    }

    // QML не даёт доступа к буферу обмена напрямую: невидимый TextEdit
    // копирует выделенное — этим пользуется кнопка «копировать» в блоке кода.
    TextEdit {
        id: clipper
        visible: false
    }

    function copyToClipboard(text) {
        clipper.text = text;
        clipper.selectAll();
        clipper.copy();
    }

    // Длительности в шапках карточек: до секунды — миллисекунды, дальше —
    // секунды с одним знаком. Запятая, а не точка: интерфейс русский.
    function formatMs(ms) {
        if (ms <= 0)
            return "";
        return ms < 1000 ? ms + " мс" : (ms / 1000).toFixed(1).replace(".", ",") + " с";
    }

    // Инструменты агента (list_dir/read_file/search_text/write_file) работают только
    // внутри открытого проекта — корень отдаёт контроллер приложения.
    Binding {
        target: ChatController
        property: "projectRoot"
        value: controller && controller.projectPath ? controller.projectPath : ""
        restoreMode: Binding.RestoreNone
    }

    // Варианты пилюль композера. Ключи те же, что у ChatController.mode/access/effort.
    // Значок и цвет — у каждого варианта свои: облачко у «Вопроса», голова
    // робота у «Агента», список у «Плана»; закрытый замок у «Спрашивать»,
    // открытый оранжевый — у «Полного доступа» (тот же тон, что у warning).
    // Пилюля доступа выводит только замок — без подписи (см. Pill.showLabel):
    // что именно выбрано, видно по дужке и по подсказке при наведении.
    readonly property var modeOptions: [
        { key: "ask", title: "Вопрос", icon: "bubble", tint: Theme.textSecondary },
        { key: "agent", title: "Агент", icon: "robot", tint: Theme.accent },
        { key: "plan", title: "План", icon: "plan", tint: Theme.modified }
    ]
    // Доступ — три ступени, а не две (TASKS.md, P2.6): «Спрашивать» не даёт
    // инструментов правки вовсе, «По одному вызову» даёт, но каждый вызов ждёт
    // разрешения карточкой, «Полный доступ» выполняет сразу. Жёлтый тон ключа
    // — тот же, что у «Плана»: это не запрет, а предупреждение.
    readonly property var accessOptions: [
        { key: "ask", title: "Спрашивать", icon: "lock", tint: Theme.textSecondary },
        { key: "confirm", title: "Спрашивать по одному вызову", icon: "key", tint: Theme.modified },
        { key: "full", title: "Полный доступ", icon: "lockOpen", tint: Theme.conflicted }
    ]
    // Значок модели: звёздочка у думающих (признак — тот же C++, что включает
    // пилюлю: ответ /models, а без него — имя: reason/think/o-серия/*-pro/*-r1),
    // молния у быстрых (flash/mini/fast), кристалл у остальных. Проверка режима
    // идёт первой: у o3-mini в имени есть «mini», но модель думает — значок
    // должен совпадать с подписью пилюли, а не спорить с ней. Id передаётся как
    // есть: ответ сервера знает модель по точному имени, регистр важен.
    function modelIcon(name) {
        var n = String(name).toLowerCase();
        if (ChatController.isReasoningModel(String(name)))
            return "sparkle";
        if (n.indexOf("flash") >= 0 || n.indexOf("mini") >= 0 || n.indexOf("fast") >= 0)
            return "bolt";
        return "chip";
    }
    function modelTint(name) {
        var icon = panel.modelIcon(name);
        return icon === "bolt" ? Theme.yellow
                               : icon === "sparkle" ? Theme.purple
                                                    : Theme.accent;
    }
    readonly property var modelOptions: {
        var list = ChatController.availableModels
        var out = []
        for (var i = 0; i < list.length; ++i)
            out.push({ key: list[i], title: list[i],
                         icon: panel.modelIcon(list[i]), tint: panel.modelTint(list[i]) })
        if (out.length === 0)
            out.push({ key: ChatController.modelName, title: ChatController.modelName,
                         icon: panel.modelIcon(ChatController.modelName),
                         tint: panel.modelTint(ChatController.modelName) })
        return out
    }
    // Думающая модель у провайдера есть? Без неё уровни размышлений
    // нечего включать: пилюля остаётся подписью (см. Pill.selectable).
    readonly property bool reasoningAvailable: ChatController.reasoningAvailable
                                               || ChatController.reasoning
    // Уровень — это не отдельный параметр API: он включает reasoning-модель
    // и задаёт бюджет её ответа (AiSettings::effortTokens). Сами цифры в
    // подсказку приходят из C++ (ChatController.effortBudgetText): зашитые здесь
    // разъехались бы с таблицей и не знали бы про окно модели.
    // Пока такой модели нет, список пуст: выбирать нечего.
    // Лампочка одна, а цвет — по уровню: серый у «Авто» (бюджет из настроек),
    // темнее к «Низкой», фирменный фиолетовый у «Высокой».
    readonly property var effortOptions: panel.reasoningAvailable ? [
                                                                        { key: "auto", title: "Авто", icon: "bulb", tint: Theme.textSecondary },
                                                                        { key: "low", title: "Низкая", icon: "bulb", tint: Qt.darker(Theme.purple, 1.5) },
                                                                        { key: "medium", title: "Средняя", icon: "bulb", tint: Qt.darker(Theme.purple, 1.2) },
                                                                        { key: "high", title: "Высокая", icon: "bulb", tint: Theme.purple }
                                                                    ] : []
    // Плотность ленты. Выбор живёт в ChatController (переживает перезапуск)
    // и настраивается в окне настроек (раздел AI): здесь — только правила
    // показа, что свёрнуто, а что раскрыто.
    readonly property string density: ChatController.density

    title: "AI-чат"

    // Шапки у панели нет: модель и режим выбираются пилюлями композера,
    // настройки и очистка переписки живут в меню окна.
    headerVisible: false

    // Настройки живут в окне «Настройки» (qml/SettingsDialog.qml, раздел AI):
    // экземпляра шторки в панели больше нет, отсюда только очистка переписки.
    function clearChat() { ChatController.clear() }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 6
        spacing: 6

        // Полоска поиска по переписке: над лентой, потому что лента
        // прокручивается под ней. Прячется целиком — «просто строка» занимала
        // бы высоту и без запроса.
        Rectangle {
            objectName: "chatSearchBar"
            Layout.fillWidth: true
            visible: panel.searchOpen
            height: visible ? searchRow.implicitHeight + 8 : 0
            radius: Theme.radius
            color: Theme.panel
            border.width: 1
            border.color: Theme.border

            RowLayout {
                id: searchRow
                anchors.fill: parent
                anchors.margins: 4
                spacing: 6

                AppTextField {
                    id: searchField
                    objectName: "chatSearchField"
                    Layout.fillWidth: true
                    placeholderText: qsTr("что искать в переписке")
                    // Enter и стрелки — переход к следующему совпадению:
                    // список открыт только по запросу, и листать его мышью
                    // пришлось бы от ленты к полю и обратно.
                    onAccepted: panel.stepSearch(1)
                    onTextChanged: searchDebounce.restart()
                    Keys.onEscapePressed: panel.closeSearch()

                    Keys.onDownPressed: panel.stepSearch(1)
                    Keys.onUpPressed: panel.stepSearch(-1)
                }

                Label {
                    objectName: "chatSearchCount"
                    text: panel.searchCountText
                    color: Theme.textTertiary
                    font.pixelSize: 10
                }

                AppButton {
                    objectName: "chatSearchPrev"
                    text: "↑"
                    implicitHeight: 22
                    enabled: panel.searchHits.length > 0
                    onClicked: panel.stepSearch(-1)
                }

                AppButton {
                    objectName: "chatSearchNext"
                    text: "↓"
                    implicitHeight: 22
                    enabled: panel.searchHits.length > 0
                    onClicked: panel.stepSearch(1)
                }

                AppButton {
                    objectName: "chatSearchClose"
                    text: "×"
                    implicitHeight: 22
                    onClicked: panel.closeSearch()
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ListView {
                id: log
                objectName: "chatLog"
                anchors.fill: parent
                clip: true
                // Поля от краёв панели: без них текст липнет к рамке островка.
                // Слева — Theme.chatPadding (8, как внутренние поля композера),
                // справа плюс 6 под полосу прокрутки: она лежит внутри ленты,
                // и без запаса ложится на правый край карточек и на шеврон раскрытия.
                anchors.leftMargin: Theme.chatPadding
                anchors.rightMargin: Theme.chatPadding + 6
                anchors.topMargin: 4
                // Плотность меняет ритм ленты и сами делегаты. База — 12 px:
                // 16 между репликами добавляет topGap делегата.
                spacing: panel.density === "compact" ? 8 : Theme.chatSpacing
                // reuseItems: шаг агента дописывает сообщения пачками, и без
                // переиспользования каждый шаг создавал и убивал все делегаты
                // ленты. Состояние разворотов из-за этого живёт в модели.
                reuseItems: true
                cacheBuffer: 2000
                boundsBehavior: Flickable.StopAtBounds
                model: ChatController
                onCountChanged: requestStick()
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                // Автоскролл: держимся за низ, пока пользователь сам не отлистал
                // вверх. Отлистал — лента стоит, иначе читать невозможно.
                property bool autoScroll: true
                // Прилипаем, если до низа не больше этого — чтобы небольшой зазор
                // от движения колеса не считался уходом вверх.
                readonly property real stickSlack: 32
                // Если контента меньше окна — прокрутки нет, прилипание не нужно.
                readonly property bool contentFits: contentHeight <= height + stickSlack
                // Позиция ленты на прошлом событии: по её движению видно, кто
                // сдвинул ленту — пользователь или наше прилипание.
                property real lastContentY: contentY

                // Прилипание НЕ выполняется на каждое событие. Шаг агента — это
                // пачка вставок: каждая карточка поднимает contentHeight, двигает
                // contentY и создаёт делегаты. Раньше на каждое такое событие
                // звался positionViewAtEnd(), а он тут же менял contentY и заводил
                // следующий круг: десятки пересчётов вёрстки в секунду, и UI-поток
                // целиком занят прокруткой. Теперь события только взводят таймер —
                // не больше одной прокрутки на кадр.
                function requestStick() {
                    if (!autoScroll || contentFits || stickTimer.running)
                        return
                    stickTimer.start()
                }

                Timer {
                    id: stickTimer
                    interval: 16
                    repeat: false
                    onTriggered: {
                        if (!log.autoScroll)
                            return
                        log.positionViewAtEnd()
                        // Высота делегатов доезжает поэтапно (шрифты, развороты,
                        // подсветка) — догоняем низ вторым проходом, но только если
                        // первый не довёл: без этой проверки крутилась бы карусель.
                        Qt.callLater(function() {
                            if (log.autoScroll && !log.atYEnd)
                                log.positionViewAtEnd()
                        })
                    }
                }

                onContentHeightChanged: requestStick()

                // Отлипание считаем по самой ленте, а не по таймеру «тишины».
                // Пока идёт шаг агента, записи прибывают каждые 100–200 мс: прилипание
                // срабатывает постоянно, сторож простоя не успевал взвестись, и колесо
                // откатывалось назад — историю во время действий было не прочесть.
                // Прилипание двигает ленту только к низу, поэтому уменьшение contentY —
                // всегда действие пользователя (колесо или перетаскивание). Уменьшение
                // у самого низа не считается: так подтягивается лента, когда карточка
                // над окном свернулась и контент стал ниже.
                onContentYChanged: {
                    if (contentY < lastContentY - 1 && !atYEnd)
                        autoScroll = false
                    lastContentY = contentY
                }

                // Вернулся к низу — снова следим за новыми записями.
                onAtYEndChanged: if (atYEnd) autoScroll = true

                // Вопрос агента — пауза хода: прокручиваем к карточке даже
                // если пользователь листал ленту. Иначе карточка появляется
                // вне вида, а подсказка в композере одна — отвечать не на что.
                Connections {
                    target: ChatController
                    function onPromptPendingChanged() {
                        if (!ChatController.promptPending)
                            return;
                        log.autoScroll = true;
                        log.positionViewAtEnd();
                        // Высота карточки доезжает после вёрстки — догоняем.
                        Qt.callLater(function() {
                            log.positionViewAtEnd();
                        });
                    }
                }

                // Внизу — только «воздух», чтобы плавающая кнопка «к новым»
                // не закрывала последнее сообщение. Сама кнопка лежит поверх
                // ленты: footer уезжает вместе с контентом и был бы виден
                // только у самого низа, то есть ровно тогда, когда не нужен.
                footer: Item {
                    width: log.width
                    height: log.autoScroll ? 0 : 30
                }

                delegate: Item {
                    id: messageRow
                    required property string kind
                    required property string text
                    required property string thinking
                    required property bool pending
                    required property var blocks
                    // Роли карточки инструмента и её разворота. Состояние —
                    // в модели: делегаты переиспользуются (reuseItems), и
                    // локальный bool переехал бы на соседнее сообщение.
                    required property string toolName
                    required property string toolSummary
                    // Путь файла, если вызов сохранил прежнюю версию (снимок
                    // FileHistory): в шапке появляется «вернуть как было».
                    required property string toolUndo
                    // Текст открытого диффа этой правки: пусто — блока нет
                    // (считает контроллер, см. toggleToolDiff).
                    required property string toolDiff
                    required property int toolMs
                    required property bool toolOk
                    required property bool toolExpanded
                    required property bool thinkingExpanded
                    required property int thinkingMs
                    // Карточка вопроса ask_user: варианты ответа, признак
                    // закрытия и сам ответ — тоже в модели (reuseItems).
                    required property var promptOptions
                    required property bool promptAnswered
                    required property string promptAnswer
                    // Остаток времени на ответ («осталось 14:59») — тоже роль
                    // модели: тикает она, а не QML-таймер в делегате.
                    required property string promptCountdown
                    // Карточка подтверждения вызова: та же форма, другая шапка.
                    required property bool promptApproval
                    // Ответ оборван потолком (finish_reason=length): у строки
                    // появляется «продолжить» — досыл без повтора вопроса.
                    required property bool truncated
                    // Куда ведёт вывод карточки: [{ path, line, label }]. Разбор
                    // «путь:строка» живёт в контроллере (toolTargetsFor): делегат
                    // не должен разбирать текст на каждой пересборке вёрстки.
                    required property var toolTargets
                    // Вложения вопроса: [{ name, path, type, image, previewUrl }].
                    // Строка их хранит (Message::attachments), поэтому чипы есть
                    // и у вопроса, отправленного до перезапуска.
                    required property var attachments
                    required property int index

                    readonly property bool mine: kind === "user"
                    readonly property bool notice: kind === "notice"
                    // Ошибка сети/API — отдельная карточка с красной рамкой:
                    // иначе она неотличима от обычного текста ответа.
                    readonly property bool isError: kind === "error"
                    // Вывод инструмента — служебная запись: свёрнута по умолчанию,
                    // разворачивается кликом по шапке.
                    readonly property bool isTool: kind === "tool"
                    // Вопрос пользователю — не инструмент: своя карточка
                    // с кнопками вариантов и полем своего ответа.
                    readonly property bool isPrompt: kind === "prompt"
                    // Цена шага агентского хода — служебная строка: одна
                    // серая строка, без пузыря и без markdown.
                    readonly property bool isUsage: kind === "usage"
                    // Ответ модели: единственная строка с «копировать» и (после
                    // обрыва по потолку) с «продолжить».
                    readonly property bool answer: kind === "assistant"

                    // «Плотная» прячет удачные вызовы инструментов: остаются
                    // ошибки и сам ответ. Ошибки не прячем никогда.
                    readonly property bool folded: (isTool && panel.density === "compact" && toolOk)
                    // В «Плотной» прячем и цену шага:
                    // остаются ошибки и сам ответ.
                                                   || (isUsage && panel.density === "compact")
                    // Гибридная вёрстка: пузырь — только у реплики пользователя,
                    // ответ агента — плоское полотно во всю ширину ленты.
                    readonly property bool plain: !mine && !notice && !isError && !isPrompt
                                                  && !isUsage
                    readonly property bool showThinking: thinking.length > 0
                                                         && panel.density !== "compact"

                    width: log.width
                    // Ритм ленты: 12 px даёт spacing самого ListView, ещё 4
                    // добавляем в начале новой «смысловой» реплики — итого 16
                    // между вопросом и ответом, но 12 внутри одной реплики.
                    readonly property int topGap: index === 0 ? 0
                                                              : (mine || notice || isError || isPrompt) ? 4 : 0
                    height: visible ? topGap + bubble.height : 0
                    visible: !folded

                    // Натуральная ширина реплики для «обнимающих» карточек
                    // (свой пузырь и notice). implicitWidth Column для этого не
                    // годится: ширина детей задаётся от родителя, поэтому
                    // колонка мерила нули (Rect → Column → Item → Label
                    // сходились в 0, пузырь сжимался до 16 px, текст
                    // пользователя не рисовался вовсе). Отдельный невидимый
                    // Label считает implicitWidth от строки, от раскладки не
                    // зависит — цикла нет.
                    readonly property real hugWidth: measurer.implicitWidth

                    Label {
                        id: measurer
                        visible: false
                        // Меряем только «обнимающие» карточки: плоскому тексту
                        // мерить нечего (он и так во всю ленту), а его строка
                        // бывает огромной (вывод инструмента).
                        text: messageRow.mine || messageRow.notice ? messageRow.text : ""
                        textFormat: Text.PlainText
                        wrapMode: Text.NoWrap
                        font.family: Theme.uiFont
                        font.pixelSize: messageRow.mine ? Theme.chatFontSize
                                                        : Theme.chatSecondaryFontSize
                    }

                    // Найденная строка обведена акцентом: после перехода
                    // непонятно, какое из двух одинаковых сообщений нашли.
                    // Лежит поверх пузыря (z) и повторяет его форму.
                    Rectangle {
                        objectName: "searchHitFrame"
                        visible: panel.searchHitRow === messageRow.index
                        anchors.fill: bubble
                        radius: bubble.topLeftRadius
                        color: "transparent"
                        border.width: 1
                        border.color: Theme.accent
                        z: 3
                    }

                    Rectangle {
                        id: bubble
                        // Ширина у всех веток — ОДНА привязка (см. width ниже).
                        // Анкоры только по вертикали и по стороне выравнивания.
                        anchors.top: parent.top
                        anchors.topMargin: messageRow.topGap
                        anchors.right: messageRow.mine ? parent.right : undefined
                        anchors.left: messageRow.mine ? undefined : parent.left

                        // Внутренние поля пузыря: 12 по горизонтали и 10 по
                        // вертикали — под мелкий шрифт ленты (12 px). У плоского
                        // полотна полей нет — воздух даёт отступ самого ListView.
                        // Служебные строки (ответ, карточка вопроса, цена шага)
                        // живут без полей: воздух даёт отступ самого ListView.
                        readonly property bool flat: messageRow.plain || messageRow.isPrompt
                                                     || messageRow.isUsage
                        readonly property int padH: flat ? 0 : 12
                        readonly property int padV: flat ? 0 : 10

                        // Плоское полотно и карточка ошибки — во всю ленту,
                        // «обнимающие» — по измеренному тексту, но не шире
                        // 82% (иначе пузырь съедает воздух и лента читается
                        // как простыня).
                        width: messageRow.plain || messageRow.isError || messageRow.isPrompt
                               || messageRow.isUsage
                               ? messageRow.width
                               : Math.min(Math.ceil(messageRow.hugWidth) + 2 + 2 * padH,
                                          Math.round(messageRow.width * 0.82))
                        height: bubbleColumn.implicitHeight + 2 * padV
                        // Радиусы: у пузыря пользователя три угла крупных,
                        // а нижний со стороны ленты поджат — читается как
                        // «хвост» и задаёт сторону реплики.
                        topLeftRadius: messageRow.mine ? Theme.chatBubbleRadius : Theme.chatCardRadius
                        topRightRadius: messageRow.mine ? Theme.chatBubbleRadius : Theme.chatCardRadius
                        bottomLeftRadius: messageRow.mine ? Theme.chatBubbleRadius : Theme.chatCardRadius
                        bottomRightRadius: messageRow.mine ? Theme.chatBubbleTailRadius
                                                           : Theme.chatCardRadius
                        color: messageRow.mine ? Theme.chatBubble
                                               : messageRow.notice ? Theme.surfacePopup
                                                                   : messageRow.isError ? Theme.chatErrorFill
                                                                                        : "transparent"
                        border.width: messageRow.notice || messageRow.isError ? 1 : 0
                        border.color: messageRow.isError ? Theme.red : Theme.warning

                        Column {
                            id: bubbleColumn
                            anchors.top: parent.top
                            anchors.topMargin: bubble.padV
                            anchors.left: parent.left
                            anchors.leftMargin: bubble.padH
                            // Ширина ОДИН раз и только здесь, и только от
                            // пузыря: дети считают ширину от Column, Column от
                            // детей, и такой цикл уходил в 0 (текст не рисовался).
                            width: Math.max(0, bubble.width - 2 * bubble.padH)
                            topPadding: 0
                            bottomPadding: 0
                            leftPadding: 0
                            rightPadding: 0
                            spacing: 6

                            // Правка своего вопроса и «ещё раз»: строка вопроса —
                            // точка отката хода, поэтому кнопки есть у любого
                            // вопроса (TASKS.md: «ещё раз» не должен плодить
                            // вторую пару «вопрос-ответ» в ленте).
                            Row {
                                id: questionActions
                                visible: messageRow.mine
                                height: visible ? implicitHeight : 0
                                spacing: 10

                                Label {
                                    objectName: "questionEdit"
                                    text: "править"
                                    color: editQuestionMouse.containsMouse ? Theme.accent
                                                                           : Theme.textTertiary
                                    font.family: Theme.uiFont
                                    font.pixelSize: 10

                                    MouseArea {
                                        id: editQuestionMouse
                                        anchors.fill: parent
                                        anchors.margins: -3
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: panel.beginEditQuestion(messageRow.index)
                                    }
                                }

                                Label {
                                    objectName: "questionRetry"
                                    text: "ещё раз"
                                    color: retryQuestionMouse.containsMouse ? Theme.accent
                                                                            : Theme.textTertiary
                                    font.family: Theme.uiFont
                                    font.pixelSize: 10

                                    MouseArea {
                                        id: retryQuestionMouse
                                        anchors.fill: parent
                                        anchors.margins: -3
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: ChatController.retryQuestion(messageRow.index)
                                    }
                                }
                            }

                            // Размышления модели: свёрнутая полоска
                            // [▸] размышления · 4.2 с [показать], разворот —
                            // серый курсив 12 px. Состояние разворота живёт
                            // в модели (reuseItems), текст в API не возвращается.
                            Rectangle {
                                id: thinkingCard
                                anchors.left: parent.left
                                anchors.right: parent.right
                                visible: messageRow.showThinking
                                height: thinkingColumn.implicitHeight
                                color: Theme.chatCard
                                topLeftRadius: Theme.chatCardRadius
                                topRightRadius: Theme.chatCardRadius
                                bottomLeftRadius: Theme.chatCardRadius
                                bottomRightRadius: Theme.chatCardRadius

                                Column {
                                    id: thinkingColumn
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    // Те же поля, что у шапки инструмента и блока
                                    // кода: карточки ленты не должны гулять.
                                    topPadding: Theme.chatCardPadding
                                    bottomPadding: Theme.chatCardPadding
                                    leftPadding: Theme.chatCardPadding
                                    rightPadding: Theme.chatCardPadding
                                    spacing: 4

                                    // Шапка-хитбокс: клик по пустому месту
                                    // RowLayout не ловит, поэтому MouseArea —
                                    // в обёртке, а не в самой раскладке.
                                    Item {
                                        width: parent.width
                                        height: thinkingRow.implicitHeight

                                        RowLayout {
                                            id: thinkingRow
                                            anchors.fill: parent
                                            spacing: 6

                                            Label {
                                                text: messageRow.thinkingExpanded ? "▾" : "▸"
                                                color: thinkingMouse.containsMouse ? Theme.accent
                                                                                   : Theme.textTertiary
                                                font.family: Theme.uiFont
                                                font.pixelSize: 10
                                            }

                                            Label {
                                                text: "размышления"
                                                color: thinkingMouse.containsMouse ? Theme.text
                                                                                   : Theme.textSecondary
                                                font.family: Theme.uiFont
                                                font.pixelSize: Theme.chatMetaFontSize
                                            }

                                            Label {
                                                visible: messageRow.thinkingMs > 0
                                                text: "· " + panel.formatMs(messageRow.thinkingMs)
                                                color: Theme.textTertiary
                                                font.family: Theme.uiFont
                                                font.pixelSize: Theme.chatMetaFontSize
                                            }

                                            Item { Layout.fillWidth: true }

                                            Label {
                                                text: messageRow.thinkingExpanded ? "свернуть"
                                                                                  : "показать"
                                                color: thinkingMouse.containsMouse ? Theme.accent
                                                                                   : Theme.textTertiary
                                                font.family: Theme.uiFont
                                                font.pixelSize: Theme.chatMetaFontSize
                                            }
                                        }

                                        MouseArea {
                                            id: thinkingMouse
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: ChatController.toggleThinking(messageRow.index)
                                        }
                                    }

                                    Label {
                                        width: parent.width
                                        visible: messageRow.thinkingExpanded
                                        text: messageRow.thinking
                                        textFormat: Text.PlainText
                                        wrapMode: Text.Wrap
                                        color: Theme.textTertiary
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.chatSecondaryFontSize
                                        font.italic: true
                                        lineHeight: 1.6
                                    }
                                }
                            }

                            // Цена шага: одна серая строка над карточками вызовов,
                            // которые этот запрос попросил (ChatUsage::formatStep).
                            // Владелец формата — C++: QML только выводит строку.
                            Label {
                                anchors.left: parent.left
                                anchors.right: parent.right
                                visible: messageRow.isUsage
                                text: messageRow.text
                                elide: Text.ElideRight
                                color: Theme.textTertiary
                                font.family: Theme.uiFont
                                font.pixelSize: Theme.chatMetaFontSize
                            }

                            // Карточка вызова инструмента: шапка
                            // [✓/✗] [имя] [сводка] [время] [шеврон].
                            // Имя, длительность, статус и сводка живут в модели,
                            // поэтому пересоздание делегата ничего не теряет.
                            Rectangle {
                                id: toolCard
                                anchors.left: parent.left
                                anchors.right: parent.right
                                visible: messageRow.isTool
                                // Высота шапки — строка плюс поля сверху и снизу.
                                height: toolHeaderRow.implicitHeight + 2 * Theme.chatCardPadding
                                color: Theme.chatCard
                                topLeftRadius: Theme.chatCardRadius
                                topRightRadius: Theme.chatCardRadius
                                bottomLeftRadius: Theme.chatCardRadius
                                bottomRightRadius: Theme.chatCardRadius
                                // Ошибку инструмента не прячем и не красим в
                                // «предупреждение»: это сбой, а не совет.
                                border.width: messageRow.toolOk ? 0 : 1
                                border.color: Theme.red

                                RowLayout {
                                    id: toolHeaderRow
                                    // Имена для «глаз» (CHUI_DEBUG_UI=chat-tools):
                                    // шапка карточки и её части.
                                    objectName: "toolCardHeader"
                                    // Шапка выше хитбокса карточки (headerMouse
                                    // лежит поверх неё): иначе клик по кнопке
                                    // отката разворачивал бы карточку.
                                    z: 1
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    anchors.leftMargin: Theme.chatCardPadding
                                    anchors.rightMargin: Theme.chatCardPadding
                                    anchors.topMargin: Theme.chatCardPadding
                                    spacing: 6

                                    Label {
                                        text: messageRow.toolOk ? "✓" : "✗"
                                        color: messageRow.toolOk ? Theme.green : Theme.red
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.chatMetaFontSize
                                        font.bold: true
                                    }

                                    Label {
                                        objectName: "toolCardName"
                                        text: messageRow.toolName.length > 0 ? messageRow.toolName
                                                                             : "инструмент"
                                        color: Theme.textSecondary
                                        font.family: Theme.monoFont
                                        font.pixelSize: Theme.chatMetaFontSize
                                    }

                                    Label {
                                        objectName: "toolCardSummary"
                                        Layout.fillWidth: true
                                        visible: messageRow.toolSummary.length > 0
                                        text: messageRow.toolSummary
                                        elide: Text.ElideRight
                                        color: Theme.textTertiary
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.chatMetaFontSize
                                    }

                                    Label {
                                        visible: messageRow.toolMs > 0
                                        text: panel.formatMs(messageRow.toolMs)
                                        color: Theme.textTertiary
                                        font.family: Theme.uiFont
                                        font.pixelSize: 10
                                    }

                                    // Дифф у самой карточки: тот же текст, что в панели
                                    // «Правки хода», но рядом с сообщением, которое правило
                                    // файл. Текст считает контроллер (toggleToolDiff) —
                                    // чтение файла и дифф на каждый пересчёт вёрстки были бы
                                    // дороги.
                                    Label {
                                        objectName: "toolDiffToggle"
                                        visible: messageRow.toolUndo.length > 0
                                        text: messageRow.toolDiff.length > 0 ? "скрыть дифф"
                                                                             : "дифф"
                                        color: diffMouse.containsMouse ? Theme.accent
                                                                       : Theme.textTertiary
                                        font.family: Theme.uiFont
                                        font.pixelSize: 10

                                        MouseArea {
                                            id: diffMouse
                                            anchors.fill: parent
                                            anchors.margins: -4
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: ChatController.toggleToolDiff(messageRow.index)
                                        }
                                    }

                                    // Куда ведёт вывод: первый «путь:строка» из
                                    // него (search_text, diagnostics, git_diff,
                                    // шапка read_file). Переход делает Main: у
                                    // контроллера нет ни вкладок, ни редактора.
                                    Label {
                                        objectName: "toolGoto"
                                        visible: messageRow.toolTargets.length > 0
                                        // Список может быть пустым: видимость
                                        // не спасает от разыменования — текст
                                        // считается всегда.
                                        text: messageRow.toolTargets.length > 0
                                              ? "перейти · " + messageRow.toolTargets[0].label
                                              : ""
                                        Layout.maximumWidth: 160
                                        elide: Text.ElideMiddle
                                        color: gotoMouse.containsMouse ? Theme.accent
                                                                       : Theme.textTertiary
                                        font.family: Theme.uiFont
                                        font.pixelSize: 10

                                        MouseArea {
                                            id: gotoMouse
                                            anchors.fill: parent
                                            anchors.margins: -4
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: panel.gotoRequested(
                                                           messageRow.toolTargets[0].path,
                                                           messageRow.toolTargets[0].line)
                                        }
                                    }

                                    // Откат правки: снимок прежнего текста сделан
                                    // до записи (ai/FileHistory). Видимость и путь —
                                    // из модели: состояние строки переживает reuseItems.
                                    Label {
                                        objectName: "toolUndo"
                                        visible: messageRow.toolUndo.length > 0
                                        text: "вернуть как было"
                                        color: undoMouse.containsMouse ? Theme.accent
                                                                       : Theme.textTertiary
                                        font.family: Theme.uiFont
                                        font.pixelSize: 10

                                        MouseArea {
                                            id: undoMouse
                                            // Поле вокруг текста: попасть в строку
                                            // высотой 10 px мышью нереально.
                                            anchors.fill: parent
                                            anchors.margins: -4
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: ChatController.revertToolWrite(messageRow.index)
                                        }
                                    }

                                    // Раскрытие показывает только значок: слово
                                    // «подробнее» дублировало то, что и так
                                    // видно по повороту шеврона (тот же
                                    // значок, что в проводнике — Chevron).
                                    Chevron {
                                        Layout.alignment: Qt.AlignVCenter
                                        implicitWidth: 10
                                        implicitHeight: 10
                                        expanded: messageRow.toolExpanded
                                        color: headerMouse.containsMouse ? Theme.accent
                                                                         : Theme.textTertiary
                                    }
                                }

                                // Хитбокс — по всей карточке: клик по пустому
                                // месту шапки тоже разворачивает вывод.
                                MouseArea {
                                    id: headerMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: ChatController.toggleTool(messageRow.index)
                                }
                            }

                            // Дифф правки прямо в ленте: строики не пересказывают,
                            // а показывают — здесь же рядом с карточкой шага, кнопки
                            // «оставить» и «вернуть как было» относятся к этому файлу.
                            // Состояние — в модели (toolDiff): делегаты
                            // переиспользуются, и локальный bool уехал бы на соседнее
                            // сообщение.
                            Rectangle {
                                id: toolDiffCard
                                objectName: "toolDiffCard"
                                anchors.left: parent.left
                                anchors.right: parent.right
                                visible: messageRow.isTool && messageRow.toolDiff.length > 0
                                height: visible ? diffColumn.implicitHeight
                                                  + 2 * Theme.chatCardPadding
                                                : 0
                                color: Theme.codeBlockBackground
                                radius: Theme.chatCardRadius
                                border.width: 1
                                border.color: Theme.border
                                clip: true

                                Column {
                                    id: diffColumn
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    anchors.margins: Theme.chatCardPadding
                                    spacing: 2

                                    // Строки диффа разбираются по первому знаку, как в
                                    // файле: «+» — добавлено, «-» — убрано, «@@» —
                                    // заголовок блока. Потолок строк — у changedDiff,
                                    // а высота карточки растёт вместе с ними.
                                    Repeater {
                                        model: messageRow.toolDiff.split("\n")

                                        delegate: Text {
                                            required property string modelData

                                            width: diffColumn.width
                                            text: modelData
                                            textFormat: Text.PlainText
                                            wrapMode: Text.WrapAnywhere
                                            font.family: Theme.monoFont
                                            font.pixelSize: Theme.chatMetaFontSize
                                            color: modelData.charAt(0) === "+" ? Theme.green
                                                                               : modelData.charAt(0) === "-" ? Theme.red
                                                                                                             : modelData.charAt(0) === "@" ? Theme.textTertiary
                                                                                                                                           : Theme.textDim
                                        }
                                    }

                                    Row {
                                        spacing: 6

                                        AppButton {
                                            objectName: "toolDiffAccept"
                                            text: qsTr("Оставить")
                                            implicitHeight: 22
                                            onClicked: {
                                                ChatController.acceptToolWrite(messageRow.index)
                                            }
                                        }

                                        AppButton {
                                            objectName: "toolDiffRevert"
                                            text: qsTr("Вернуть как было")
                                            implicitHeight: 22
                                            danger: true
                                            onClicked: {
                                                ChatController.revertToolWrite(messageRow.index)
                                            }
                                        }
                                    }
                                }
                            }

                            // Карточка вопроса ask_user: агент остановил шаг
                            // и ждёт решения. Сама вёрстка — отдельный
                            // компонент (PromptCard): состояние приходит
                            // ролью строки, решение уходит сигналом, поэтому
                            // карточку проверяет тест без модели и без сети.
                            PromptCard {
                                anchors.left: parent.left
                                anchors.right: parent.right
                                visible: messageRow.isPrompt
                                question: messageRow.text
                                options: messageRow.promptOptions
                                answered: messageRow.promptAnswered
                                answer: messageRow.promptAnswer
                                countdown: messageRow.promptCountdown
                                // Та же карточка служит подтверждением вызова:
                                // меняется только шапка (см. startApproval).
                                kindText: messageRow.promptApproval
                                          ? "подтверждение вызова" : "вопрос агента"
                                onChosen: function (text) {
                                    ChatController.answerPrompt(messageRow.index, text)
                                }
                                onSkipped: ChatController.answerPrompt(messageRow.index, "")
                            }

                            // Тело вывода инструмента: свёрнутое — прячем целиком
                            // (в списке файлов шапка и есть весь ответ), развёрнутое —
                            // показываем блоки как есть, без обрезки по строкам.
                            Column {
                                id: messageBody
                                objectName: "toolCardBody"
                                // Анкоры, а не `parent.width`: у плоского полотна
                                // ширина колонки не задана, и messageBody
                                // схлопывался в нулевую ширину — текст ответа
                                // агента просто не рисовался.
                                anchors.left: parent.left
                                anchors.right: parent.right
                                // Карточка вопроса и цена шага рисуют текст сами:
                                // второй раз (блоками markdown) он не нужен.
                                visible: (!messageRow.isTool || messageRow.toolExpanded)
                                         && !messageRow.isPrompt && !messageRow.isUsage
                                topPadding: messageRow.isTool ? Theme.chatCardPadding : 0
                                // Воздух между блоками зависит от пары соседей:
                                // перед заголовком — больше, вокруг кода — больше.
                                // Раньше spacing был плоский, поэтому заголовки
                                // прилипали к предыдущему абзацу. Теперь воздух
                                // добавляет сам делегат (см. topPad ниже).
                                spacing: 0

                                Repeater {
                                    // Свёрнутый вывод (карточка инструмента) не
                                    // должен держать делегаты блоков: их текст всё
                                    // равно невидим, а markdown в нём — самый
                                    // дорогой для вёрстки.
                                    model: messageBody.visible ? messageRow.blocks : []

                                    delegate: Item {
                                        id: blockRow
                                        required property var modelData
                                        required property int index

                                        readonly property string blockKind: modelData.kind || "text"
                                        readonly property string marker: modelData.marker || "•"
                                        readonly property string codeText: modelData.text || ""
                                        // Готовая подсветка от Markdown (StyledText).
                                        // Пустая — рисуем исходник как plain-текст.
                                        readonly property string codeHtml: modelData.html || ""
                                        readonly property bool done: modelData.done === true
                                        readonly property string codeLang: modelData.lang || ""
                                        readonly property int depth: modelData.depth || 0
                                        readonly property int level: modelData.level || 1
                                        // Таблица: ячейки приходят готовым html, ширины —
                                        // относительными весами (см. Markdown::blocks).
                                        readonly property var tableHeader: modelData.header || []
                                        readonly property var tableRows: modelData.rows || []
                                        readonly property var tableAligns: modelData.aligns || []
                                        readonly property var colWeights: modelData.widths || []
                                        // Заголовки расходятся по размеру: h1 > h2 > h3+,
                                        // но остаются не мельче основного текста чата.
                                        readonly property int fontSize: blockKind === "heading"
                                                                        ? ([Theme.chatFontSize + 4, Theme.chatFontSize + 2,
                                                                            Theme.chatFontSize][Math.min(level, 3) - 1])
                                                                        : Theme.chatFontSize
                                        readonly property color blockColor:
                                            blockKind === "quote" ? Theme.textSecondary
                                                                  : messageRow.isError ? Theme.textError
                                                                                       : messageRow.notice ? Theme.warning
                                                                                                           : Theme.text

                                        width: messageBody.width
                                        height: blockColumn.implicitHeight + topPad

                                        // Воздух перед блоком: заголовок отделяется
                                        // сильнее, код, цитата и таблица — заметно, текст —
                                        // слабо, пункты списка — почти слитно (своего воздуха
                                        // у них нет: строки идут одна за другой).
                                        readonly property int topPad:
                                            index === 0 ? 0
                                                        : blockKind === "heading" ? (level <= 2 ? 14 : 10)
                                                                                  : (blockKind === "code" || blockKind === "quote"
                                                                                     || blockKind === "table") ? 10
                                                                                                               : blockKind === "item" ? 3 : 8

                                        // Акцентная черта цитаты — фоном, не элементом:
                                        // Column не должна считать её отдельным блоком.
                                        Rectangle {
                                            visible: blockRow.blockKind === "quote"
                                            x: -8
                                            y: 1
                                            width: 2
                                            height: Math.max(0, blockColumn.implicitHeight - 2)
                                            radius: width / 2
                                            color: Theme.accent
                                            opacity: 0.55
                                        }

                                        Column {
                                            id: blockColumn
                                            width: parent.width
                                            y: blockRow.topPad
                                            spacing: 4

                                            // Абзац, заголовок и цитата — один Label:
                                            // разница только в начертании.
                                            Label {
                                                width: parent.width
                                                visible: blockRow.blockKind === "text"
                                                         || blockRow.blockKind === "heading"
                                                         || blockRow.blockKind === "quote"
                                                text: modelData.html || ""
                                                textFormat: Text.RichText
                                                wrapMode: Text.Wrap
                                                color: blockRow.blockKind === "quote" ? Theme.textSecondary : blockRow.blockColor
                                                font.family: Theme.uiFont
                                                font.pixelSize: blockRow.fontSize
                                                font.bold: blockRow.blockKind === "heading"
                                                font.italic: blockRow.blockKind === "quote"
                                                lineHeight: Theme.chatLineHeight
                                                // Заголовок отрывается от предыдущего блока,
                                                // цитата — дышит по вертикали.
                                                topPadding: blockRow.blockKind === "heading" ? 4 : 0
                                                bottomPadding: blockRow.blockKind === "quote" ? 2 : 0
                                            }

                                            // Пункт списка: маркер и текст в строку.
                                            Row {
                                                x: blockRow.depth * 12
                                                width: parent.width - x
                                                visible: blockRow.blockKind === "item"
                                                spacing: 6

                                                Label {
                                                    id: markerLabel
                                                    text: blockRow.marker
                                                    color: blockRow.done ? Theme.accent : Theme.textTertiary
                                                    font.family: Theme.uiFont
                                                    font.pixelSize: Theme.chatFontSize
                                                    font.bold: blockRow.marker !== "•"
                                                }

                                                Label {
                                                    width: parent.width - markerLabel.width - 6
                                                    text: modelData.html || ""
                                                    textFormat: Text.RichText
                                                    wrapMode: Text.Wrap
                                                    color: blockRow.done ? Theme.textTertiary : blockRow.blockColor
                                                    font.strikeout: blockRow.done
                                                    font.family: Theme.uiFont
                                                    font.pixelSize: Theme.chatFontSize
                                                    lineHeight: Theme.chatLineHeight
                                                }
                                            }

                                            // Настоящий Rectangle, а не Label, поэтому
                                            // высота 1 не сворачивается — для не-rule
                                            // блоков прячем его упаковкой, а не visible.
                                            Item {
                                                width: parent.width
                                                height: blockRow.blockKind === "rule" ? 1 : 0

                                                Rectangle {
                                                    width: parent.width
                                                    height: 1
                                                    color: Theme.border
                                                }
                                            }

                                            // Таблица: ячейки и ширины колонок
                                            // собирает ChatTable — компонент общий
                                            // с тестами, поэтому вёрстка таблицы
                                            // проверяется без скриншота.
                                            ChatTable {
                                                width: parent.width
                                                visible: blockRow.blockKind === "table"
                                                header: blockRow.tableHeader
                                                rows: blockRow.tableRows
                                                aligns: blockRow.tableAligns
                                                weights: blockRow.colWeights
                                                textColor: blockRow.blockColor
                                            }

                                            // Код: своя карточка, горизонтальный скролл
                                            // (переносить код нельзя — теряются отступы)
                                            // и кнопка копирования.
                                            Rectangle {
                                                width: parent.width
                                                visible: blockRow.blockKind === "code"
                                                // В свёрнутом выводе инструмента показываем
                                                // только первые 12 строк: остальное — за
                                                // разворотом. Обрезка по высоте Flickable,
                                                // не по Label, иначе текст продолжает
                                                // рисоваться за карточкой.
                                                readonly property bool clipped:
                                                    messageRow.isTool && !messageRow.toolExpanded
                                                    && codeLabel.implicitHeight > 12 * codeLineStep
                                                readonly property int codeLineStep:
                                                    Math.round(codeLabel.font.pixelSize * Theme.lineHeight)
                                                // Свёрнутый вывод: шапка + зазор + 12 строк.
                                                // Считаем от вёрстки, а не магическим «26»:
                                                // иначе высота обрезки разъезжается с полями
                                                // карточки при смене шрифта.
                                                readonly property real clippedHeight:
                                                    codeHeaderRow.implicitHeight + codeInner.spacing
                                                    + 12 * codeLineStep
                                                height: visible ? Math.min(codeInner.implicitHeight,
                                                                           clipped ? clippedHeight
                                                                                   : codeInner.implicitHeight)
                                                                  + 2 * Theme.chatCardPadding : 0
                                                radius: Theme.radius
                                                color: Theme.codeBlockBackground
                                                border.width: 1
                                                border.color: Theme.border
                                                clip: true

                                                Column {
                                                    id: codeInner
                                                    x: Theme.chatCardPadding
                                                    y: Theme.chatCardPadding
                                                    width: parent.width - 2 * Theme.chatCardPadding
                                                    spacing: 4

                                                    // Шапка блока: язык и «копировать».
                                                    // Её высота нужна и обрезке свёрнутого
                                                    // вывода (см. clippedHeight выше).
                                                    RowLayout {
                                                        id: codeHeaderRow
                                                        width: parent.width
                                                        spacing: 6

                                                        Label {
                                                            text: blockRow.codeLang.length > 0
                                                                  ? blockRow.codeLang : "код"
                                                            color: Theme.textTertiary
                                                            font.family: Theme.uiFont
                                                            font.pixelSize: 10
                                                        }

                                                        Item { Layout.fillWidth: true }

                                                        Label {
                                                            text: "копировать"
                                                            color: copyMouse.containsMouse
                                                                   ? Theme.text : Theme.textTertiary
                                                            font.family: Theme.uiFont
                                                            font.pixelSize: 10

                                                            MouseArea {
                                                                id: copyMouse
                                                                anchors.fill: parent
                                                                anchors.margins: -4
                                                                hoverEnabled: true
                                                                cursorShape: Qt.PointingHandCursor
                                                                onClicked: {
                                                                    panel.copyToClipboard(blockRow.codeText);
                                                                    copiedTimer.restart();
                                                                }
                                                            }

                                                            // Подтверждение в ту же строку — без тоста.
                                                            Timer {
                                                                id: copiedTimer
                                                                interval: 1200
                                                            }

                                                            // Без Item-обёртки: top/bottom/verticalCenter
                                                            // внутри Column запрещены, а RowLayout эту
                                                            // подпись не растягивает — 0 по ширине безопасно.
                                                            Item {
                                                                width: 0
                                                                height: copyHint.implicitHeight

                                                                Label {
                                                                    id: copyHint
                                                                    anchors.left: parent.right
                                                                    anchors.leftMargin: 6
                                                                    anchors.verticalCenter: parent.verticalCenter
                                                                    visible: copiedTimer.running
                                                                    text: "скопировано"
                                                                    color: Theme.accent
                                                                    font.family: Theme.uiFont
                                                                    font.pixelSize: 10
                                                                }
                                                            }
                                                        }
                                                    }

                                                    Flickable {
                                                        width: parent.width
                                                        height: codeLabel.implicitHeight
                                                        contentWidth: codeLabel.implicitWidth
                                                        contentHeight: codeLabel.implicitHeight
                                                        clip: true
                                                        boundsBehavior: Flickable.StopAtBounds

                                                        ScrollBar.horizontal: ScrollBar {
                                                            policy: codeLabel.implicitWidth > parent.width
                                                                    ? ScrollBar.AlwaysOn
                                                                    : ScrollBar.AlwaysOff
                                                        }

                                                        Label {
                                                            id: codeLabel
                                                            // Подсветку собирает Markdown, а исходник
                                                            // для «копировать» остаётся в codeText:
                                                            // разметка и буфер обмена не связаны.
                                                            text: blockRow.codeHtml.length > 0
                                                                  ? blockRow.codeHtml : blockRow.codeText
                                                            textFormat: blockRow.codeHtml.length > 0
                                                                        ? Text.RichText
                                                                        : Text.PlainText
                                                            wrapMode: Text.NoWrap
                                                            color: Theme.text
                                                            font.family: Theme.monoFont
                                                            font.pixelSize: 12
                                                            lineHeight: Theme.lineHeight
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }

                                // Ответ ещё не пришёл (или разбирать нечего): единственное
                                // что есть — сырой текст. Пока парсер не выдал ни одного
                                // видимого блока (например, открытый ``` без содержимого),
                                // он тоже остаётся единственным.
                                Label {
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    // В стриме текст растёт на глазах, а блоки
                                    // markdown до конца ответа не считаются: пока
                                    // они пусты, показываем сырой текст, а «…» —
                                    // только когда текста ещё нет вовсе.
                                    visible: messageRow.blocks.length === 0
                                             && (messageRow.text.length > 0 || messageRow.pending)
                                    text: messageRow.pending && messageRow.text.length === 0
                                          ? "…" : messageRow.text
                                    textFormat: Text.PlainText
                                    wrapMode: Text.Wrap
                                    color: messageRow.isError ? Theme.textError
                                                              : messageRow.notice ? Theme.warning : Theme.text
                                    font.family: Theme.uiFont
                                    font.pixelSize: Theme.chatFontSize
                                    lineHeight: Theme.chatLineHeight
                                }
                            }

                            // Что приложено к вопросу: после отправки от вложений
                            // оставался только текст, и человек не видел, ушли ли
                            // файлы с запросом. Ряд под текстом, как в композере.
                            Flow {
                                objectName: "questionAttachments"
                                anchors.left: parent.left
                                anchors.right: parent.right
                                visible: messageRow.mine && messageRow.attachments.length > 0
                                spacing: 4

                                Repeater {
                                    model: messageRow.attachments

                                    delegate: FeedAttachmentChip {
                                        required property var modelData

                                        label: modelData.name || ""
                                        previewUrl: modelData.image ? modelData.previewUrl : ""
                                        onPreviewed: {
                                            imagePreview.source = modelData.previewUrl;
                                            imagePreview.open();
                                        }
                                    }
                                }
                            }

                            // Действия у самого ответа: абзацы рисуются Label
                            // с RichText и мышью не выделяются, поэтому копируем
                            // ответ целиком (TASKS.md, «Чат»). «Продолжить» —
                            // только у строки, оборванной по потолку ответа.
                            Row {
                                id: answerActions
                                objectName: "answerActions"
                                visible: messageRow.answer && messageRow.text.length > 0
                                height: visible ? implicitHeight : 0
                                spacing: 10

                                Label {
                                    objectName: "answerCopy"
                                    text: answerCopyTimer.running ? "скопировано" : "копировать"
                                    color: answerCopyMouse.containsMouse ? Theme.accent
                                                                         : Theme.textTertiary
                                    font.family: Theme.uiFont
                                    font.pixelSize: 10

                                    MouseArea {
                                        id: answerCopyMouse
                                        anchors.fill: parent
                                        anchors.margins: -3
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            panel.copyToClipboard(messageRow.text)
                                            answerCopyTimer.restart()
                                        }
                                    }

                                    Timer {
                                        id: answerCopyTimer
                                        interval: 1200
                                    }
                                }

                                Label {
                                    objectName: "answerContinue"
                                    visible: messageRow.truncated
                                    text: "продолжить"
                                    color: answerContinueMouse.containsMouse ? Theme.accent
                                                                            : Theme.textTertiary
                                    font.family: Theme.uiFont
                                    font.pixelSize: 10

                                    MouseArea {
                                        id: answerContinueMouse
                                        anchors.fill: parent
                                        anchors.margins: -3
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: ChatController.continueAnswer(messageRow.index)
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // «К новым»: плавает над лентой, пока она отлипла от низа.
            Rectangle {
                id: jumpChip
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 6
                width: jumpRow.implicitWidth + 20
                height: 28
                // Скругление — как у пилюль и чипов композера (см. Pill).
                radius: Theme.radiusLarge
                visible: !log.autoScroll && log.count > 0
                color: jumpMouse.containsMouse ? Theme.accentFill : Theme.surfacePopup
                border.width: 1
                // На синей заливке рамка-акцент не видна — по наведению
                // подсвечиваем кант светлой ступенью.
                border.color: jumpMouse.containsMouse
                              ? Qt.rgba(1, 1, 1, 0.35) : Theme.border

                Label {
                    id: jumpRow
                    anchors.centerIn: parent
                    text: "↓ к новым сообщениям"
                    // По наведению плашка заливается синим: текст на ней
                    // должен быть светлым, а не акцентным (иначе синее на синем).
                    color: jumpMouse.containsMouse ? Theme.textHover : Theme.textDim
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.chatMetaFontSize
                }

                MouseArea {
                    id: jumpMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        log.autoScroll = true
                        log.positionViewAtEnd()
                        Qt.callLater(function() { log.positionViewAtEnd() })
                    }
                }
            }

            // Пустая переписка: чем полезна панель и чем она подключена.
            Column {
                anchors.centerIn: parent
                width: parent.width - 32
                spacing: 8
                visible: log.count === 0

                Label {
                    width: parent.width
                    text: "Спросите про код: объяснить, найти ошибку, переписать участок."
                    color: Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                }

                Label {
                    width: parent.width
                    text: ChatController.configured
                          ? "Модель: " + ChatController.modelName
                          : "Ключ не задан — откройте ⚙ в шапке чата"
                    color: ChatController.configured ? Theme.textDim : Theme.warning
                    font.pixelSize: 11
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                }
            }
        }

        // ── Композер ──────────────────────────────────────────────────
        // Плавающая карточка: строка состояния, вложения, поле, пилюли и
        // отправка. Глубину даёт мягкая тень, а обводка — та же тонкая
        // ступень Theme.border, что и у островков: карточка читается той же
        // деталью, что и панели. Кольца акцента по фокусу нет — оно
        // превращало карточку в поле формы.
        Rectangle {
            id: composerCard
            Layout.fillWidth: true
            Layout.preferredHeight: composerColumn.implicitHeight + 16
            radius: Theme.popupRadius
            // Фон — как у окна, а не попап-ступень: карточка не «выступает»
            // светлым пятном на панели чата.
            color: Theme.background
            // Обводка как у Island: 1 px по Theme.border.
            border.width: 1
            border.color: Theme.border

            // Тень: тёмный ореол на 2 px шире карточки. Отдельный слой, а не
            // MultiEffect: тот держит сцену в FBO на каждый кадр.
            Rectangle {
                z: -1
                anchors.fill: parent
                anchors.margins: -2
                anchors.topMargin: 0
                radius: composerCard.radius + 2
                color: "#33000000"
            }

            ColumnLayout {
                id: composerColumn
                // Отступы одинаковые со всех сторон (8 px): текст, чипы и
                // нижняя полоса стоят на одном поле, без «широко сбоку,
                // тесно сверху».
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                anchors.topMargin: 8
                anchors.bottomMargin: 8
                spacing: 6

                // Ход не доведён: рабочий диалог шага уцелел (в памяти после
                // сбоя или в файле треда после перезапуска), поэтому продолжение
                // идёт с того же шага — без повтора сделанных вызовов и без
                // второго вопроса. Отказ убирает кнопку, лента остаётся.
                RowLayout {
                    objectName: "chatResumeBanner"
                    Layout.fillWidth: true
                    spacing: 6
                    visible: ChatController.resumeAvailable

                    Label {
                        Layout.fillWidth: true
                        text: ChatController.resumeHint
                        color: Theme.warning
                        font.family: Theme.uiFont
                        font.pixelSize: 11
                        elide: Text.ElideRight
                    }

                    AppButton {
                        objectName: "chatResumeTurn"
                        text: qsTr("Продолжить ход")
                        implicitHeight: 22
                        onClicked: ChatController.resumeTurn()
                    }

                    AppButton {
                        objectName: "chatDropResume"
                        text: qsTr("Не надо")
                        implicitHeight: 22
                        danger: true
                        onClicked: ChatController.dropResume()
                    }
                }

                // Агент ждёт ответа на ask_user: вопрос живёт в ленте, а не
                // в композере, поэтому подсказываем, где именно ответить.
                Label {
                    Layout.fillWidth: true
                    visible: ChatController.promptPending
                    text: "агент ждёт ответа — ответьте в карточке вопроса в ленте"
                    color: Theme.warning
                    font.family: Theme.uiFont
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }

                // Один блок чипов: контекст активного файла, вложения и
                // упоминания @. Модели всё это уходит одним блоком контекста
                // (ChatController::contextBlock), поэтому и в UI — один ряд,
                // а не разные места. Крестик убирает файл из запроса.
                Flow {
                    Layout.fillWidth: true
                    spacing: 5
                    visible: panel.hasContextChip || panel.attachments.length > 0
                             || panel.mentions.length > 0 || panel.editRow >= 0
                             || panel.pinnedSelection !== null

                    // Активный файл — тоже участник контекста, поэтому живёт
                    // в общем ряду. Крестик выключает его для следующих
                    // вопросов; вернуть — пункт в меню «+».
                    ComposerChip {
                        visible: panel.hasContextChip
                        label: panel.contextChipLabel
                        onRemoved: panel.useContext = false
                    }

                    Repeater {
                        model: panel.attachments
                        // required-свойства обязательны: ComposerChip — встроенный
                        // компонент, а с pragma ComponentBehavior: Bound контекст
                        // делегата ему не виден (modelData/index без объявления —
                        // ReferenceError, и чип остаётся пустым крестиком).
                        delegate: ComposerChip {
                            required property var modelData
                            required property int index

                            label: modelData.name
                            previewUrl: modelData.previewUrl || ""
                            onRemoved: panel.removeAttachment(index)
                            onPreviewed: {
                                imagePreview.source = modelData.previewUrl;
                                imagePreview.open();
                            }
                        }
                    }

                    Repeater {
                        model: panel.mentions
                        delegate: ComposerChip {
                            required property var modelData
                            required property int index

                            label: "@" + modelData.relPath
                            onRemoved: panel.removeMention(index)
                        }
                    }

                    // Правка вопроса: поле держит текст правимого вопроса, а не
                    // новый. Крестик возвращает обычный ввод.
                    ComposerChip {
                        objectName: "composerEditChip"
                        visible: panel.editRow >= 0
                        label: "правка вопроса"
                        onRemoved: panel.cancelEdit()
                    }

                    // Выделение из меню редактора: видно, о чём именно спросят,
                    // и его можно снять, не закрывая панель.
                    ComposerChip {
                        objectName: "composerSelectionChip"
                        visible: panel.pinnedSelection !== null
                        label: panel.selectionChipLabel
                        onRemoved: panel.pinnedSelection = null
                    }
                }

                // Поле растёт от одной строки до десяти, дальше — вертикальный
                // скролл: композер не должен съедать ленту. Пустая строка
                // в простое — лишняя высота под курсором.
                ScrollView {
                    id: inputScroll
                    Layout.fillWidth: true
                    readonly property int lineHeight: Math.ceil(input.font.pixelSize * 1.45)
                    Layout.preferredHeight: Math.min(Math.max(input.contentHeight,
                                                              lineHeight),
                                                     lineHeight * 10)
                    clip: true
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    ScrollBar.vertical.policy: ScrollBar.AsNeeded

                    TextArea {
                        id: input
                        objectName: "chatInput"
                        // Контекстное меню — своё, в стиле окна: штатное
                        // базового стиля открывается системным попапом.
                        ContextMenu.menu: AppTextContextMenu {
                            id: inputMenu
                            editor: input
                        }
                        // Tab из редактора не должен уводить клавиатуру в чат:
                        // в композер попадают только кликом.
                        activeFocusOnTab: false
                        width: parent.width
                        color: Theme.text
                        font.family: Theme.uiFont
                        font.pixelSize: 13
                        wrapMode: TextEdit.Wrap
                        padding: 0
                        background: null
                        selectByMouse: true

                        // Подсказка набирается мельче вводимого текста: это справка,
                        // а не вопрос, и так она помещается в строку целиком.
                        Text {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            visible: input.text.length === 0
                            text: "Спросите про код… Enter — отправить, "
                                  + "Shift+Enter — новая строка"
                            color: Theme.placeholderText
                            font.family: Theme.uiFont
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                        }

                        Keys.onPressed: function (event) {
                            // Открытые подсказки забирают стрелки, Enter и Esc.
                            if (panel.suggestOpen) {
                                if (event.key === Qt.Key_Down) {
                                    panel.suggestIndex = Math.min(panel.suggestIndex + 1,
                                                                  panel.suggestItems.length - 1);
                                    event.accepted = true;
                                    return;
                                }
                                if (event.key === Qt.Key_Up) {
                                    panel.suggestIndex = Math.max(panel.suggestIndex - 1, 0);
                                    event.accepted = true;
                                    return;
                                }
                                if (event.key === Qt.Key_Escape) {
                                    panel.suggestOpen = false;
                                    event.accepted = true;
                                    return;
                                }
                                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                                        || event.key === Qt.Key_Tab) {
                                    if (!(event.modifiers & Qt.ShiftModifier)) {
                                        panel.applySuggestion(panel.suggestIndex);
                                        event.accepted = true;
                                        return;
                                    }
                                }
                            }

                            // Ctrl+V, когда в буфере файл или картинка, — это
                            // вложение, а не текст: картинку вставить в поле
                            // нечем, а путь файла — не вопрос. Текстовую
                            // вставку не трогаем, она остаётся за TextArea.
                            //
                            // Alt — признак «нужен текст»: браузерное
                            // «копировать картинку» кладёт в буфер и текст, и
                            // без обходного пути (Ctrl+Alt+V) его не вставить.
                            // QML сам такую комбинацию не обрабатывает, поэтому
                            // вставляем вручную, а не пропускаем событие дальше.
                            if (event.key === Qt.Key_V
                                    && (event.modifiers & Qt.ControlModifier)) {
                                if (event.modifiers & Qt.AltModifier) {
                                    input.paste();
                                    event.accepted = true;
                                    return;
                                }
                                if (!(event.modifiers & Qt.ShiftModifier)
                                        && panel.clipboardHasAttachment()) {
                                    panel.attachFromClipboard();
                                    event.accepted = true;
                                    return;
                                }
                            }

                            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                // Enter — отправить, Shift+Enter — новая строка.
                                if (event.modifiers & Qt.ShiftModifier)
                                    return;
                                // Ctrl+Enter — тоже новая строка: привычка из
                                // чатов, где Enter отправляет. TextArea такую
                                // комбинацию сам не обрабатывает — вставляем.
                                if (event.modifiers & Qt.ControlModifier) {
                                    input.insert(input.cursorPosition, "\n");
                                    event.accepted = true;
                                    return;
                                }
                                panel.submit();
                                event.accepted = true;
                            }
                        }

                        onTextChanged: if (activeFocus) panel.refreshSuggestions()
                        onCursorPositionChanged: if (activeFocus) panel.refreshSuggestions()
                    }
                }

                // Разовая подсказка композера и предупреждение о настройках.
                // Отдельной строкой: полосу с пилюлями и отправкой не сдвигает.
                Label {
                    Layout.fillWidth: true
                    visible: text.length > 0
                    text: panel.composerHint
                    elide: Text.ElideRight
                    color: panel.composerHintWarning ? Theme.warning : Theme.textTertiary
                    font.family: Theme.uiFont
                    font.pixelSize: 11
                }

                // Нижняя полоса: пилюли режима, доступа, модели и размышлений
                // слева, «+» и отправка справа — всё на одной линии.
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 5

                    Flow {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        spacing: 5

                        Pill {
                            objectName: "pillMode"
                            options: panel.modeOptions
                            currentKey: ChatController.mode
                            hint: "что делает ассистент: объясняет, правит файлы или сначала предлагает план"
                            onPicked: function (key) { ChatController.mode = key; }
                        }
                        Pill {
                            objectName: "pillAccess"
                            options: panel.accessOptions
                            currentKey: ChatController.access
                            showLabel: false
                            // Подписи в самой пилюле нет — выбранное состояние
                            // называет подсказка: иначе о нём говорит только замок.
                            hint: ChatController.mode === "agent"
                                  ? (ChatController.access === "full"
                                     ? "«Полный доступ»: правка файлов и команды без подтверждений"
                                     : ChatController.access === "confirm"
                                       ? "«Спрашивать по одному вызову»: правка, команда и сеть — с разрешения на каждый вызов"
                                       : "«Спрашивать»: перед правками перечисляю шаги, файлы не меняются сами")
                                  : "доступ работает в режиме «Агент»: в «Вопросе» и «Плане» файлы не правятся"
                            onPicked: function (key) { ChatController.access = key; }
                        }
                        Pill {
                            objectName: "pillModel"
                            options: panel.modelOptions
                            currentKey: ChatController.modelName
                            hint: ChatController.availableModels.length > 0
                                  ? "модель провайдера: список из GET /models"
                                  : "список моделей придёт после «Проверить» в настройках AI"
                            onPicked: function (key) { ChatController.modelName = key; }
                        }
                        Pill {
                            objectName: "pillEffort"
                            // Подписи «Размышления:» нет: о теме говорит
                            // лампочка, а текст в пилюле — только уровень.
                            icon: "bulb"
                            options: panel.effortOptions
                            currentKey: ChatController.effort
                            selectable: panel.reasoningAvailable
                            placeholder: "нет модели"
                            hint: panel.reasoningAvailable
                                  ? "уровень включает модель с размышлениями и задаёт бюджет ответа: "
                                    + ChatController.effortBudgetText
                                  : "у провайдера нет модели с размышлениями (reason*/think*/*-pro) — включать нечего"
                            onPicked: function (key) { ChatController.effort = key; }
                        }
                    }

                    // «+» — прикрепить файл. Перетаскивание работает на всю панель.
                    Rectangle {
                        id: attachButton
                        Layout.alignment: Qt.AlignVCenter
                        implicitWidth: 22
                        implicitHeight: 22
                        radius: Theme.radiusLarge
                        color: attachHover.hovered ? Theme.controlHover : "transparent"
                        border.width: 1
                        border.color: Theme.border

                        Label {
                            anchors.centerIn: parent
                            text: "+"
                            color: Theme.textSecondary
                            font.pixelSize: 15
                        }

                        HoverHandler {
                            id: attachHover
                            cursorShape: Qt.PointingHandCursor
                        }

                        TapHandler {
                            onTapped: {
                                panel.refreshClipboardFiles();
                                attachMenu.visible ? attachMenu.close() : attachMenu.open();
                            }
                        }
                    }

                    // Акцентная отправка: стрелка вверх / стоп.
                    Rectangle {
                        id: sendButton
                        Layout.alignment: Qt.AlignVCenter
                        // Размер тот же, что у пилюль и «+»: ряд из одной
                        // высоты читается как одна полоса управления.
                        implicitWidth: 22
                        implicitHeight: 22
                        radius: Theme.radiusLarge
                        color: !ChatController.busy
                               ? (sendMouse.containsMouse ? Qt.lighter(Theme.accent, 1.15)
                                                          : Theme.accent)
                               : (sendMouse.containsMouse ? Qt.lighter(Theme.dangerFill, 1.1)
                                                          : Theme.dangerFill)
                        opacity: ChatController.busy || input.text.trim().length > 0 ? 1 : 0.55

                        Label {
                            anchors.centerIn: parent
                            text: ChatController.busy ? "■" : "↑"
                            color: Theme.textHover
                            font.pixelSize: ChatController.busy ? 8 : 13
                            font.bold: true
                        }

                        MouseArea {
                            id: sendMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: ChatController.busy ? ChatController.cancel() : panel.submit()
                        }
                    }
                }
            }

            // Меню «+»: у вложения два источника — диск и буфер обмена.
            // Пункт про буфер гаснет, если файлов там нет: молчащий клик хуже.
            Popup {
                id: attachMenu
                parent: composerCard
                x: composerCard.width - width - 8
                y: -height - 6
                width: 216
                padding: 4
                z: 11

                background: Rectangle {
                    color: Theme.popup
                    radius: Theme.radius
                    border.width: 1
                    border.color: Theme.border
                }

                contentItem: Column {
                    spacing: 1

                    ComposerMenuItem {
                        width: attachMenu.width - 8
                        label: "Файлы на диске…"
                        onTapped: {
                            attachMenu.close();
                            attachDialog.open();
                        }
                    }

                    ComposerMenuItem {
                        width: attachMenu.width - 8
                        label: "Из буфера обмена"
                        hint: panel.clipboardHint()
                        available: panel.clipboardInfo.type === "file"
                                   || panel.clipboardInfo.type === "image"
                        onTapped: {
                            attachMenu.close();
                            panel.attachFromClipboard();
                        }
                    }

                    // Контекст активного файла — тот же участник запроса, что
                    // вложения: крестик на чипе его убирает, а вернуть можно
                    // только здесь — исчезнувший чип иначе не вернуть.
                    ComposerMenuItem {
                        width: attachMenu.width - 8
                        label: panel.useContext ? "Убрать контекст активного файла"
                                                : "Добавить контекст активного файла"
                        hint: panel.contextFile
                        available: panel.contextFile.length > 0
                        onTapped: {
                            attachMenu.close();
                            panel.useContext = !panel.useContext;
                        }
                    }
                }
            }

            // Превью картинки-вложения: в миниатюре 64×64 текст со скриншота
            // не разобрать. Открывается кликом по чипу, по центру панели —
            // над композером ему места не хватит.
            Popup {
                id: imagePreview
                parent: panel
                property string source: ""
                width: Math.min(panel.width - 48, 560)
                height: Math.min(panel.height - 96, 420)
                x: (panel.width - width) / 2
                y: (panel.height - height) / 2
                padding: 6
                z: 12

                background: Rectangle {
                    color: Theme.surfacePopup
                    radius: Theme.radius
                    border.width: 1
                    border.color: Theme.border
                }

                contentItem: Image {
                    source: imagePreview.source
                    fillMode: Image.PreserveAspectFit
                    asynchronous: true
                    cache: false
                }
            }

            // Подсказки «/» и «@»: всплывают над карточкой, не отнимая места
            // у поля. Enter/Tab или клик — выбрать, Esc — закрыть.
            Rectangle {
                id: suggestPopup
                visible: panel.suggestOpen && panel.suggestItems.length > 0
                // По ширине поля: внутренний отступ карточки — 8 px.
                x: 8
                y: -height - 6
                width: composerCard.width - 16
                height: Math.min(panel.suggestItems.length, 6) * 26 + 8
                radius: Theme.popupRadius
                color: Theme.surfacePopup
                border.width: 1
                border.color: Theme.border
                z: 10

                ListView {
                    id: suggestList
                    anchors.fill: parent
                    anchors.margins: 4
                    clip: true
                    model: panel.suggestItems
                    currentIndex: panel.suggestIndex
                    boundsBehavior: Flickable.StopAtBounds
                    onCurrentIndexChanged: positionViewAtIndex(currentIndex, ListView.Contain)

                    delegate: Rectangle {
                        required property var modelData
                        required property int index

                        width: suggestList.width
                        height: 26
                        radius: Theme.radius
                        color: index === panel.suggestIndex ? Theme.control
                               : (rowHover.hovered ? Theme.hover : "transparent")

                        HoverHandler { id: rowHover }

                        TapHandler {
                            onTapped: panel.applySuggestion(index)
                        }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            spacing: 8

                            Label {
                                text: modelData.title
                                elide: Text.ElideRight
                                color: Theme.text
                                font.family: Theme.uiFont
                                font.pixelSize: 12
                            }

                            Label {
                                Layout.fillWidth: true
                                text: modelData.hint
                                elide: Text.ElideMiddle
                                horizontalAlignment: Text.AlignRight
                                color: Theme.textTertiary
                                font.family: Theme.uiFont
                                font.pixelSize: 10
                            }
                        }
                    }
                }
            }
        }
    }

    // Файлы можно перетащить в панель — они станут вложениями вопроса.
    // DropArea прозрачен для кликов: мышь и клавиатура работают как раньше.
    DropArea {
        id: dropZone
        anchors.fill: parent
        onEntered: (drag) => drag.accept(Qt.CopyAction)
        onDropped: (drop) => {
            drop.accept(Qt.CopyAction);
            for (let i = 0; i < drop.urls.length; ++i)
                panel.addAttachment(drop.urls[i]);
        }
    }

    Rectangle {
        anchors.fill: parent
        visible: dropZone.containsDrag
        enabled: false
        color: Theme.accent
        opacity: 0.10
        radius: Theme.islandRadius
    }

    FileDialog {
        id: attachDialog
        title: "Прикрепить файлы"
        fileMode: FileDialog.OpenFiles
        onAccepted: {
            for (let i = 0; i < selectedFiles.length; ++i)
                panel.addAttachment(selectedFiles[i]);
        }
    }
}
