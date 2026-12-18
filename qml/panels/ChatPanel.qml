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
        composerInput.openContextMenu()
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
        composerInput.text = "/rewrite ";
        composerInput.cursorPosition = composerInput.text.length;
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
        composerInput.text = "Что не так в этом месте и как это починить?";
        composerInput.cursorPosition = composerInput.text.length;
        focusComposer();
    }

    function focusComposer() {
        composerInput.focusInput();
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
        composerInput.text = text
        composerInput.cursorPosition = composerInput.text.length
        suggestOpen = false
        composerInput.focusInput()
    }

    function cancelEdit() {
        editRow = -1
        composerInput.text = ""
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

    function revealSearchHit() {
        if (searchIndex < 0 || searchIndex >= searchHits.length) {
            searchHitRow = -1;
            return;
        }
        const row = searchHits[searchIndex].row;
        searchHitRow = row;
        log.autoScroll = log.atYEnd;
        // Номер строки — от контроллера (0 — самый старый вопрос), а лента
        // перевёрнута и сшита в шаги: строку k модели отдаёт feed по её
        // номеру (одна запись — одна строка, кроме пачки вызовов: они одной
        // строкой-лестницей). Contain, а не Beginning: в BottomToTop
        // Beginning прижимает строку к низу окна, и прочитанное сверху
        // оставалось за кадром.
        const target = feed.rowOfSourceRow(row)
        if (target >= 0)
            log.positionViewAtIndex(target, ListView.Contain)
    }

    function stepSearch(delta) {
        if (searchHits.length === 0)
            return;
        searchIndex = (searchIndex + delta + searchHits.length) % searchHits.length;
        revealSearchHit();
    }

    // Переход к строке ленты снаружи — поиск по разговорам открыл найденное:
    // та же прокрутка, что у поиска по переписке, только без подсветки.
    // Не путать с log.freshRow — это разные вещи: здесь переход к строке,
    // там — какая строка только что въехала.
    function revealSearchRow(row) {
        const target = feed.rowOfSourceRow(row)
        if (target < 0)
            return
        log.autoScroll = false
        log.positionViewAtIndex(target, ListView.Contain)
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
        const pos = composerInput.cursorPosition;
        const head = composerInput.text.substring(0, pos);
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
        if (!token || !composerInput.inputActiveFocus) {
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
        if (!token || token.trigger !== "@" || !composerInput.inputActiveFocus) {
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
        composerInput.text = composerInput.text.substring(0, token.start) + insert
                + composerInput.text.substring(token.end);
        composerInput.cursorPosition = token.start + insert.length;
        suggestOpen = false;
        composerInput.focusInput();
    }

    function submit() {
        const text = composerInput.text.trim();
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
        // Прошлую подсказку снимаем ДО отправки: первый шаг хода считается
        // тут же, внутри sendRequest, и может сказать своё («бюджет ответа
        // урезан по окну модели») — раньше эта строка его же и стирала.
        composerNotice = "";
        ChatController.sendRequest(payload);
        panel.editRow = -1;

        composerInput.text = "";
        attachments = [];
        mentions = [];
        pinnedSelection = null;
        suggestOpen = false;
        imagePreview.close();
        // Композер клавиатуру не держит: гасим фокус поля, а Main.qml отдаёт
        // его редактору — дальше работают горячие клавиши, без лишнего клика.
        composerInput.inputFocus = false;
        panel.submitted();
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

    // Кромка композера с бегущим бликом: прозрачный → акцент → прозрачный.
    // progress — доля пройденной кромки; вне [0..1] блик целиком за краем
    // (и срезан clip), поэтому кромки сменяют друг друга без вспышек.
    component GlintEdge: Item {
        id: edge

        // 0..1 — где блик на этой кромке.
        property real progress: 0
        // Горизонтальная кромка бежит по x, вертикальная — по y.
        property bool horizontal: true
        // Обратный ход: снизу вверх и справа налево — чтобы обход шёл
        // по кругу, а не возвращался углом.
        property bool reverse: false

        readonly property real edgeLength: edge.horizontal ? edge.width : edge.height
        readonly property real glintLength: Math.max(36, edge.edgeLength * 0.32)
        // Длина пути: блик входит из-за угла и уходит за противоположный.
        readonly property real span: edge.edgeLength + edge.glintLength
        readonly property real travel: {
            const u = edge.reverse ? 1 - edge.progress : edge.progress;
            return u * edge.span - edge.glintLength;
        }

        clip: true

        Rectangle {
            width: edge.horizontal ? edge.glintLength : edge.width
            height: edge.horizontal ? edge.height : edge.glintLength
            x: edge.horizontal ? edge.travel : 0
            y: edge.horizontal ? 0 : edge.travel
            gradient: Gradient {
                orientation: edge.horizontal ? Gradient.Horizontal
                                            : Gradient.Vertical
                GradientStop { position: 0.0; color: "transparent" }
                GradientStop { position: 0.5; color: Theme.accent }
                GradientStop { position: 1.0; color: "transparent" }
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
    // Ctrl+V остаётся за полем, он вставляет текст. В других панелях то же
    // сочетание значит «вставить без форматирования», поэтому хоткей живёт
    // только пока фокус в поле чата.
    Shortcut {
        sequences: ["Ctrl+Shift+V"]
        enabled: panel.visible && composerInput.inputActiveFocus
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

    // Превью вложения: сам диалог живёт в панели, а строка ленты — в своём
    // файле и до её id не достаёт.
    function previewImage(url) {
        imagePreview.source = url;
        imagePreview.open();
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
                    // Минимум — чтобы поле не сжалось до щепки, когда в полоске
                    // появился счётчик («не найдено», 56 px): без него строка
                    // отбирала у поля всё, и набранный запрос был не виден
                    // (поле 10 px в полоске 326 px).
                    Layout.minimumWidth: 120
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

                // Стрелки и крестик — по значку: у AppButton ширина по
                // умолчанию 76 px (под слово), и три такие кнопки съедали
                // полоску целиком (228 px из 326) вместе со счётчиком.
                AppButton {
                    objectName: "chatSearchPrev"
                    text: "↑"
                    implicitWidth: 22
                    implicitHeight: 22
                    leftPadding: 0
                    rightPadding: 0
                    enabled: panel.searchHits.length > 0
                    onClicked: panel.stepSearch(-1)
                }

                AppButton {
                    objectName: "chatSearchNext"
                    text: "↓"
                    implicitWidth: 22
                    implicitHeight: 22
                    leftPadding: 0
                    rightPadding: 0
                    enabled: panel.searchHits.length > 0
                    onClicked: panel.stepSearch(1)
                }

                AppButton {
                    objectName: "chatSearchClose"
                    text: "×"
                    implicitWidth: 22
                    implicitHeight: 22
                    leftPadding: 0
                    rightPadding: 0
                    onClicked: panel.closeSearch()
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            // Лента снизу вверх: строки контроллера перевёрнуты (ChatFeedModel),
            // потому что BottomToTop кладёт строку 0 к нижней кромке.
            ChatFeedModel {
                id: feed
                source: ChatController
            }

            ListView {
                id: log
                objectName: "chatLog"
                anchors.fill: parent
                clip: true
                // Низ чата — начало ленты: свежая запись лежит нулевой строкой
                // у нижней кромки. Поэтому и прилипание, и «к новым» ходят в
                // Beginning, а не в End (проверено на живом ListView: в
                // BottomToTop positionViewAtEnd уводит к самому старому).
                verticalLayoutDirection: ListView.BottomToTop
                // Панель чата для делегатов: у строки ленты свой файл, а id
                // панели в чужую область видимости не переезжает.
                property var host: panel
                // Поля от краёв панели: без них текст липнет к рамке островка.
                // Одно число на обе стороны (Theme.chatPadding, 6): правый край
                // карточек на той же линии, что и левый. Полоса прокрутки
                // живёт внутри этого же поля — своя, узкая (см. ниже).
                anchors.leftMargin: Theme.chatPadding
                anchors.rightMargin: Theme.chatPadding
                anchors.topMargin: 4
                // Плотность меняет ритм ленты и сами делегаты. База — 12 px:
                // 16 между репликами добавляет topGap делегата.
                // Сам ListView промежутка не держит: свёрнутая в «Плотной»
                // строка имеет нулевую высоту, а spacing он отсчитывал бы и
                // вокруг неё — между видимыми карточками вышел бы двойной зазор.
                // Поэтому шаг ленты — в строке (см. rowSpacing и FeedRow).
                spacing: 0
                readonly property real rowSpacing: panel.density === "compact" ? 8
                                                                               : Theme.chatSpacing
                // reuseItems: шаг агента дописывает сообщения пачками, и без
                // переиспользования каждый шаг создавал и убивал все делегаты
                // ленты. Состояние разворотов из-за этого живёт в модели.
                reuseItems: true
                cacheBuffer: 2000
                boundsBehavior: Flickable.StopAtBounds
                model: feed
                onCountChanged: {
                    requestStick()
                    // Свежая строка — нулевая: лента перевёрнута, последняя
                    // запись лежит у нижней кромки. Её делегат въезжает снизу
                    // (см. reveal в FeedRow). reuseItems переиспользует
                    // делегаты, поэтому «новизна» — это индекс, а не создание
                    // элемента. Только на прибавление: при удалении строк
                    // (ответ на вопрос агента срезает хвост ленты) вспыхивала
                    // бы нулевая строка, которая никуда не приезжала.
                    if (count > lastCount)
                        freshRow = 0
                    if (count !== lastCount)
                        revealTimer.restart()
                    lastCount = count
                }
                // Сколько строк было на прошлом изменении: по разнице видно,
                // вставка это или удаление.
                property int lastCount: 0
                // Строка, которая ещё считается свежей. Гаснет по таймеру:
                // делегат, отданный этому индексу при прокрутке через
                // полсекунды, уже не должен вспыхивать заново.
                property int freshRow: -1
                Timer {
                    id: revealTimer
                    interval: 220
                    onTriggered: log.freshRow = -1
                }
                // Полоса внутри правого поля ленты: наведение во всю его ширину
                // (6), бегунок тоже 6 — без внутренних отступов, иначе он
                // вылезал бы на карточки и на шеврон раскрытия.
                ScrollBar.vertical: AppScrollBar {
                    implicitWidth: Theme.chatPadding
                    padding: 0
                }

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
                        // Низ чата в BottomToTop — это начало ленты: свежая
                        // запись лежит нулевой строкой у нижней кромки.
                        log.positionViewAtBeginning()
                        // Высота делегатов доезжает поэтапно (шрифты, развороты,
                        // подсветка) — догоняем низ вторым проходом, но только если
                        // первый не довёл: без этой проверки крутилась бы карусель.
                        Qt.callLater(function() {
                            if (log.autoScroll && !log.atYEnd)
                                log.positionViewAtBeginning()
                        })
                    }
                }

                // Позиция чтения. В BottomToTop новая запись приезжает снизу и
                // поднимает весь контент над собой: пока лента отлипла (человек
                // читает историю), каждая запись агента уводила бы читаемую
                // строку вверх. Поэтому якорем держим строку у верхней кромки —
                // её место в окне должно остаться прежним.
                property int readAnchorRow: -1
                // Номер записи у контроллера (роль sourceRow). Он не едет при
                // вставке свежей карточки, а номер строки ленты — едет: лента
                // перевёрнута, и каждая новая строка нулевая. По сдвинутому
                // номеру якорь цеплялся за соседнюю запись, и читаемая строка
                // уезжала вверх на высоту новой карточки.
                property int readAnchorSource: -1
                property real readAnchorY: 0

                function captureReadAnchor() {
                    // По самой кромке (y=1) indexAt часто угождает в зазор
                    // между строками (spacing) и отдаёт -1 — якорь тогда мёртв,
                    // и новая запись уводит читаемую строку. Спускаемся, пока
                    // не найдём настоящую строку.
                    // indexAt живёт в координатах контента, а в BottomToTop
                    // contentY отрицателен: верх окна — это contentY.
                    let row = -1
                    let y = contentY + 1
                    const bottom = contentY + 40
                    while (row < 0 && y < bottom) {
                        row = indexAt(Math.round(width / 2), y)
                        y += 3
                    }
                    const item = row >= 0 ? itemAtIndex(row) : null
                    // Делегата ещё нет (ленивая материализация) — прежний якорь
                    // честнее выдуманного.
                    if (!item)
                        return
                    readAnchorRow = row
                    readAnchorSource = item.sourceRow
                    readAnchorY = item.y - contentY
                }

                function restoreReadAnchor() {
                    if (autoScroll || readAnchorSource < 0)
                        return
                    // Строку ищем по номеру записи; прежний номер — запасной
                    // путь: у пачки вызовов sourceRow — самая свежая её
                    // строка, и с прибавлением вызова он меняется.
                    let row = feed.rowOfSourceRow(readAnchorSource)
                    if (row < 0)
                        row = readAnchorRow
                    const item = row >= 0 ? itemAtIndex(row) : null
                    if (!item)
                        return
                    // Якорь не должен уводить ленту ниже свежей строки: в
                    // BottomToTop рост контента прибавляет contentY, и без упора
                    // лента уезжала за низ (contentY положительный, atYEnd при
                    // этом уже взведён — лента застревала не на месте).
                    const newest = itemAtIndex(0)
                    const limit = newest ? newest.y + newest.height - height : 1e9
                    const want = Math.min(item.y - readAnchorY, limit)
                    if (Math.abs(want - contentY) > 0.5)
                        contentY = want
                }

                onContentHeightChanged: {
                    requestStick()
                    restoreReadAnchor()
                    // Позиции делегатов доезжают после раскладки — второй проход.
                    Qt.callLater(restoreReadAnchor)
                }

                // Отлипание считаем по самой ленте, а не по таймеру «тишины».
                // Пока идёт шаг агента, записи прибывают каждые 100–200 мс: прилипание
                // срабатывает постоянно, сторож простоя не успевал взвестись, и колесо
                // откатывалось назад — историю во время действий было не прочесть.
                // Прилипание двигает ленту только к низу, поэтому уменьшение contentY —
                // всегда действие пользователя (колесо или перетаскивание). Уменьшение
                // у самого низа не считается: так подтягивается лента, когда карточка
                // над окном свернулась и контент стал ниже.
                onContentYChanged: {
                    // Якорь обновляем на каждом движении ленты, а не только в миг
                    // отлипания: иначе после первого же колеса читатель уходил
                    // выше, а якорь оставался на прежней строке — и первая же
                    // запись агента швыряла ленту назад к ней. Своя же правка
                    // contentY (restoreReadAnchor) даёт тот же самый якорь, так
                    // что лишнего круга нет.
                    captureReadAnchor()
                    if (contentY < lastContentY - 1 && !atYEnd)
                        autoScroll = false
                    lastContentY = contentY
                }

                // Вернулся к низу — снова следим за новыми записями.
                // Через callLater: от autoScroll зависит высота распорки
                // (header), она меняет contentHeight, а тот — atYEnd.
                // Прямое присваивание пересчитало бы привязку высоты посреди
                // её же оценки, и QML ловит это как binding loop.
                function reattach() {
                    if (log.atYEnd)
                        log.autoScroll = true
                }
                onAtYEndChanged: if (atYEnd) Qt.callLater(reattach)

                // Вопрос агента — пауза хода: прокручиваем к карточке даже
                // если пользователь листал ленту. Иначе карточка появляется
                // вне вида, а подсказка в композере одна — отвечать не на что.
                Connections {
                    target: ChatController
                    function onPromptPendingChanged() {
                        if (!ChatController.promptPending)
                            return;
                        log.autoScroll = true;
                        log.positionViewAtBeginning();
                        // Высота карточки доезжает после вёрстки — догоняем.
                        Qt.callLater(function() {
                            log.positionViewAtBeginning();
                        });
                    }
                }

                // Воздух — в начале ленты (в BottomToTop это низ). Он нужен
                // только под плавающей кнопкой «к новым» (28 + отступ 6): пока
                // лента прилипла к низу, полосы нет — последняя строка лежит
                // вплотную к композеру. Сама кнопка лежит поверх ленты:
                // распорка уезжает вместе с контентом и видна только у самого низа.
                header: Item {
                    width: log.width
                }

                // Вид записи выбирает DelegateChooser (роль kind): у каждого
                // вида свой файл, а оболочка у всех общая — FeedRow. Раньше
                // это был один делегат с ветками по kind внутри: он разросся
                // до восьмисот строк, и каждая строка строила в себе всё, что
                // нужно хоть какому-то виду (карточку вызова, карточку
                // вопроса, карточку размышлений).
                delegate: DelegateChooser {
                    role: "kind"

                    DelegateChoice { roleValue: "user"; FeedUserRow { } }
                    DelegateChoice { roleValue: "assistant"; FeedAnswerRow { } }
                    // Вызовы инструмента идут не по строке на вызов, а шагами:
                    // подряд идущие вызовы — одна строка-«лестница» (FeedStepRow).
                    DelegateChoice { roleValue: "tool"; FeedStepRow { } }
                    // Размышления шага — тоже ступень лестницы: одна строка
                    // ленты на шаг, внутри — карточка мыслей и карточки вызовов.
                    DelegateChoice { roleValue: "thinking"; FeedStepRow { } }
                    DelegateChoice { roleValue: "prompt"; FeedPromptRow { } }
                    DelegateChoice { roleValue: "usage"; FeedUsageRow { } }
                    DelegateChoice { roleValue: "notice"; FeedNoticeRow { } }
                    DelegateChoice { roleValue: "error"; FeedErrorRow { } }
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
                // Появление и уход — проявлением, а не рывком: плашка
                // всплывает над лентой и так же тихо растворяется, когда
                // лента вернулась к низу. visible привязан к opacity, чтобы
                // погасшая плашка не ловила клики и не мешала колесу.
                visible: opacity > 0
                opacity: (!log.autoScroll && log.count > 0) ? 1 : 0
                scale: 0.9 + 0.1 * opacity
                Behavior on opacity {
                    NumberAnimation { duration: 140; easing.type: Easing.OutCubic }
                }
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
                        // Низ чата в BottomToTop — начало ленты, а не конец.
                        log.positionViewAtBeginning()
                        Qt.callLater(function() {
                            if (log.autoScroll)
                                log.positionViewAtBeginning()
                        })
                    }
                }
            }

            // Пустая переписка: чем полезна панель и чем она подключена.
            Column {
                anchors.centerIn: parent
                width: parent.width - 32
                spacing: 10
                visible: log.count === 0

                // Тихий знак над подсказкой: пустая панель не выглядит
                // сломанной, а подсказка — повисшей в пустоте.
                Label {
                    width: parent.width
                    text: "✦"
                    color: Theme.accent
                    opacity: 0.55
                    font.pixelSize: 18
                    horizontalAlignment: Text.AlignHCenter
                }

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
                          : "Ключ не задан — откройте Настройки → AI (Ctrl+,)"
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
            // Лента не наезжает на композер: между последней репликой и
            // карточкой ввода — полная полоса spacing плюс этот отступ.
            Layout.topMargin: 6
            Layout.preferredHeight: composerColumn.implicitHeight + 16
            radius: Theme.popupRadius
            // Фон — как у окна, а не попап-ступень: карточка не «выступает»
            // светлым пятном на панели чата.
            color: Theme.background
            // Обводка как у Island: 1 px по Theme.border. Акцент поверх неё
            // живёт отдельным слоем ниже — он дышит, пока идёт ход.
            border.width: 1
            border.color: Theme.border

            // Ход идёт: по всему периметру карточки бежит блик, а обводка
            // мягко пульсирует акцентом — замена строке «Думает…», которая
            // раньше висела в ленте и занимала место над композером.
            // Обе анимации спят, когда ход стоит: кадров в покое нет.
            Item {
                id: composerShimmer
                objectName: "composerShimmer"
                anchors.fill: parent
                visible: ChatController.busy

                // Периметр обходится одним тактом: 0 — верх, 0.25 — право,
                // 0.5 — низ, 0.75 — лево. Кромки читают свою долю такта,
                // поэтому блик на стыках углов не мигает и не разворачивается.
                property real phase: 0
                readonly property real tick: composerShimmer.phase * 4
                NumberAnimation on phase {
                    running: composerShimmer.visible
                    loops: Animation.Infinite
                    from: 0
                    to: 1
                    duration: 2400
                    easing.type: Easing.Linear
                }

                // «Дыхание» обводки: акцентный слой ровно по 1 px Theme.border.
                Rectangle {
                    objectName: "composerPulse"
                    anchors.fill: parent
                    radius: composerCard.radius
                    color: "transparent"
                    border.width: 1
                    border.color: Theme.accent
                    opacity: 0.35

                    SequentialAnimation on opacity {
                        running: composerShimmer.visible
                        loops: Animation.Infinite
                        NumberAnimation {
                            from: 0.35
                            to: 1.0
                            duration: 800
                            easing.type: Easing.InOutQuad
                        }
                        NumberAnimation {
                            from: 1.0
                            to: 0.35
                            duration: 800
                            easing.type: Easing.InOutQuad
                        }
                    }
                }

                GlintEdge {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.leftMargin: composerCard.radius
                    anchors.rightMargin: composerCard.radius
                    height: 1
                    progress: composerShimmer.tick
                }
                GlintEdge {
                    horizontal: false
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.topMargin: composerCard.radius
                    anchors.bottomMargin: composerCard.radius
                    width: 1
                    progress: composerShimmer.tick - 1
                }
                GlintEdge {
                    reverse: true
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.leftMargin: composerCard.radius
                    anchors.rightMargin: composerCard.radius
                    height: 1
                    progress: composerShimmer.tick - 2
                }
                GlintEdge {
                    horizontal: false
                    reverse: true
                    anchors.left: parent.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.topMargin: composerCard.radius
                    anchors.bottomMargin: composerCard.radius
                    width: 1
                    progress: composerShimmer.tick - 3
                }
            }

            // Тень: тёмный ореол на 2 px шире карточки. Отдельный слой, а не
            // MultiEffect: тот держит сцену в FBO на каждый кадр.
            Rectangle {
                z: -1
                anchors.fill: parent
                anchors.margins: -2
                anchors.topMargin: 0
                radius: composerCard.radius + 2
                color: Theme.shadow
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
                        objectName: "chatResumeHint"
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

                // Точка стопа (TASKS.md, волна 3): ход остановлен после правок,
                // и строки этих правок запомнены в момент «стоп». Новый вопрос
                // ниже по ленте отметку снимает, а откат возвращает всё, что
                // успел сделать остановленный ход.
                RowLayout {
                    objectName: "chatStopBanner"
                    Layout.fillWidth: true
                    spacing: 6
                    visible: ChatController.stopMarkAvailable

                    Label {
                        Layout.fillWidth: true
                        text: ChatController.stopMarkHint
                        color: Theme.warning
                        font.family: Theme.uiFont
                        font.pixelSize: 11
                        elide: Text.ElideRight
                    }

                    AppButton {
                        objectName: "chatRevertToStop"
                        text: qsTr("Вернуть к точке стопа")
                        implicitHeight: 22
                        onClicked: ChatController.revertToStopMark()
                    }

                    AppButton {
                        objectName: "chatDropStopMark"
                        text: qsTr("Оставить")
                        implicitHeight: 22
                        danger: true
                        onClicked: ChatController.dismissStopMark()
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

                // Поле ввода — отдельный компонент (ComposerInput): оно само
                // разбирает Enter, стрелки подсказок и вставку файла из буфера.
                // Текст и каретка — alias: панель пишет их в подстановке
                // вопроса и в правке, а читает в поиске токена «/…»/«@…».
                ComposerInput {
                    id: composerInput
                    Layout.fillWidth: true
                    suggestOpen: panel.suggestOpen
                    suggestItems: panel.suggestItems
                    suggestIndex: panel.suggestIndex
                    // Свойство буфера с сигналом, а не вызов classify(): привязка
                    // без сигнала вычислялась один раз при создании панели, и
                    // скриншот, скопированный позже, Ctrl+V не ловил.
                    clipboardHasAttachment: ClipboardHelper.hasAttachment
                    onSubmitted: panel.submit()
                    onSuggestionApplied: function (index) { panel.applySuggestion(index) }
                    onSuggestionMoved: function (delta) {
                        panel.suggestIndex = Math.min(Math.max(panel.suggestIndex + delta, 0),
                                                      panel.suggestItems.length - 1);
                    }
                    onSuggestionsDismissed: panel.suggestOpen = false
                    onAttachFromClipboardRequested: panel.attachFromClipboard()
                    onSuggestionsRefreshRequested: panel.refreshSuggestions()
                }

                // Разовая подсказка композера и предупреждение о настройках.
                // Отдельной строкой: полосу с пилюлями и отправкой не сдвигает.
                // Переносится, а не обрезается: заметка о настройках бывает в две
                // строки («сохранено в …» и «ключ и вопросы идут по открытому http»),
                // и с ElideRight вторая строка обрывалась на середине — совета
                // «нужен https» было не видно никогда.
                Label {
                    objectName: "composerHint"
                    Layout.fillWidth: true
                    visible: text.length > 0
                    text: panel.composerHint
                    wrapMode: Text.Wrap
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
                        opacity: ChatController.busy || composerInput.text.trim().length > 0 ? 1 : 0.55

                        Label {
                            anchors.centerIn: parent
                            text: ChatController.busy ? "■" : "↑"
                            color: Theme.textHover
                            font.pixelSize: ChatController.busy ? 8 : 13
                            font.variableAxes: Theme.boldAxes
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
            // у поля. Enter/Tab или клик — выбрать, Esc — закрыть. Сам список —
            // в ComposerSuggest: он не знает ни поля, ни панели, а выбор
            // возвращает сигналом.
            ComposerSuggest {
                id: suggestPopup
                open: panel.suggestOpen
                items: panel.suggestItems
                currentIndex: panel.suggestIndex
                // По ширине поля: внутренний отступ карточки — 8 px.
                x: 8
                y: -height - 6
                width: composerCard.width - 16
                onPicked: function (index) { panel.applySuggestion(index) }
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
