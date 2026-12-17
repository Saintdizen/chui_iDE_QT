pragma Singleton
import QtQuick

// Палитра перенесена из example/src/renderer/styles/theme.css (Dark+).
// Ключи названы по ролям палитры, а старые имена (background/panel/…)
// сохранены как ссылки — компоненты писать не пришлось.
QtObject {
    // ── поверхности ───────────────────────────────────────────────────────
    // Фон окна светлее островов: виден в зазорах и скруглённых углах.
    readonly property color surfaceWindow: "#252526"
    readonly property color surfaceContent: "#1e1e1e"
    readonly property color surfacePopup: "#2d2d30"
    readonly property color tabActiveBackground: "#2d2d30"

    // Старые имена — теперь ссылки на ступени палитры.
    readonly property color background: surfaceWindow
    readonly property color panel: surfaceContent
    // Заголовок островка: палитра даёт островам один тон; шапка — попап-ступень.
    readonly property color panelAlt: surfacePopup
    // Фон островка (редактор, проводник).
    readonly property color islandBg: surfaceContent
    readonly property color surface: surfaceWindow
    readonly property color popup: surfacePopup

    // ── линии ─────────────────────────
    readonly property color border: "#38383c"
    readonly property color borderHover: "#48484c"
    readonly property color separator: "#38383c"
    // Направляющие отступов в редакторе: тише рамки, чтобы не спорить с кодом —
    // видно, где кончается блок, и не мешает читать.
    readonly property color indentGuide: "#2f2f34"

    // ── текст: ступени идут по плотности ──────────────
    readonly property color text: "#d4d4d4"
    readonly property color textSecondary: Qt.rgba(1, 1, 1, 0.74)
    readonly property color textTertiary: Qt.rgba(1, 1, 1, 0.58)
    readonly property color textDisabled: Qt.rgba(1, 1, 1, 0.55)
    readonly property color placeholderText: textTertiary
    readonly property color textHover: "#ffffff"
    readonly property color textError: "#ff7067"
    readonly property color textDim: textTertiary

    // ── акценты ───────────────────────────────────
    // Синий — «включено», кольцо фокуса, главное действие.
    readonly property color accent: "#0a84ff"
    readonly property color accentFill: "#0a6edc"
    readonly property color dangerFill: "#d93025"
    readonly property color red: "#ff4245"
    readonly property color yellow: "#ffd600"
    readonly property color green: "#30d158"
    readonly property color purple: "#db34f2"
    readonly property color link: "#0098ff"
    readonly property color accentText: textHover
    readonly property color focusRing: accent

    // Выделение строки/пункта/текста — тёмная ступень того же синего.
    readonly property color selection: "#264f78"
    // Наведение на строку списка: та же ступень, что у вкладки под курсором.
    readonly property color hover: "#252526"
    // Строка, на которой стоит отладчик.
    readonly property color debugLine: "#183248"
    readonly property color highlight: "#3d3a17"
    // Фон участков правки агента в редакторе (EditReviewModel): тона added /
    // deleted, сильно погашенные (альфа 40/255) — фон не спорит с буквами,
    // а помечает строку. Значения — те же, что были в C++.
    readonly property color reviewAdded: Qt.rgba(48 / 255, 209 / 255, 88 / 255, 40 / 255)
    readonly property color reviewRemoved: Qt.rgba(255 / 255, 66 / 255, 69 / 255, 40 / 255)

    // ── состояния ─────────────────────────────────
    readonly property color modified: yellow // git: изменён
    readonly property color added: green
    readonly property color deleted: "#ff5b5e"
    readonly property color renamed: "#00d2e0"
    readonly property color conflicted: "#ff9230"
    readonly property color error: "#e5484d"
    readonly property color warning: "#d29922"
    readonly property color info: "#5c9bd6"
    readonly property color runAccent: "#7fd18b"

    // ── заливки контролов и полоса прокрутки ────────
    readonly property color control: Qt.rgba(120 / 255, 120 / 255, 128 / 255, 0.32)
    readonly property color controlHover: "#545459"
    readonly property color controlDisabled: "#38383b"
    readonly property color scrollbarThumb: "#4a4a4d"
    readonly property color scrollbarThumbHover: "#6a6a6e"

    // ── markdown в чате ────────────────────────────
    // Подложка блока кода в ответе модели. Тон инлайн-кода живёт в
    // src/ai/Markdown.cpp: html собирается до QML, там же продублирован #333338.
    readonly property color codeBlockBackground: "#1b1b1d"

    // ── лента чата ─────────────────────────────────
    // Гибридная вёрстка: пузырь только у реплики пользователя, ответ агента —
    // плоское полотно во всю ширину. Размеры — из спецификации ленты:
    // радиус пузыря 18 (угол со стороны ленты поджат до 6), текст 12 px,
    // интерлиньяж 1.0 (плотная лента); служебные подписи — как текст
    // статусбара (fontSize - 2).
    readonly property int chatBubbleRadius: 18
    readonly property int chatBubbleTailRadius: 6
    readonly property int chatCardRadius: 8
    readonly property color chatBubble: "#171717"
    // Подложка сворачиваемых панелей (размышления, карточка инструмента).
    readonly property color chatCard: "#232326"
    // Заливка карточки ошибки: красный настолько тусклый, чтобы не резать глаз.
    readonly property color chatErrorFill: "#2a1719"
    // Основной текст ленты и всё остальное: подписи, шапки карточек,
    // мета — того же размера, что строка хода в статусбаре (fontSize - 2).
    readonly property int chatFontSize: 12
    readonly property int chatSecondaryFontSize: fontSize - 2
    readonly property int chatMetaFontSize: fontSize - 2
    // Плотная лента: множитель высоты строки чата. 1.0 — строка без
    // добавки между строками абзаца (ход сообщения занимает меньше места).
    readonly property real chatLineHeight: 1.0
    // Ритм ленты: расстояние между репликами и поля от краёв панели.
    readonly property int chatSpacing: 8
    // Поля ленты: 8 — как внутренние поля композера, чтобы карточки и текст
    // стояли с ним на одной линии. Место под полосу прокрутки добавляет сама
    // лента (ChatPanel.log), а не это поле: иначе правый край карточек уезжает.
    readonly property int chatPadding: 8
    // Поля внутри карточек ленты: шапка инструмента, размышления, блок кода.
    // 4 — компактная шапка вызова: карточка держит строку, а не рамку.
    // Значение одно на все карточки: иначе шапка инструмента (было 10) и её
    // тело (было 6) стояли на разных левых линиях.
    readonly property int chatCardPadding: 4

    // ── лента: кромки и блики ─────────────────────────────────────
    // Пузырь ступенью темнее полотна ленты (#171717 против #1e1e1e):
    // без светлой кромки его край пропадает на тёмном экране. Это не рамка,
    // а блик — та же альфа, что у подсказок.
    readonly property color chatBubbleBorder: Qt.rgba(1, 1, 1, 0.07)
    // Верх пузыря на ступень светлее низа: мягкий градиент даёт объём без
    // тени и не спорит с плотным текстом вопроса.
    readonly property color chatBubbleTop: "#1f1f22"
    // Кромка карточек ленты (вызов инструмента, вопрос, ошибка): подложка
    // #232326 на полотне #1e1e1e почти сливается, и карточку держит кромка.
    readonly property color chatCardBorder: Qt.rgba(1, 1, 1, 0.05)
    // Шапка карточки на наведении: карточка вызова инструмента щёлкает по
    // всей площади, и до клика видно, что она живая.
    readonly property color chatCardHover: "#2a2a2e"
    // Черта у служебных строк (цена шага): тише кромки карточки, чтобы строка
    // читалась как пауза между репликами, а не как ещё одна карточка.
    readonly property color chatDivider: "#2f2f33"
    // Пилюля в строке действий под ответом: тише контролов панели, на
    // наведении заливается этой ступенью.
    readonly property color chatActionFill: Qt.rgba(1, 1, 1, 0.06)

    // ── скругления ────────────────────────────────────────────────
    // Лестница по крупности: чип внутри контрола → контрол → чип ленты
    // и таб → поповер и диалог → островок → окно. Круглые маркеры (точка
    // тяжести 6×6, крестик 14×14) считают радиус от своей высоты и в
    // лестницу не входят: у них это геометрия, а не ступень.
    // 3 — вложенный чип: подсказка в коде, плашка внутри строки списка.
    readonly property int radiusSmall: 3
    // 4 — обычный контрол: кнопка, пункт меню, поле ввода.
    readonly property int radius: 4
    // 6 — чип ленты, таб и панелька поиска: выше контрола, ниже поповера.
    readonly property int radiusLarge: 6
    // 8 — поповер и диалог: карточка поверх окна, своя рамка.
    readonly property int popupRadius: 8
    // Скругление островков крупнее обычных контролов.
    readonly property int islandRadius: 8
    // Скругление самого окна: крупнее островков, чтобы рамка читалась.
    readonly property int windowRadius: 12
    // Толщина обводки окна.
    readonly property int windowBorderWidth: 1
    // Ширина щели между островками и толщина сплиттера.
    readonly property int islandGap: 6
    readonly property int spacing: 8
    readonly property int fontSize: 13
    // Редактор кода: размер шрифта, перенос строк и ширина шага отступа. Это
    // единственные свойства темы, которые не константы: их пишет Main из
    // editor.ini (раздел «Редактор» окна настроек), а читает CodeEditorView.
    // Отдельно от fontSize намеренно — чат и панели не должны менять размер
    // вместе с редактором. Значения по умолчанию — те, что были зашиты в QML.
    property int editorFontSize: fontSize
    property bool editorWrapLines: false
    property int editorIndentWidth: 4
    // Автозакрытие скобок и кавычек — тоже настройка редактора, а не константа.
    // Три значения: "off", "beforeWhitespace", "languageDefined".
    property string editorAutoClosingBrackets: "languageDefined"
    // Backspace между парой убирает обе скобки, выделение оборачивается в пару.
    property bool editorAutoClosingDelete: true
    property bool editorAutoSurround: true
    // Ghost-text (editor.ghostText): подсказка продолжения строки от модели.
    // По умолчанию выключено — текст файла уходит провайдеру.
    property bool editorGhostText: false
    // Высота строки дерева проекта — настройка проводника.
    readonly property int treeRowHeight: 24
    // Высота шапки островка: она же высота полосы табов. Одно значение на
    // редактор и терминал — их шапки не должны расходиться по высоте.
    readonly property int headerHeight: 28
    readonly property real lineHeight: 1.45

    // Семейства embedded-шрифтов (см. qml/assets/fonts.qrc, регистрируются
    // в main.cpp через QFontDatabase::addApplicationFont). Оба файла
    // переменные, ось wght — начертаний в ресурсах нет. Семейства внутри
    // файлов называются "Inter Variable" и "JetBrains Mono" — отсюда имена.
    // Курсива в наборах нет.
    readonly property string uiFont: "Inter Variable"
    readonly property string monoFont: "JetBrains Mono"

    // Вес текста — ось wght, а не font.bold: в ось Qt font.weight не
    // переносит (500 и 400 рисуются одинаково), а с Bold добавляет поверх неё
    // синтетическое утолщение — обводку контура, от которой на 13 px буквы
    // заплывают. Поэтому жирный текст в QML просит ось сам:
    //     font.variableAxes: Theme.boldAxes
    // а условный — выбирает между двумя наборами осей. Значения те же, что у
    // FontRendering::kTextWeight/kBoldWeight в src/app/FontRendering.h.
    readonly property var textAxes: ({ "wght": 450 })
    readonly property var boldAxes: ({ "wght": 700 })
 }