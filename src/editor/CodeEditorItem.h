#pragma once

#include <QFont>
#include <QPointer>
#include <QTextCursor>
#include <QQmlEngine>
#include <QQuickItem>
#include <QVector>

// Режим автозакрытия пар (EditorSettings::AutocloseMode) — тот же, что в
// editor.ini: одно место для трех значений и их имен.
#include "editor/EditorSettings.h"

class QTextDocument;

class CodeDocument;
class QQuickTextDocument;

// CodeEditorItem — QML-обёртка для редактора кода.
//
// Держит общий QTextDocument модели (CodeDocument) и отдаёт его в QML как
// QQuickTextDocument. Само отображение делает TextEdit в CodeEditorItem.qml:
// нативный курсор, IME, выделение и клавиатура — без ручного render() в pixmap.
//
// Почему так: QML TextEdit.textDocument — свойство только для чтения и
// ставится исключительно из C++. Поэтому QML-обёртка передаёт сюда свой
// QQuickTextDocument через attachTextDocument(), а этот item заполняет его
// документом модели.
class CodeEditorItem : public QQuickItem
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(CodeDocument *document READ document WRITE setDocument NOTIFY documentChanged)
    Q_PROPERTY(int lineCount READ lineCount NOTIFY lineCountChanged)
    // Ширина/высота всего текста по документу. QML берёт их для размера
    // TextEdit и прокрутки: считать это из самого TextEdit нельзя — его
    // contentWidth зависит от ширины окна, а не от текста.
    Q_PROPERTY(int contentWidth READ contentWidth NOTIFY contentWidthChanged)
    Q_PROPERTY(int contentHeight READ contentHeight NOTIFY contentHeightChanged)
    // Шаг отступа: им живут Enter, Tab. Ширина в пикселях — отдельным
    // свойством: её считает шрифт редактора, а не QML.
    Q_PROPERTY(int indentWidth READ indentWidth WRITE setIndentWidth NOTIFY indentChanged)
    Q_PROPERTY(qreal indentPixels READ indentPixels NOTIFY indentChanged)
    // Автозакрытие скобок и кавычек (editor.autoClosingBrackets): набранная «(»
    // ставит пару, а каретка встаёт между скобками. Значение — одно из трёх:
    // "off", "beforeWhitespace", "languageDefined".
    Q_PROPERTY(QString autoClosingBrackets READ autoClosingBrackets WRITE setAutoClosingBrackets
                   NOTIFY autoClosingBracketsChanged)
    // Backspace между набранной парой удаляет обе скобки (editor.autoClosingDelete).
    Q_PROPERTY(bool autoClosingDelete READ autoClosingDelete WRITE setAutoClosingDelete NOTIFY
                   autoClosingBracketsChanged)
    // Выделение оборачивается в пару (editor.autoSurround).
    Q_PROPERTY(
        bool autoSurround READ autoSurround WRITE setAutoSurround NOTIFY autoClosingBracketsChanged)
    // Дополнительные каретки: их рисует QML, а правит документ C++.
    Q_PROPERTY(int extraCursorCount READ extraCursorCount NOTIFY caretsChanged)
    Q_PROPERTY(int caretPosition READ caretPosition NOTIFY caretsChanged)
    Q_PROPERTY(int anchorPosition READ anchorPosition NOTIFY caretsChanged)

