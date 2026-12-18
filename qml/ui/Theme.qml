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

    // ── тени и затемнение ──────────────────────────
    // Тень под карточкой (композер, карточка вопроса) и затемнение окна под
    // модальным диалогом — вместо литералов по месту.
    readonly property color shadow: "#33000000"
    readonly property color scrim: "#66000000"

    // ── markdown в чате ────────────────────────────
    // Подложка блока кода в ответе модели. Тон инлайн-кода живёт в
    // src/ai/Markdown.cpp: html собирается до QML, там же продублирован #333338.
    readonly property color codeBlockBackground: "#1b1b1d"

    // ── лента чата ─────────────────────────────────
    // Гибридная вёрстка: пузырь только у реплики пользователя, ответ агента —
    // плоское полотно во всю ширину. Размеры — из спецификации ленты:
    // радиус пузыря 6 и одинаков со всех сторон (крупные углы 18 и поджатый
    // «хвост» 6 отменены: сторона реплики и так видна по выравниванию),
    // текст 13 px, интерлиньяж 1.0; служебные подписи — как строка хода
    // в статусбаре.
    readonly property int chatBubbleRadius: 6
    readonly property int chatCardRadius: 8
    // Свой пузырь — ровный серый ступенью выше полотна: он один в ленте, и
    // заливка сразу отделяет вопрос от ответа. Акцент с пузыря снят — синее
    // пятно перетягивало глаз с текста ответа, а вопрос и так узнаётся по
    // стороне и «хвосту». Текст в пузыре белый (см. MessageBody.own).
    readonly property color chatBubble: "#3a3a3f"
    readonly property color chatCard: "#232326"
    // Заливка карточки ошибки: красный настолько тусклый, чтобы не резать глаз.
    readonly property color chatErrorFill: "#2a1719"
    // Основной текст ленты: 12 px — плотная лента (по решению владельца
    // кегль уменьшен с 13). Служебные подписи — как строка хода в статусбаре
    // (fontSize - 2): мельче 12 px моно-подписи уже не читаются.
    readonly property int chatFontSize: 12
    readonly property int chatSecondaryFontSize: fontSize - 2
    readonly property int chatMetaFontSize: fontSize - 2
    // Интерлиньяж 1.0: воздух между строками решено убрать — плотная
    // лента важнее (раньше было 1.5).
    readonly property real chatLineHeight: 1.0
    // Воздух между блоками ответа (абзац → абзац → код): отдельный от
    // межстрочного, иначе код слипается с текстом.
    readonly property int chatParagraphGap: 10
    // Ритм ленты: расстояние между репликами и поля от краёв панели.
    readonly property int chatSpacing: 8
    // Поля ленты слева и справа — одно число и одно на обе стороны: раньше
    // справа к нему добавлялось место под полосу прокрутки (+6), и правый
    // край карточек стоял дальше левого. Теперь полоса живёт внутри этого же
    // поля (узкая, во всю его ширину), см. ChatPanel.log.
    readonly property int chatPadding: 6
    // Поля внутри карточек ленты: шапка инструмента, размышления, блок кода.
    // 4 — компактная шапка вызова: карточка держит строку, а не рамку.
    // Значение одно на все карточки: иначе шапка инструмента (было 10) и её
    // тело (было 6) стояли на разных левых линиях.
    readonly property int chatCardPadding: 4
    // У карточек ленты обводки нет: форму держат заливка и радиусы, а
    // «живость» — подложка наведения. Кромка осталась только у полей ввода
    // (Theme.border) и у листов-окон.
    // Подложка шапки карточки на наведении: карточка вызова щёлкает по всей
    // площади, и до клика видно, что она живая.
    readonly property color chatCardHover: "#2a2a2e"
    // Черта у служебных строк (цена шага): тише кромки карточки, чтобы строка
    // читалась как пауза между репликами, а не как ещё одна карточка.
    readonly property color chatDivider: "#2f2f33"
    // Пилюля в строке действий под ответом: тише контролов панели, на
    // наведении заливается этой ступенью.
    readonly property color chatActionFill: Qt.rgba(1, 1, 1, 0.06)

    // ── лента: пульт агента ───────────────────────────────────────
    // Шина исхода у карточки вызова и блока кода: тонкий волосок слева,
    // цвет которого несёт сам исход (см. toolCardRail в ToolCallCard).
    readonly property int chatRailWidth: 2
    // Левый отступ текста карточки вызова: шина занимает x = 1…3, поэтому
    // поле карточки (4) оставляло тексту 1 px до неё — буквы липли к полосе.
    // 12 = 4 поля + 8 зазора после шины; одно число на шапку и на дифф.
    readonly property int chatCardTextIndent: chatCardPadding + 8
    // Точка-светодиод статуса вызова: работает / готово / сбой.
    readonly property color chatLedRun: accent
    readonly property color chatLedOk: "#30d158"
    readonly property color chatLedFail: "#ff453a"
    // Чипы мета-строки (время шага, имя инструмента, итог правки):
    // полупрозрачная подложка без кромки — читается на любом фоне ленты.
    readonly property color chatChipFill: Qt.rgba(1, 1, 1, 0.05)
    readonly property int chatChipRadius: 9
    // Полоса языка у блока кода и шапки карточки.
    readonly property color chatCodeRail: Qt.rgba(0.04, 0.52, 1, 0.45)
    // Разрядка служебных подписей: моно-шрифт с letterSpacing читается как
    // показание прибора, а не как обычный текст.
    readonly property real chatMetaLetterSpacing: 0.4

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