public:
    explicit CodeEditorItem(QQuickItem *parent = nullptr);
    ~CodeEditorItem() override;

    CodeDocument *document() const { return m_document; }
    void setDocument(CodeDocument *document);

    int lineCount() const;
    int contentWidth() const;
    int contentHeight() const;

    // Четыре по умолчанию — как TabWidth в .clang-format проекта: цифра одна
    // на C++, QML и стиль форматирования, поэтому она и держится здесь.
    static constexpr int kDefaultIndentWidth = 4;

    int indentWidth() const { return m_indentWidth; }
    void setIndentWidth(int width);
    qreal indentPixels() const;

    QString autoClosingBrackets() const;
    void setAutoClosingBrackets(const QString &mode);
    bool autoClosingDelete() const { return m_autoClosingDelete; }
    void setAutoClosingDelete(bool enabled);
    bool autoSurround() const { return m_autoSurround; }
    void setAutoSurround(bool enabled);

    // Перевод смещения в строку/столбец (с единицы) и обратно. Считает
    // документ: прежний QML-вариант бежал циклом по копии всего текста.
    Q_INVOKABLE int lineAt(int position) const;
    Q_INVOKABLE int columnAt(int position) const;
    Q_INVOKABLE int positionAtLine(int line) const;
    // Начало слова под позицией — для набора с автодополнением: префикс
    // считается от границы идентификатора, а не от каретки.
    Q_INVOKABLE int wordStartAt(int position) const;

    // Мост в QQuickTextDocument, которым владеет TextEdit: item только
    // заполняет его документом модели и хранит указатель без delete.
    Q_INVOKABLE void attachTextDocument(QObject *quickDocument);

    // Правки идут через документ, а не через typeText в QML: только так они
    // попадают в undo-стек одной записью.
    Q_INVOKABLE void insertPlainText(const QString &text);
    // Enter с отступом: глубже текущего после '{' и на шаг наружу перед
    // закрывающей скобкой. Считает документ, а не копия текста в QML (прежний
    // typeNewline брал view.text на каждое нажатие).
    Q_INVOKABLE void insertNewline();
    // Набранный символ вместе с парой к нему: «(» превращается в «()», каретка
    // встаёт внутрь. false — клавишу отдаём нативному TextEdit (буквы, цифры и
    // всё, что пары не имеет): так остаются IME и его собственный undo.
    Q_INVOKABLE bool insertTyped(const QString &text);
    Q_INVOKABLE void surroundSelection(const QString &prefix, const QString &suffix);
    Q_INVOKABLE void toggleLineComment(const QString &prefix);
    Q_INVOKABLE bool isUndoAvailable() const;
    Q_INVOKABLE bool isRedoAvailable() const;
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    Q_INVOKABLE void beginUndoBlock();
    Q_INVOKABLE void endUndoBlock();

    // Шрифт, которым TextEdit рисует текст. setTextDocument() НЕ переносит его
    // в документ модели: тот приходит со своим defaultFont ("Sans Serif"), и
    // редактор молча рисует системным шрифтом вместо JetBrains Mono.
    Q_INVOKABLE void setEditorFont(const QFont &font);

    // Позиция каретки и выделения приходят из QML перед правкой: владеет
    // кареткой TextEdit, а не документ. Без этого insertPlainText вставлял
    // бы в начало документа.
    Q_INVOKABLE void setSelection(int start, int end);

    // Удаление выделения через документ, а не typeText в QML: только так
    // правка попадает в undo-стек одной записью.
    Q_INVOKABLE void deleteSelectedText();

    // Поиск в файле. Возвращает список {start, length} — QML считает счётчик
    // и переводит каретку, а подсветку кладёт C++ форматом символов
    // (ExtraSelection есть только у QTextEdit, у QTextDocument его нет).
    Q_INVOKABLE QVariantList findMatches(const QString &needle, bool caseSensitive = false) const;
    Q_INVOKABLE void highlightMatches(const QString &needle, const QVariantList &hits, int current);
    Q_INVOKABLE void clearHighlights();

    // ── Дифф правки в самом редакторе (F7) ────────────────────────────────
    // Строки, которые правка агента тронула, помечаются фоном целиком:
    // «added» — зелёным, «removed» — красным (место, откуда строки ушли),
    // «changed» — тем же зелёным. Список {firstLine, lastLine, kind} — строки
    // с единицы, как у lineAt. Пустой список — снять.
    //
    // Фон рисует слой под текстом (CodeEditorView — тот же холст, что у
    // направляющих отступов): QQuickTextEdit фон QTextBlockFormat не рисует
    // вовсе — проверено кадром: формат в блоке есть, а пикселей цвета на
    // снимке нет. Здесь — само состояние: список и сигнал к перерисовке.
    Q_PROPERTY(QVariantList diffMarks READ diffMarks NOTIFY diffMarksChanged)
    Q_INVOKABLE void setDiffMarks(const QVariantList &marks);
    Q_INVOKABLE void clearDiffMarks();
    // Сколько участков правки подсвечено сейчас (0 — обзора нет).
    Q_INVOKABLE int diffMarkCount() const;
    // Тот же список картой: [{firstLine, lastLine, removed}] — по нему рисует QML.
    QVariantList diffMarks() const;

    // Парная скобка у каретки: {found, at, match} — позиции самих скобок.
    // Считается по тексту в пределах файла, без дерева разбора: вложенность
    // честная (счёт той же пары), скобки в строках и комментариях при этом
    // считаются обычными символами.
    Q_INVOKABLE QVariantMap bracketPairAt(int position) const;
    // Подсветка пары фоном символов — тем же путём, что вхождения поиска.
    // Возвращает позицию второй скобки (-1 — пары нет): по ней QML решает,
    // есть ли куда переходить по Ctrl+M.
    Q_INVOKABLE int highlightBracketPair(int position);
    Q_INVOKABLE void clearBracketHighlight();

    // ── Вхождения слова под кареткой (Ctrl+Shift+F7) ──────────────────────
    // Идентификатор под позицией по границам слова ([A-Za-z0-9_], как у LSP).
    // Пустая строка — под кареткой не идентификатор: число и пунктуация не в
    // счёт, подсвечивать в них нечего.
    Q_INVOKABLE QString identifierAt(int position) const;
    // Подсветка всех вхождений слова: целым словом и с учётом регистра. Число
    // подсвеченных (0 — все вхождения уже под чужой подсветкой) или -1, если
    // подсвечивать нечего: прежняя подсветка при этом снимается. Фон свой —
    // тёплый, отличный от синего фона поиска и голубой пары скобок.
    Q_INVOKABLE int highlightOccurrencesAt(int position);
    // То же для готового слова: после правки смещения сдвинулись, а слово под
    // кареткой осталось прежним.
    Q_INVOKABLE int highlightOccurrences(const QString &word);
    Q_INVOKABLE void clearOccurrenceHighlight();
    // Сколько вхождений подсвечено сейчас (0 — подсветки нет).
    Q_INVOKABLE int occurrenceCount() const;

    // ── Сворачивание по отступу ────────────────────────────────────────────
    // Свёрнутая строка остаётся в документе: у неё нулевая высота
    // (QTextBlockFormat с FixedHeight 0), а символы погашены прозрачным цветом
    // через QTextLayout::setFormats. Текст цел — LSP, undo и сохранение видят
    // файл целиком, а на экране спрятанного нет. Почему не
    // QTextBlock::setVisible: его понимает только QPlainTextEdit, а TextEdit
    // раскладывает документ богатым движком и спрятанный блок всё равно
    // рисует (проверено). Состояние живёт в самом документе, второго списка
    // диапазонов нет: правка текста сдвигает номера строк, а формат блока
    // переезжает вместе с блоком.
    Q_PROPERTY(int foldedLineCount READ foldedLineCount NOTIFY foldsChanged)
    // Сколько строк спрятано сейчас (проход по документу) — для QML и тестов.
    int foldedLineCount() const;
    // Есть что свернуть (строки глубже по отступу) или развернуть (под строкой
    // уже спрятанное). Строка — с единицы, как у lineAt и positionAtLine.
    Q_INVOKABLE bool canFoldAtLine(int line) const;
    // Каретка внутри спрятанной строки.
    Q_INVOKABLE bool isFoldedAt(int position) const;
    // Свернуть или развернуть область строки. false — делать нечего.
    Q_INVOKABLE bool toggleFoldAtLine(int line);
    // То же по позиции каретки — путь клавиш Ctrl+Shift+[ и Ctrl+Shift+].
    Q_INVOKABLE bool toggleFold(int position);
    // Свернуть все области верхнего уровня (сколько получилось) и развернуть
    // все спрятанные строки. У сворачивания своя запись undo на каждую
    // область: отменять его построчно — то же, что сворачивать.
    Q_INVOKABLE int foldAll();
    Q_INVOKABLE int unfoldAll();
    // Каретка попала в спрятанное (переход к строке, поиск, отмена правки) —
    // область разворачивается: править невидимый текст нельзя. false — там
    // ничего не спрятано.
    Q_INVOKABLE bool unfoldAt(int position);
    // Полных шагов отступа в начале строки — по ним рисуются направляющие
    // линии. Пустая строка — 0, у неё направляющих нет.
    Q_INVOKABLE int indentStepsAt(int line) const;
    // Цепочка вложенности по отступам для закреплённой строки (запасная модель,
    // когда у файла нет карты объявлений): [{line, name}] от внешней к
    // внутренней. Пустые строки и одни скобки в цепочку не идут.
    Q_INVOKABLE QVariantList indentChainAt(int line) const;

    // ── Мультикурсор ───────────────────────────────────────────────────────
    // Каретка, которой владеет TextEdit, остаётся одна (нативный ввод, IME,
    // выделение мышью), а дополнительные живут здесь: их рисует QML, а правят
    // документ они вместе с основной — одной записью undo-стека.
    struct Caret
    {
        int anchor = 0;
        int position = 0;
        bool operator==(const Caret &other) const
        {
            return anchor == other.anchor && position == other.position;
        }
    };

    int extraCursorCount() const { return int(m_extraCursors.size()); }
    // Зеркало выделения TextEdit: m_selStart — каретка, m_selEnd — якорь (так
    // их пишут pushCursor и selectNextOccurrence). QML по этим двум ставит
    // TextEdit на место после правки из C++.
    int caretPosition() const { return m_selStart; }
    int anchorPosition() const { return m_selEnd; }

    // Список для отрисовки: [{start, end}] в порядке текста. Зеркало
    // (каретка, якорь) из него уже развёрнуто в (начало, конец): по нему QML
    // считает прямоугольники полосок.
    Q_INVOKABLE QVariantList extraCursors() const;
    // Каретка в позиции; false — такая уже есть или позиция за текстом.
    Q_INVOKABLE bool addCursorAt(int position);
    // Alt+клик: TextEdit уже увёл каретку на место щелчка, поэтому вторая
    // ставится туда, где каретка была до него (как в VS Code).
    Q_INVOKABLE bool addCursorAtPreviousCaret();
    // Ctrl+Alt+↑/↓: каретка на строку выше/ниже в той же колонке. Опора —
    // крайняя каретка, поэтому повторное нажатие набирает столбик.
    Q_INVOKABLE bool addCursorAtLineOffset(int delta);
    // Ctrl+D: выделить слово под кареткой, а следующие нажатия — очередное
    // вхождение после последней каретки (по кругу). false — вхождений больше
    // нет: QML тогда ничего не меняет.
    Q_INVOKABLE bool selectNextOccurrence();
    Q_INVOKABLE void clearExtraCursors();
    // Свернуть лишние каретки до одной. false — каретка и так одна.
    Q_INVOKABLE bool dropExtraCursors();

    // Правка во всех каретках — одной записью undo-стека. false — каретка
    // одна: тогда работает нативный путь TextEdit, и QML не забирает клавишу.
    Q_INVOKABLE bool insertTextAtCarets(const QString &text);
    Q_INVOKABLE bool insertNewlineAtCarets();
    Q_INVOKABLE bool deleteBackwardAtCarets();
    Q_INVOKABLE bool deleteForwardAtCarets();
    // Backspace между набранной парой (editor.autoClosingDelete): у каретки
    // слева открывающая скобка/кавычка, справа — её пара; удаляются обе
    // одной записью undo. false — обычное удаление (каретка не в паре).
    Q_INVOKABLE bool deletePairBackwardAtCarets();

    // Место каретки в LSP-координатах (строка и колонка с нуля) — по нему
    // контроллер спрашивает сервер и сверяет ответ.
    Q_INVOKABLE QVariantMap lineColumnAt(int position) const;

signals:
    void documentChanged();
    void lineCountChanged();
    void contentWidthChanged();
    void contentHeightChanged();
    void indentChanged();
    void autoClosingBracketsChanged();
    // Каретку подвинули правкой из C++: QML должен переставить её у TextEdit.
    void cursorMoved();
    // Список дополнительных кареток изменился — QML перерисовывает полоски.
    void caretsChanged();
    // Свернулось или развернулось что-то: QML перерисовывает строки и
    // направляющие, а высота текста едет за contentHeightChanged.
    void foldsChanged();
    // Сменились участки правки агента: слой под текстом перерисовывает фон.
    void diffMarksChanged();

private:
    // Привязать документ модели к мосту TextEdit. Зовётся на смену документа и
    // на пересоздание QTextDocument внутри CodeDocument (перечитывание с диска).
    void applyDocument();
    void applyDocumentFont();
    // Курсор правки по зеркалу выделения: у QQuickTextDocument курсора нет.
    QTextCursor editCursor() const;
    // Зеркалит позицию обратно в QML: после вставки TextEdit должен встать за
    // вставленный текст.
    void pushCursor(const QTextCursor &cursor);

    QPointer<CodeDocument> m_document;
    // QQuickTextDocument принадлежит TextEdit: item только хранит указатель
    // (и обнуляет его по destroyed — TextEdit пересоздаётся при смене visible).
    QQuickTextDocument *m_sink = nullptr;
    // Пустой документ-«парковка»: QQuickTextDocument::setTextDocument(nullptr)
    // в Qt 6 роняет приложение, поэтому при закрытии вкладки мост уводится сюда.
    QTextDocument *m_park = nullptr;
    QFont m_editorFont;
    int m_indentWidth = kDefaultIndentWidth;
    EditorSettings::AutocloseMode m_autoClosingBrackets =
        EditorSettings::AutocloseMode::LanguageDefined;
    bool m_autoClosingDelete = true;
    bool m_autoSurround = true;

    // Зеркало выделения TextEdit: (каретка, якорь). Нужно перед каждой правкой —
    // кареткой владеет QML, а курсор документа собирается здесь.
    int m_selStart = 0;
    int m_selEnd = 0;

    // Открытый блок редактирования для beginUndoBlock()/endUndoBlock().
    // Держим курсор на объекте: QTextCursor::beginEditBlock() группирует правки
    // до парного endEditBlock(), и курсор должен ждать между вызовами.
    QTextCursor m_undoBlock;
    bool m_undoBlockOpen = false;

    // Диапазоны наложенной подсветки вхождений в координатах документа.
    // По ним highlightMatches() помечает грязными только свои блоки, а
    // clearHighlights() снимает фон только там, где он был: проход по всему
    // документу на каждый символ набора — это перерисовка файла целиком.
    struct HighlightRange
    {
        int start = 0;
        int end = 0;
    };
    QVector<HighlightRange> m_highlightRanges;

    // Пара скобок, подсвеченная сейчас: без этих двух чисел каждое движение
    // каретки снимало бы и ставило фон заново.
    int m_bracketFirst = -1;
    int m_bracketSecond = -1;

    // Вхождения слова под кареткой — свой список: снятие поиска не должно
    // гасить чужой фон и наоборот.
    QVector<HighlightRange> m_occurrenceRanges;

    // Участки правки агента для подсветки в редакторе. Строки — с единицы;
    // список — единственное состояние меток, его читает слой отрисовки в QML.
    struct DiffMark
    {
        int firstLine = 0;
        int lastLine = 0;
        bool removed = false;
        bool operator==(const DiffMark &other) const
        {
            return firstLine == other.firstLine && lastLine == other.lastLine &&
                   removed == other.removed;
        }
    };
    QVector<DiffMark> m_diffMarks;
    // Наложено ли уже чужое (поиска или пары скобок) на этот диапазон: второй
    // фон не кладём, иначе снятие одного стёрло бы другое.
    bool coveredByOtherHighlight(int start, int end) const;
    // Фон на диапазонах и его снятие — общий путь для подсветки вхождений.
    void paintRanges(const QVector<HighlightRange> &ranges, const QColor &color);
    void unpaintRanges(QVector<HighlightRange> &ranges);

    // Одна правка одной каретки: [from, to) заменяется на text. owner — чья
    // правка: -1 основная каретка, иначе номер в m_extraCursors.
    struct CaretEdit
    {
        int from = 0;
        int to = 0;
        QString text;
        int owner = -1;
        // На сколько каретка встаёт левее конца вставки: после '{}' Enter
        // оставляет её на внутренней строке, а не за закрывающей скобкой.
        int caretBack = 0;
        // На сколько каретка шагает вперёд, ничего не вставив: набранная «)»
        // при уже стоящей «)» просто переступает её, а не удваивает.
        int caretForward = 0;
    };

    // Правка во всех каретках. Возвращает false, если править нечего.
    bool applyAtCarets(const QVector<CaretEdit> &edits);
    QVector<CaretEdit> caretEdits(const QString &text) const;
    // Текст Enter для каретки в позиции и отступ каретки от его конца (после
    // '{}' каретка встаёт на внутреннюю строку). Считается до правки: у двух
    // кареток в одном блоке текст второй уже был бы другим.
    struct NewlineEdit
    {
        QString text;
        int caretBack = 0;
    };
    NewlineEdit newlineAt(int position, int anchor) const;
    // Основная каретка — в списке первой; порядок остальных не меняется.
    QVector<Caret> allCarets() const;
    // Приводит дополнительные каретки в порядок: без дублей, без наложений на
    // основную, в границах документа и в порядке текста.
    void normaliseCarets();
    bool hasCaret(int from, int to) const;

    // ── Сворачивание (см. описание выше) ───────────────────────────────────
    // Спрятать (или показать) строки [firstLine, lastLine] — строка с нуля.
    // Одна запись undo на всю область, флаг «изменён» возвращается: это вид, а
    // не набор текста.
    bool setLinesFolded(int firstLine, int lastLine, bool folded);
    // Развернуть прогон спрятанных строк, в котором лежит строка line.
    bool unfoldRunAt(int line);
    // Вернуть прозрачность символам спрятанных строк в куске [position,
    // position + length): форматы раскладки живут до перекладывания блока, и
    // после правки его надо погасить заново.
    void refreshFolds(int position, int length);
    // Правка пришла из документа: гасим заново только затронутое — проход по
    // всему файлу на каждый символ набора не нужен.
    void onDocumentContentsChange(int position, int removed, int added);

    QVector<Caret> m_extraCursors;
    // Идёт правка во всех каретках: setSelection() в это время приходит от самого
    // TextEdit и зеркало выделения не трогает (см. applyAtCarets).
    bool m_editing = false;
    // Где каретка была до последнего движения — для Alt+клика.
    int m_previousCaret = -1;
};
