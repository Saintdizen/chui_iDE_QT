#include "editor/CodeEditorItem.h"

#include "document/CodeDocument.h"
#include "editor/CppHighlighter.h"
#include "editor/WordChars.h"

#include <QFontMetricsF>
#include <QQuickTextDocument>
#include <QSignalBlocker>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextLayout>

#include <algorithm>

namespace {
// Пометить грязными блоки, попавшие в [start, end]. У QTextDocument смена
// формата не сигналит изменения, и без этого подсветка не появится до
// следующей правки текста. Только затронутые блоки: пометить весь документ
// значит перерисовать и заново разложить файл целиком на каждом нажатии в
// поле поиска и на каждой правке в редакторе.
void markBlocksDirty(QTextDocument *document, int start, int end)
{
    const int last = qMax(0, document->characterCount() - 1);
    const int from = qBound(0, start, last);
    const int to = qBound(from, end, last);
    for (QTextBlock block = document->findBlock(from); block.isValid() && block.position() <= to;
         block = block.next())
        document->markContentsDirty(block.position(), block.length());
}
} // namespace

CodeEditorItem::CodeEditorItem(QQuickItem *parent) : QQuickItem(parent)
{
    // Item сам ничего не рисует: всё делает TextEdit, который его заполняет.
    setFlag(QQuickItem::ItemHasContents, false);
    setAcceptedMouseButtons(Qt::NoButton);
}

CodeEditorItem::~CodeEditorItem() = default;

int CodeEditorItem::lineCount() const
{
    return m_document ? m_document->lineCount() : 0;
}

int CodeEditorItem::contentWidth() const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return 0;
    // idealWidth — ширина без переносов, не зависит от width виджета.
    return qCeil(document->idealWidth());
}

int CodeEditorItem::contentHeight() const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return 0;
    return qCeil(document->size().height());
}

void CodeEditorItem::setIndentWidth(int width)
{
    // Шире 8 или уже 1 пробела отступ не бывает: это уже не шаг, а случайное
    // число из настройки, и Enter начал бы уводить текст вкось.
    width = qBound(1, width, 8);
    if (width == m_indentWidth)
        return;
    m_indentWidth = width;
    emit indentChanged();
}

QString CodeEditorItem::autoClosingBrackets() const
{
    return EditorSettings::autocloseModeName(m_autoClosingBrackets);
}

void CodeEditorItem::setAutoClosingBrackets(const QString &mode)
{
    const EditorSettings::AutocloseMode next = EditorSettings::autocloseModeFromName(mode);
    if (next == m_autoClosingBrackets)
        return;
    m_autoClosingBrackets = next;
    emit autoClosingBracketsChanged();
}

void CodeEditorItem::setAutoClosingDelete(bool enabled)
{
    if (enabled == m_autoClosingDelete)
        return;
    m_autoClosingDelete = enabled;
    emit autoClosingBracketsChanged();
}

void CodeEditorItem::setAutoSurround(bool enabled)
{
    if (enabled == m_autoSurround)
        return;
    m_autoSurround = enabled;
    emit autoClosingBracketsChanged();
}

qreal CodeEditorItem::indentPixels() const
{
    // Ширина пробела в шрифте редактора, а не средняя ширина символа: отступ
    // и ширина таба опираются только на неё — шрифт редактора моноширинный.
    return m_indentWidth * QFontMetricsF(m_editorFont).horizontalAdvance(QLatin1Char(' '));
}

// Позиция в документе, приведённая к допустимой: QML-каретка может оказаться
// на единицу за концом (characterCount включает завершающий разделитель блока).
static int clampPosition(const QTextDocument *document, int position)
{
    return qBound(0, position, document->characterCount() - 1);
}

// Границы слова — те же, что у идентификатора в LSP: [A-Za-z0-9_]. Само
// правило — в WordChars: подсветка считает границу тем же кодом.
using WordChars::isWordChar;

// Границы слова под позицией. false — под кареткой не слово: Ctrl+D тогда
// ищет нечего (выделение, наоборот, может быть любым текстом), а подсвечивать
// вхождения нечего тем более. Стоит здесь, а не у мультикурсора: слово нужно и
// подсветке вхождений (identifierAt), и правке во всех каретках.
static bool wordRangeAt(const QTextDocument *document, int position, int *from, int *to)
{
    if (!document)
        return false;
    const int pos = qBound(0, position, qMax(0, document->characterCount() - 1));
    const QTextBlock block = document->findBlock(pos);
    if (!block.isValid())
        return false;
    const QString line = block.text();
    int inBlock = qBound(0, pos - block.position(), line.size());
    // Каретка в конце слова — слово слева от неё; иначе смотрим справа.
    if (inBlock > 0 && isWordChar(line.at(inBlock - 1)))
        --inBlock;
    if (inBlock >= line.size() || !isWordChar(line.at(inBlock)))
        return false;
    int start = inBlock;
    while (start > 0 && isWordChar(line.at(start - 1)))
        --start;
    int end = inBlock;
    while (end < line.size() && isWordChar(line.at(end)))
        ++end;
    *from = block.position() + start;
    *to = block.position() + end;
    return true;
}

// Вхождение стоит целым словом: слева и справа от него — не символ
// идентификатора. Иначе «foo» подсветило бы и «foobar», и «my_foo».
static bool wholeWordBounds(const QTextDocument *document, int start, int end)
{
    if (!document)
        return false;
    const int last = qMax(0, document->characterCount() - 1);
    if (start > 0 && isWordChar(document->characterAt(start - 1)))
        return false;
    if (end < last && isWordChar(document->characterAt(end)))
        return false;
    return true;
}

static bool isOpeningBracket(QChar c)
{
    return c == QLatin1Char('{') || c == QLatin1Char('[') || c == QLatin1Char('(');
}

static bool isClosingBracket(QChar c)
{
    return c == QLatin1Char('}') || c == QLatin1Char(']') || c == QLatin1Char(')');
}

// Парная скобка того же вида; пустой QChar — это не скобка.
static QChar matchingBracket(QChar c)
{
    switch (c.unicode()) {
    case '{': return QLatin1Char('}');
    case '}': return QLatin1Char('{');
    case '[': return QLatin1Char(']');
    case ']': return QLatin1Char('[');
    case '(': return QLatin1Char(')');
    case ')': return QLatin1Char('(');
    default: return QChar();
    }
}

// Кавычка закрывается сама собой: она и открывающая, и закрывающая сразу.
static bool isQuoteChar(QChar c)
{
    return c == QLatin1Char('"') || c == QLatin1Char('\'') || c == QLatin1Char('`');
}

// Пара, которая дописывается за набранным символом; пустой QChar — пары нет
// (буквы, цифры, знаки).
static QChar autoclosePartner(QChar typed)
{
    switch (typed.unicode()) {
    case '(': return QLatin1Char(')');
    case '[': return QLatin1Char(']');
    case '{': return QLatin1Char('}');
    case '"':
    case '\'':
    case '`': return typed;
    default: return QChar();
    }
}

int CodeEditorItem::lineAt(int position) const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return 1;
    const QTextBlock block = document->findBlock(clampPosition(document, position));
    return block.isValid() ? block.blockNumber() + 1 : 1;
}

int CodeEditorItem::columnAt(int position) const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return 1;
    const int pos = clampPosition(document, position);
    const QTextBlock block = document->findBlock(pos);
    return block.isValid() ? pos - block.position() + 1 : 1;
}

// Начало строки (с единицы). Строка за концом документа — конец текста:
// так же вёл себя прежний цикл по view.text в QML.
int CodeEditorItem::positionAtLine(int line) const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document || line <= 0)
        return 0;
    const QTextBlock block = document->findBlockByNumber(line - 1);
    if (!block.isValid())
        return document->characterCount() - 1;
    return block.position();
}

int CodeEditorItem::wordStartAt(int position) const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return 0;
    const int pos = clampPosition(document, position);
    const QTextBlock block = document->findBlock(pos);
    if (!block.isValid())
        return pos;
    const QString line = block.text();
    // Перевод строки в слово не входит, поэтому за границу блока не выходим:
    // одной строки блока достаточно.
    int inBlock = qBound(0, pos - block.position(), line.size());
    while (inBlock > 0 && isWordChar(line.at(inBlock - 1)))
        --inBlock;
    return block.position() + inBlock;
}

void CodeEditorItem::setDocument(CodeDocument *document)
{
    // Ранний выход только если документ тот же И мост уже привязан к живому
    // QQuickTextDocument. Биндинг QML присваивает activeDocument ещё до того,
    // как TextEdit вызовет attachTextDocument(), — с голым сравнением указателей
    // этот первый setDocument() терялся и редактор оставался пустым.
    if (m_document == document && (!document || m_sink))
        return;

    if (m_document)
        disconnect(m_document, nullptr, this, nullptr);

    m_document = document;
    // У нового документа свои координаты — прежние диапазоны подсветки и лишние
    // каретки к нему отношения не имеют (каретка TextEdit — тоже: QML ставит её
    // в начало и ждёт pendingLine).
    m_highlightRanges.clear();
    // Вхождения слова и пара скобок — тоже фон прежнего документа: своих
    // координат у них в новом нет, а снимать их там значило бы чистить чужие
    // символы (поэтому списки и позиции просто забываются).
    m_occurrenceRanges.clear();
    m_bracketFirst = -1;
    m_bracketSecond = -1;
    m_extraCursors.clear();
    // Участки правки агента — тоже прежнего документа: в новом файле эти
    // номера строк значат другое.
    m_diffMarks.clear();
    // И прежнее место каретки тоже: в новом файле по этому смещению — другой
    // текст, и Alt+клик поставил бы туда каретку наугад.
    m_previousCaret = -1;

    if (m_document) {
        connect(m_document, &CodeDocument::contentsChanged, this,
                &CodeEditorItem::lineCountChanged);
        connect(m_document, &CodeDocument::contentsChanged, this,
                &CodeEditorItem::contentWidthChanged);
        connect(m_document, &CodeDocument::contentsChanged, this,
                &CodeEditorItem::contentHeightChanged);
        // QTextDocument может быть пересоздан (перечитывание с диска) — тогда
        // мост нужно перепривязать, иначе TextEdit останется на старом.
        connect(m_document, &CodeDocument::textDocumentChanged, this,
                &CodeEditorItem::applyDocument);
    }

    applyDocument();
    emit documentChanged();
    emit lineCountChanged();
    // У нового документа свои размеры: без этих сигналов Flickable остаётся
    // с contentHeight предыдущей вкладки и низ большого файла недоступен.
    emit contentWidthChanged();
    emit contentHeightChanged();
}

void CodeEditorItem::attachTextDocument(QObject *quickDocument)
{
    // Свой QQuickTextDocument отдаёт сам TextEdit — он им владеет и удалит сам,
    // поэтому item только хранит указатель, без delete.
    m_sink = qobject_cast<QQuickTextDocument *>(quickDocument);
    // TextEdit владеет документом и может быть пересоздан (например, при
    // смене visible у EditorPane). Без обнуления по destroyed следующий
    // applyDocument() писал бы в освобождённую память и падал внутри
    // QQuickTextDocument::setTextDocument на QObject::disconnect.
    if (m_sink) {
        connect(m_sink, &QObject::destroyed, this, [this]() { m_sink = nullptr; });
    }
    applyDocument();
}

void CodeEditorItem::setEditorFont(const QFont &font)
{
    if (m_editorFont == font)
        return;
    m_editorFont = font;
    applyDocumentFont();
    emit contentWidthChanged();
    emit contentHeightChanged();
    // Ширина шага в пикселях считается по шрифту: сменился шрифт — сменилась и она.
    emit indentChanged();
}

void CodeEditorItem::applyDocumentFont()
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document || m_editorFont.family().isEmpty())
        return;
    // Только defaultFont: он задаёт шрифт там, где у текста нет собственного
    // QTextCharFormat. Существующие форматы (подсветка) не трогаем.
    //
    // Флаг «изменён» после этого возвращаем: шрифт по умолчанию QTextDocument
    // проводит как правку формата документа, а смена шрифта редактора — это
    // вид, а не набор текста (иначе вкладка получала бы точку от одной
    // привязки).
    const bool wasModified = document->isModified();
    document->setDefaultFont(m_editorFont);
    if (document->isModified() != wasModified)
        document->setModified(wasModified);
}

// Курсор берём у самого QTextDocument: QQuickTextDocument — лишь обёртка
// без доступа к курсору, а правка обязана попасть в тот же документ.
// Позиция и выделение приходят из QML (selectionStart/selectionEnd) перед
// вызовом — TextEdit владеет кареткой, а не документ.
// Пустой документ → курсор-заглушка, вызывающий просто ничего не изменит.
QTextCursor CodeEditorItem::editCursor() const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return QTextCursor();

    QTextCursor cursor(document);
    // Зеркало хранит (каретка, якорь), а не (начало, конец): выделение мышью
    // снизу вверх приходит перевёрнутым, и курсор с перепутанными концами не
    // выделял бы ничего. Диапазон всегда собираем по порядку.
    const int last = qMax(0, document->characterCount() - 1);
    const int from = qBound(0, qMin(m_selStart, m_selEnd), last);
    const int to = qBound(0, qMax(m_selStart, m_selEnd), last);
    cursor.setPosition(from);
    if (to > from)
        cursor.setPosition(to, QTextCursor::KeepAnchor);
    return cursor;
}

void CodeEditorItem::pushCursor(const QTextCursor &cursor)
{
    // Зеркалим позицию обратно в QML: после вставки TextEdit должен встать
    // за вставленный текст, иначe каретка останется на старом месте и
    // следующий символ уедет в середину вставки.
    if (cursor.isNull())
        return;
    m_selStart = cursor.position();
    m_selEnd = cursor.hasSelection() ? cursor.anchor() : m_selStart;
    emit cursorMoved();
}

void CodeEditorItem::setSelection(int start, int end)
{
    // Правка идёт — зеркало не трогаем: каретку TextEdit во время правки двигает
    // он сам (документ меняется под ней), и её временная позиция к делу не идёт.
    if (m_editing)
        return;
    // Каретку подвинул кто-то, кроме нас (клик, стрелки, нативный ввод, отмена):
    // лишние каретки к новому месту уже не относятся — сворачиваем, как VS Code.
    // Сверяем диапазон: QML присылает (начало, конец), а зеркало хранит
    // (каретка, якорь) — порядок у них разный.
    const bool moved = qMin(start, end) != qMin(m_selStart, m_selEnd) ||
                       qMax(start, end) != qMax(m_selStart, m_selEnd);
    // Прежнее место каретки помним для Alt+клика: TextEdit уводит каретку на
    // место щелчка сам, и добавить её там же было бы некуда (см.
    // addCursorAtPreviousCaret).
    if (moved)
        m_previousCaret = m_selStart;
    m_selStart = qMax(0, start);
    m_selEnd = qMax(m_selStart, end);
    if (moved)
        dropExtraCursors();
}

void CodeEditorItem::deleteSelectedText()
{
    dropExtraCursors();
    QTextCursor cursor = editCursor();
    if (cursor.isNull() || !cursor.hasSelection())
        return;
    cursor.beginEditBlock();
    cursor.removeSelectedText();
    cursor.endEditBlock();
    pushCursor(cursor);
}

void CodeEditorItem::insertPlainText(const QString &text)
{
    if (text.isEmpty())
        return;
    // Правка через документ их не знает: позиции лишних кареток поехали бы
    // вместе с текстом. QML с несколькими каретками зовёт insertTextAtCarets.
    dropExtraCursors();
    QTextCursor cursor = editCursor();
    if (cursor.isNull())
        return;
    // insertText, а не insertPlainText: последний на пустом документе
    // всё равно создаёт блок, а insertText сохраняет текущий charFormat.
    cursor.beginEditBlock();
    cursor.insertText(text);
    cursor.endEditBlock();
    pushCursor(cursor);
}

// Текст Enter для каретки: отступ текущей строки, на шаг глубже после
// открывающей скобки и на шаг наружу перед закрывающей. Считается до правки —
// у двух кареток в одном блоке текст второй был бы уже другим.
CodeEditorItem::NewlineEdit CodeEditorItem::newlineAt(int position, int anchor) const
{
    NewlineEdit result;
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return result;

    // Строка — по началу заменяемого диапазона: именно туда встанет текст.
    const int last = qMax(0, document->characterCount() - 1);
    const int at = qBound(0, qMin(position, anchor), last);
    QTextCursor cursor(document);
    cursor.setPosition(at);

    // Всё считается по блоку каретки: отступ текущей строки, скобка перед
    // кареткой, скобка сразу после неё. Копии всего текста здесь нет.
    const QTextBlock block = cursor.block();
    const QString line = block.text();
    const int inBlock = qBound(0, cursor.position() - block.position(), line.size());

    int indent = 0;
    while (indent < inBlock &&
           (line.at(indent) == QLatin1Char(' ') || line.at(indent) == QLatin1Char('\t'))) {
        ++indent;
    }
    const QString base = line.left(indent);
    const QString before = line.mid(indent, inBlock - indent);

    // После '{' углубляемся на шаг.
    const bool opens = !before.isEmpty() && isOpeningBracket(before.at(before.size() - 1));
    // Первый непробельный символ после каретки — закрывающая скобка: строку
    // надо ещё и развести на две, чтобы скобка осталась на своём уровне.
    bool closesAhead = false;
    for (int i = inBlock; i < line.size(); ++i) {
        const QChar c = line.at(i);
        if (c == QLatin1Char(' ') || c == QLatin1Char('\t'))
            continue;
        closesAhead = isClosingBracket(c);
        break;
    }
    // Строка до каретки — это только отступ и закрывающая скобка: новая строка
    // выходит на уровень наружу (но не из отступа короче шага).
    bool closesLine =
        indent >= m_indentWidth && !before.isEmpty() && isClosingBracket(before.at(0));
    for (int i = 1; closesLine && i < before.size(); ++i) {
        if (before.at(i) != QLatin1Char(' ') && before.at(i) != QLatin1Char('\t'))
            closesLine = false;
    }

    // Шаг отступа — один на всё: свойство indentWidth, из которого считается
    // и ширина таба при рисовании (tabStopDistance в QML).
    const QString step(m_indentWidth, QLatin1Char(' '));
    const QString inner =
        (opens || closesAhead) ? base + step : (closesLine ? base.mid(m_indentWidth) : base);

    result.text = QLatin1Char('\n') + inner;
    if (opens && closesAhead) {
        result.text += QLatin1Char('\n') + base;
        // Каретку — на «внутреннюю» строку, между скобками.
        result.caretBack = 1 + base.size();
    }
    return result;
}

void CodeEditorItem::insertNewline()
{
    // Правка через документ их не знает: позиции лишних кареток поехали бы
    // вместе с текстом. QML с несколькими каретками зовёт insertNewlineAtCarets.
    dropExtraCursors();

    QTextCursor cursor = editCursor();
    if (cursor.isNull())
        return;

    const NewlineEdit edit = newlineAt(cursor.position(), cursor.anchor());

    // Одна правка — одна запись в undo-стеке.
    cursor.beginEditBlock();
    cursor.insertText(edit.text);
    if (edit.caretBack > 0) {
        // Каретку — на «внутреннюю» строку, между скобками.
        cursor.setPosition(cursor.position() - edit.caretBack);
    }
    cursor.endEditBlock();
    pushCursor(cursor);
}

// ── Автозакрытие скобок и кавычек ────────────────────────────────────────
// Набранный символ и пара к нему ложатся одной правкой, как Enter: Ctrl+Z
// снимает пару целиком, а не по символу. Правило: пары нет, если сразу за
// кареткой стоит буква или цифра (иначе «(|foo» стало бы «()|foo»), если там
// уже та же закрывающая скобка (иначе «())») и у кавычки после слова («don't»
// не должно становиться «don''t»). При languageDefined добавляется токен:
// в строке и комментарии скобка — текст, и пару там не ставят (цвет под
// кареткой уже посчитала подсветка, второй разбор не нужен).
static bool inStringOrComment(const QTextDocument *textDocument, const CppHighlighter *highlighter,
                              int position)
{
    if (!textDocument || !highlighter)
        return false;
    const QTextBlock block = textDocument->findBlock(position);
    if (!block.isValid())
        return false;
    const int blockEnd = block.position() + block.length() - 1;
    int probe = position;
    if (probe >= blockEnd) {
        // Точка вставки в конце строки — смотрим последний символ, но кавычка
        // не в счёт: «\"abc\"|» — это уже код, а не строка.
        probe = blockEnd - 1;
        if (probe < block.position() || isQuoteChar(textDocument->characterAt(probe)))
            return false;
    }
    return highlighter->lexemeAt(probe) != CppHighlighter::Lexeme::Code;
}

bool CodeEditorItem::insertTyped(const QString &text)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    // Пару ставим только вокруг одиночного символа: вставка из буфера и
    // автозамена идут своим путём (QML), и скобку там не досочинить.
    if (!document || text.size() != 1 ||
        m_autoClosingBrackets == EditorSettings::AutocloseMode::Off)
        return false;

    const QChar typed = text.at(0);
    const QChar partner = autoclosePartner(typed);
    const bool opens = !partner.isNull();
    const bool closes = isClosingBracket(typed) || isQuoteChar(typed);
    if (!opens && !closes)
        return false;

    const int last = qMax(0, document->characterCount() - 1);
    const QVector<Caret> carets = allCarets();

    // Решение по каждой каретке — до правки: у второй каретки в том же блоке
    // сосед уже был бы другим (та же причина, что у newlineAt).
    struct Step
    {
        int from = 0;
        int to = 0;
        QString text;      // что ляжет вместо набранного символа
        int caretBack = 0; // пара поставлена: каретка встаёт внутрь
        int caretForward = 0; // пара уже стояла: каретка шагает через символ
        bool autocloses = false;
        bool overtypes = false;
    };
    QVector<Step> steps;
    steps.reserve(carets.size());
    bool anyOvertype = false;
    bool anyBlocked = false;
    // Токен под кареткой нужен только в режиме languageDefined.
    const CppHighlighter *highlighter =
        m_autoClosingBrackets == EditorSettings::AutocloseMode::LanguageDefined && m_document
            ? m_document->highlighter()
            : nullptr;
    for (const Caret &caret : carets) {
        const int from = qBound(0, qMin(caret.anchor, caret.position), last);
        const int to = qBound(from, qMax(caret.anchor, caret.position), last);
        const QChar next = to < last ? document->characterAt(to) : QChar();
        const QChar prev = from > 0 ? document->characterAt(from - 1) : QChar();
        const bool inLiteral = inStringOrComment(document, highlighter, to);

        Step step;
        step.from = from;
        step.to = to;
        if (closes && !next.isNull() && next == typed) {
            // Символ уже стоит — переступаем его, а не удваиваем.
            step.overtypes = true;
            anyOvertype = true;
        } else if (opens && to > from && m_autoSurround && !inLiteral) {
            // Выделение в пару: набранная «(» оборачивает его целиком. Каретка
            // встаёт за закрывающей: вопрос сохранения рамки — отдельный (у
            // нативного TextEdit одно выделение, а не два). Выключается
            // настройкой autoSurround: тогда выделение заменяется символом.
            QTextCursor selected(document);
            selected.setPosition(from);
            selected.setPosition(to, QTextCursor::KeepAnchor);
            step.text = QString(typed) + selected.selection().toPlainText() + partner;
            step.autocloses = true;
        } else if (opens) {
            const bool wordAhead = !next.isNull() && isWordChar(next);
            const bool pairAhead = !next.isNull() && next == partner;
            const bool wordBehind = !prev.isNull() && isWordChar(prev);
            // beforeWhitespace: пара только когда за кареткой пробел, конец
            // строки или закрывающая скобка (так набраны «foo()» и «(x, y)»).
            const bool spaceAhead = next.isNull() || next.isSpace() || isClosingBracket(next);
            const bool modeBlocked =
                m_autoClosingBrackets == EditorSettings::AutocloseMode::BeforeWhitespace &&
                !spaceAhead;
            // Выделение без обёртки (autoSurround = false) — обычная замена
            // выделенного набранным символом, а не пара вокруг пустоты.
            const bool blocked = wordAhead || pairAhead || (isQuoteChar(typed) && wordBehind) ||
                                 inLiteral || modeBlocked || to > from;
            if (blocked) {
                anyBlocked = true;
            } else {
                step.text = QString(typed) + partner;
                step.caretBack = 1;
                step.autocloses = true;
            }
        }
        steps.append(step);
    }

    // Подавление на всех каретках сразу (VS Code): если хоть у одной пары не
    // получилось, её не ставит никто. Иначе у одной каретки «()», у другой
    // просто «(» — и текст разъезжается при первом же удалении.
    if (anyBlocked || anyOvertype) {
        for (Step &step : steps) {
            if (step.overtypes)
                continue;
            step.autocloses = false;
            step.caretBack = 0;
        }
    }

    QVector<CaretEdit> edits;
    bool special = false;
    for (int i = 0; i < steps.size(); ++i) {
        const Step &step = steps.at(i);
        CaretEdit edit;
        edit.from = step.from;
        edit.to = step.to;
        edit.owner = i == 0 ? -1 : i - 1;
        if (step.overtypes) {
            edit.caretForward = 1;
            special = true;
        } else if (step.autocloses) {
            edit.text = step.text;
            edit.caretBack = step.caretBack;
            special = true;
        } else {
            edit.text = text;
        }
        edits.append(edit);
    }
    // Особенного ничего нет — клавиша остаётся нативной: так работают IME и
    // undo самого TextEdit.
    if (!special)
        return false;
    return applyAtCarets(edits);
}

void CodeEditorItem::surroundSelection(const QString &prefix, const QString &suffix)
{
    dropExtraCursors();
    QTextCursor cursor = editCursor();
    if (cursor.isNull())
        return;
    cursor.beginEditBlock();
    if (!cursor.hasSelection()) {
        // Пустое выделение — вставляем пару и ставим каретку между скобками.
        const int at = cursor.position();
        cursor.insertText(prefix + suffix);
        cursor.setPosition(at + prefix.size());
    } else {
        // Сначала суффикс, потом префикс: после вставки суффикса позиции
        // выделения смещаются, и вставка префикса «до» их не ломает.
        const int from = cursor.selectionStart();
        const int to = cursor.selectionEnd();
        cursor.setPosition(to);
        cursor.insertText(suffix);
        cursor.setPosition(from);
        cursor.insertText(prefix);
        cursor.setPosition(from + prefix.size());
        cursor.setPosition(to + prefix.size(), QTextCursor::KeepAnchor);
    }
    cursor.endEditBlock();
    pushCursor(cursor);
}

void CodeEditorItem::toggleLineComment(const QString &prefix)
{
    if (prefix.isEmpty())
        return;
    dropExtraCursors();
    QTextCursor cursor = editCursor();
    if (cursor.isNull())
        return;

    // Границы блоков: выделение может кончаться в колонке 0 — тогда последняя
    // строка не входит (иначе закомментируется лишняя).
    int first = cursor.selectionStart();
    int last = cursor.selectionEnd();
    QTextDocument *document = cursor.document();
    if (cursor.hasSelection() && last > first) {
        QTextBlock endBlock = document->findBlock(last);
        if (endBlock.position() == last && endBlock.position() != first) {
            QTextBlock prev = endBlock.previous();
            if (prev.isValid())
                last = prev.position() + prev.length() - 1;
        }
    }

    QVector<QTextBlock> blocks;
    bool allCommented = true;
    for (QTextBlock block = document->findBlock(first); block.isValid(); block = block.next()) {
        if (block.position() > last)
            break;
        blocks.append(block);
        const QString leading = block.text().trimmed();
        if (!leading.isEmpty() && !leading.startsWith(prefix))
            allCommented = false;
    }
    if (blocks.isEmpty())
        return;

    cursor.beginEditBlock();
    // С конца: вставка в начале строки сдвигает позиции всех последующих блоков.
    for (int i = blocks.size() - 1; i >= 0; --i) {
        const QTextBlock block = blocks.at(i);
        const QString text = block.text();
        if (allCommented) {
            // Снимаем: метка идёт после отступа, поэтому ищем её там же.
            const int offset = text.indexOf(prefix);
            if (offset >= 0 && text.left(offset).trimmed().isEmpty()) {
                QTextCursor edit(document);
                edit.setPosition(block.position() + offset);
                edit.setPosition(block.position() + offset + prefix.size(),
                                 QTextCursor::KeepAnchor);
                // Съедаем и один пробел после метки, если он есть.
                if (block.text().size() > offset + prefix.size() &&
                    block.text().at(offset + prefix.size()) == QLatin1Char(' ')) {
                    edit.setPosition(block.position() + offset + prefix.size() + 1,
                                     QTextCursor::KeepAnchor);
                }
                edit.removeSelectedText();
            }
        } else if (!text.trimmed().isEmpty()) {
            int indent = 0;
            while (indent < text.size() && text.at(indent) == QLatin1Char(' '))
                ++indent;
            QTextCursor edit(document);
            edit.setPosition(block.position() + indent);
            edit.insertText(prefix + QLatin1Char(' '));
        }
    }
    cursor.endEditBlock();
}

QVariantList CodeEditorItem::findMatches(const QString &needle, bool caseSensitive) const
{
    QVariantList hits;
    if (needle.isEmpty() || !m_document)
        return hits;
    QTextDocument *document = m_document->textDocument();
    if (!document)
        return hits;

    // Потолок: на файле в сотни тысяч строк по одному символу список станет
    // бесполезен для UI, а построение подсветки — заметно тормозить.
    static constexpr int kMaxHits = 2000;
    const auto flags = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;

    // Запрос с переводом строки QTextDocument::find не находит: он ищет внутри
    // блока, а блоки разделены U+2029. Такой запрос (в поле поиска он
    // недостижим: оно однострочное, но приходит из тестов) обслуживаем прежним
    // способом — по копии текста.
    if (needle.contains(QLatin1Char('\n'))) {
        const QString haystack = document->toPlainText();
        int at = haystack.indexOf(needle, 0, flags);
        while (at >= 0 && hits.size() < kMaxHits) {
            QVariantMap hit;
            hit.insert(QStringLiteral("start"), at);
            hit.insert(QStringLiteral("length"), needle.size());
            hits.append(hit);
            at = haystack.indexOf(needle, at + qMax(1, needle.size()), flags);
        }
        return hits;
    }

    QTextDocument::FindFlags findFlags;
    if (caseSensitive)
        findFlags |= QTextDocument::FindCaseSensitively;

    // Идём курсором по документу, а не по копии текста: прежний вариант брал
    // toPlainText() — копию всего файла на каждый вызов, — а вызов идёт и на
    // каждый символ набора в поле поиска, и на каждую правку документа.
    // Пустой курсор означает «с начала документа»; найденный курсор стоит на
    // конце вхождения, поэтому следующий шаг идёт вперёд.
    QTextCursor cursor;
    while (hits.size() < kMaxHits) {
        cursor = document->find(needle, cursor, findFlags);
        if (cursor.isNull())
            break;
        const int start = cursor.selectionStart();
        const int length = cursor.selectionEnd() - start;
        if (length <= 0)
            break;
        QVariantMap hit;
        hit.insert(QStringLiteral("start"), start);
        hit.insert(QStringLiteral("length"), length);
        hits.append(hit);
    }
    return hits;
}

void CodeEditorItem::highlightMatches(const QString &needle, const QVariantList &hits, int current)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    // Пустой запрос или ни одного вхождения — снимаем прежнюю подсветку: иначе
    // фон остаётся на символах, которые с новым запросом уже не совпадают.
    if (!document || needle.isEmpty() || hits.isEmpty()) {
        clearHighlights();
        return;
    }

    // Прошлая подсветка снимается по своим диапазонам (их помнит
    // m_highlightRanges), а не по всему документу: набор вхождений мог
    // измениться, и старые диапазоны уже не те.
    clearHighlights();

    // У QTextDocument нет ExtraSelection — он есть только у виджета QTextEdit.
    // В QML-сцене подсветку делаем форматом самих символов: QSyntaxHighlighter
    // ставит формат из своего highlightBlock, а мы отдаём документу готовые
    // FormatRange-и, перерисовав нужные блоки вручную через setCharFormat.
    const QColor dim(90, 140, 200, 70);
    const QColor active(90, 140, 200, 170);
    const int last = qMax(0, document->characterCount() - 1);

    m_highlightRanges.reserve(hits.size());
    for (int i = 0; i < hits.size(); ++i) {
        const QVariantMap hit = hits.at(i).toMap();
        const int start = hit.value(QStringLiteral("start")).toInt();
        const int length = hit.value(QStringLiteral("length")).toInt();
        if (length <= 0)
            continue;
        // Документ мог измениться между поиском и подсветкой: позиции за его
        // концом просто отбрасываем, а не падаем в setPosition.
        if (start < 0 || start >= last)
            continue;
        const int end = qMin(start + length, last);

        QTextCursor cursor(document);
        cursor.setPosition(start);
        cursor.setPosition(end, QTextCursor::KeepAnchor);

        QTextCharFormat format;
        format.setBackground(i == current ? active : dim);
        // KeepAnchor + mergeCharFormat: не затирает подсветку синтаксиса,
        // только докидывает фон найденным символам.
        cursor.mergeCharFormat(format);

        m_highlightRanges.append({start, end});
        // mergeCharFormat не сигналит изменения — без этого подсветка не
        // появится до следующей правки текста. Грязными помечаем только блоки,
        // в которые легло вхождение.
        markBlocksDirty(document, start, end);
    }
}

void CodeEditorItem::clearHighlights()
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document || m_highlightRanges.isEmpty()) {
        m_highlightRanges.clear();
        return;
    }

    // Снять фон там, где он был наложен, не трогая цвет букв от подсветки.
    // Выделение всего документа и markContentsDirty по всем блокам были полным
    // проходом по файлу — на каждую смену запроса и на закрытие панели.
    const int last = qMax(0, document->characterCount() - 1);
    for (int i = 0; i < m_highlightRanges.size(); ++i) {
        const int from = qBound(0, m_highlightRanges.at(i).start, last);
        const int to = qBound(from, m_highlightRanges.at(i).end, last);
        if (to <= from)
            continue;
        QTextCursor cursor(document);
        cursor.setPosition(from);
        cursor.setPosition(to, QTextCursor::KeepAnchor);
        QTextCharFormat format;
        // Именно кисть без заливки, а не clearBackground(): mergeCharFormat
        // переносит только заданные свойства, а снятое свойство не задано —
        // фон от этого не снимался (видно в TestCodeEditor::highlightMarksOnlyHits).
        format.setBackground(QBrush(Qt::NoBrush));
        cursor.mergeCharFormat(format);
        // mergeCharFormat не сигналит изменения — просим перерисовать блоки,
        // в которых был фон.
        markBlocksDirty(document, from, to);
    }
    m_highlightRanges.clear();
}

// ── Дифф правки в самом редакторе ────────────────────────────────────
// Фон ставится не символам, а блоку (QTextBlockFormat::background): тогда
// строка подсвечена целиком, даже если она короткая или пустая, а формат
// переезжает на тот же блок при правках выше — пересчитывать диапазоны после
// каждой буквы не нужно.
void CodeEditorItem::setDiffMarks(const QVariantList &marks)
{
    QVector<DiffMark> wanted;
    for (const QVariant &value : marks) {
        const QVariantMap map = value.toMap();
        const int first = map.value(QStringLiteral("firstLine")).toInt();
        int last = map.value(QStringLiteral("lastLine")).toInt();
        if (last < first)
            last = first;
        if (first <= 0)
            continue;
        // Сравнение по строке, а не по индексу-роль: QML присылает его словом.
        const QString kind = map.value(QStringLiteral("kind")).toString();
        wanted.append({first, last, kind == QLatin1String("removed")});
    }
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (document) {
        // Снять фон по прежним диапазонам: список мог не только сузиться, но
        // и сменить участки (кусок откатили — строки сдвинулись).
        for (const DiffMark &mark : m_diffMarks) {
            for (int line = mark.firstLine; line <= mark.lastLine; ++line) {
                QTextBlock block = document->findBlockByNumber(line - 1);
                if (!block.isValid())
                    continue;
                QTextCursor cursor(block);
                QTextBlockFormat format;
                format.setBackground(QBrush(Qt::NoBrush));
                cursor.mergeBlockFormat(format);
                document->markContentsDirty(block.position(), block.length());
            }
        }
    }
    m_diffMarks = wanted;
    paintDiffMarks();
}

void CodeEditorItem::clearDiffMarks()
{
    if (m_diffMarks.isEmpty()) {
        paintDiffMarks();
        return;
    }
    setDiffMarks(QVariantList());
}

int CodeEditorItem::diffMarkCount() const
{
    return int(m_diffMarks.size());
}

void CodeEditorItem::paintDiffMarks()
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document || m_diffMarks.isEmpty())
        return;
    // Тона те же, что у полос файла в дереве (Theme.added/deleted), но сильно
    // погашенные: фон не спорит с буквами, а помечает строку.
    const QColor added(48, 209, 88, 40);
    const QColor removed(255, 66, 69, 40);
    for (const DiffMark &mark : m_diffMarks) {
        const QColor color = mark.removed ? removed : added;
        for (int line = mark.firstLine; line <= mark.lastLine; ++line) {
            QTextBlock block = document->findBlockByNumber(line - 1);
            if (!block.isValid())
                continue;
            QTextCursor cursor(block);
            QTextBlockFormat format;
            format.setBackground(color);
            cursor.mergeBlockFormat(format);
            // mergeBlockFormat не сигналит изменения — без этого фон не
            // появится до следующей правки текста.
            document->markContentsDirty(block.position(), block.length());
        }
    }
}

QVariantMap CodeEditorItem::bracketPairAt(int position) const
{
    QVariantMap result;
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return result;

    const int last = qMax(0, document->characterCount() - 1);
    const int clamped = qBound(0, position, last);
    // Скобка под кареткой — символ справа, а если его нет — слева: так Ctrl+M
    // срабатывает и когда каретка перед скобкой, и когда сразу после неё.
    int at = -1;
    QChar bracket;
    for (int probe : {clamped, clamped - 1}) {
        if (probe < 0 || probe >= last)
            continue;
        const QChar c = document->characterAt(probe);
        if (matchingBracket(c).isNull())
            continue;
        at = probe;
        bracket = c;
        break;
    }
    if (at < 0)
        return result;

    // Считаем ту же пару вглубь: открывающая ищет закрывающую вперёд,
    // закрывающая открывающую — назад. Дерево разбора для этого не нужно.
    const QChar pairChar = matchingBracket(bracket);
    const int step = isOpeningBracket(bracket) ? 1 : -1;
    int depth = 0;
    int match = -1;
    for (int i = at; i >= 0 && i < last; i += step) {
        const QChar c = document->characterAt(i);
        if (c == bracket) {
            ++depth;
        } else if (c == pairChar) {
            --depth;
            if (depth == 0) {
                match = i;
                break;
            }
        }
    }

    result.insert(QStringLiteral("found"), match >= 0);
    result.insert(QStringLiteral("at"), at);
    result.insert(QStringLiteral("match"), match);
    return result;
}

int CodeEditorItem::highlightBracketPair(int position)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return -1;

    const QVariantMap pair = bracketPairAt(position);
    const bool found = pair.value(QStringLiteral("found")).toBool();
    const int first = found ? pair.value(QStringLiteral("at")).toInt() : -1;
    const int second = found ? pair.value(QStringLiteral("match")).toInt() : -1;
    // Пара та же — ни одной правки формата: движение каретки внутри пары
    // не должно перерисовывать даже два символа.
    if (first == m_bracketFirst && second == m_bracketSecond)
        return second;

    clearBracketHighlight();
    // Пару запоминаем ДО покраски: mergeCharFormat и markContentsDirty дают
    // contentsChanged сразу, QML на него спрашивает пару снова — с прежним
    // состоянием она покрасилась бы заново, и так до переполнения стека
    // (ловушка видна, как только пара появляется вставкой из кода).
    m_bracketFirst = first;
    m_bracketSecond = second;
    if (!found)
        return -1;

    const int last = qMax(0, document->characterCount() - 1);
    const QColor mark(120, 180, 255, 90);
    for (int pos : {first, second}) {
        if (pos < 0 || pos >= last)
            continue;
        QTextCursor cursor(document);
        cursor.setPosition(pos);
        cursor.setPosition(pos + 1, QTextCursor::KeepAnchor);
        QTextCharFormat format;
        format.setBackground(mark);
        // mergeCharFormat: фон скобки, а не цвет буквы от подсветки синтаксиса.
        cursor.mergeCharFormat(format);
        markBlocksDirty(document, pos, qMin(pos + 1, last));
    }
    return second;
}

void CodeEditorItem::clearBracketHighlight()
{
    if (m_bracketFirst < 0 && m_bracketSecond < 0)
        return;

    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (document) {
        const int last = qMax(0, document->characterCount() - 1);
        for (int pos : {m_bracketFirst, m_bracketSecond}) {
            if (pos < 0 || pos >= last)
                continue;
            QTextCursor cursor(document);
            cursor.setPosition(pos);
            cursor.setPosition(pos + 1, QTextCursor::KeepAnchor);
            QTextCharFormat format;
            // Кисть без заливки, а не clearBackground(): снятое свойство в
            // mergeCharFormat не задано и фон от этого не снимался.
            format.setBackground(QBrush(Qt::NoBrush));
            cursor.mergeCharFormat(format);
            markBlocksDirty(document, pos, qMin(pos + 1, last));
        }
    }
    m_bracketFirst = -1;
    m_bracketSecond = -1;
}

// ── Вхождения слова под кареткой ──────────────────────────────────────────

QString CodeEditorItem::identifierAt(int position) const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return QString();

    int from = 0;
    int to = 0;
    if (!wordRangeAt(document, position, &from, &to))
        return QString();

    QTextCursor cursor(document);
    cursor.setPosition(from);
    cursor.setPosition(to, QTextCursor::KeepAnchor);
    const QString word = cursor.selectedText();
    // Число — не идентификатор: подсветка всех «1» в файле была бы шумом, а не
    // справкой. Так же и слово с цифры (2x, 0abc): это литерал.
    if (word.isEmpty() || word.at(0).isDigit())
        return QString();
    return word;
}

// Вхождения ищет тот же путь, что у панели поиска (findMatches): своей копии
// текста и своего обхода у подсветки нет. Разница одна — регистр здесь важен:
// «foo» и «Foo» в C++ разные имена.
int CodeEditorItem::highlightOccurrences(const QString &word)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    // Прежняя подсветка снимается всегда: слово могло смениться, а снимать
    // потом чужие диапазоны — значит гасить фон не там.
    clearOccurrenceHighlight();
    if (!document || word.isEmpty())
        return -1;

    const QVariantList hits = findMatches(word, true);
    const int last = qMax(0, document->characterCount() - 1);
    QVector<HighlightRange> ranges;
    ranges.reserve(hits.size());
    for (const QVariant &entry : hits) {
        const QVariantMap hit = entry.toMap();
        const int start = hit.value(QStringLiteral("start")).toInt();
        const int length = hit.value(QStringLiteral("length")).toInt();
        // Документ мог измениться между поиском и подсветкой: позиции за его
        // концом просто отбрасываем, а не падаем в setPosition.
        if (length <= 0 || start < 0 || start >= last)
            continue;
        const int end = qMin(start + length, last);
        if (!wholeWordBounds(document, start, end))
            continue;
        // Уже покрашено поиском или парой скобок — второй фон не кладём: снятие
        // подсветки вхождений иначе стёрло бы чужую.
        if (coveredByOtherHighlight(start, end))
            continue;
        ranges.append({start, end});
    }

    // Тёплый фон, а не синий: синим красит поиск, голубым — пара скобок, и три
    // подсветки одного цвета читались бы как одна. Цвет только фоновый: цвет
    // букв задают правила подсветки и семантические токены сервера (см.
    // semanticFormat в CppHighlighter), а mergeCharFormat незаданные свойства не
    // трогает — фон с ними не спорит.
    paintRanges(ranges, QColor(190, 160, 70, 55));
    m_occurrenceRanges = ranges;
    return int(m_occurrenceRanges.size());
}

int CodeEditorItem::highlightOccurrencesAt(int position)
{
    return highlightOccurrences(identifierAt(position));
}

void CodeEditorItem::clearOccurrenceHighlight()
{
    unpaintRanges(m_occurrenceRanges);
}

int CodeEditorItem::occurrenceCount() const
{
    return int(m_occurrenceRanges.size());
}

// ── Сворачивание по отступу ───────────────────────────────────────────────
// Спрятанная строка: наша метка — нулевая высота при фиксированном типе.
// Больше никто так формат блока не ставит, поэтому отдельного списка диапазонов
// не нужно: состояние живёт в самом документе (см. CodeEditorItem.h).
static bool blockFolded(const QTextBlock &block)
{
    if (!block.isValid())
        return false;
    const QTextBlockFormat format = block.blockFormat();
    return format.lineHeightType() == QTextBlockFormat::FixedHeight && format.lineHeight() <= 0.0;
}

// Колонки отступа в начале строки. Таб доводит до следующего шага — так же,
// как его считают TextEdit и indentPixels.
static int indentColumns(const QString &text, int indentWidth)
{
    int columns = 0;
    for (const QChar c : text) {
        if (c == QLatin1Char(' '))
            ++columns;
        else if (c == QLatin1Char('\t'))
            columns += indentWidth - columns % indentWidth;
        else
            break;
    }
    return columns;
}

// Последняя строка области сворачивания для строки line (с нуля) — всё, что
// глубже её отступа. Пустые строки внутри области в неё входят, а хвостовые —
// нет: иначе свёрнутый блок тянулся бы до следующего кода. -1 — сворачивать
// нечего: строка пустая, следующая не глубже или файл кончился.
static int foldRangeEnd(QTextDocument *document, int indentWidth, int line)
{
    const QTextBlock header = document->findBlockByNumber(line);
    if (!header.isValid() || header.text().trimmed().isEmpty())
        return -1;
    const int base = indentColumns(header.text(), indentWidth);
    int last = -1;
    for (QTextBlock next = header.next(); next.isValid(); next = next.next()) {
        // Спрятанное под нами — уже чужая свёрнутая область: второй диапазон
        // поверх неё ставил бы две метки на одну строку.
        if (blockFolded(next))
            break;
        if (next.text().trimmed().isEmpty())
            continue;
        if (indentColumns(next.text(), indentWidth) <= base)
            break;
        last = next.blockNumber();
    }
    return last;
}

// Гасим символы спрятанной строки. Нулевая высота убирает строку из раскладки,
// но глифы всё равно рисуются выше неё (проверено попиксельно на offscreen-
// сборке с настоящим TextEdit), поэтому текст гасим отдельно — форматом
// раскладки, а не символов: QSyntaxHighlighter перекрашивает символы и стёр бы
// прозрачность, а QTextLayout::setFormats в документ не пишется и undo не
// пачкает.
static void concealBlock(QTextBlock block)
{
    QTextLayout *layout = block.layout();
    if (!layout)
        return;
    if (!blockFolded(block)) {
        if (!layout->formats().isEmpty())
            layout->setFormats({});
        return;
    }
    // Уже погашено: лишний setFormats — перекладывание блока и перерисовка.
    if (layout->formats().size() == 1)
        return;
    QTextLayout::FormatRange range;
    range.start = 0;
    // Без завершающего разделителя блока: он не символ строки.
    range.length = qMax(0, block.length() - 1);
    QTextCharFormat format;
    format.setForeground(Qt::transparent);
    range.format = format;
    layout->setFormats({range});
}

int CodeEditorItem::foldedLineCount() const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return 0;
    int count = 0;
    for (QTextBlock block = document->firstBlock(); block.isValid(); block = block.next()) {
        if (blockFolded(block))
            ++count;
    }
    return count;
}

bool CodeEditorItem::canFoldAtLine(int line) const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document || line <= 0)
        return false;
    const QTextBlock block = document->findBlockByNumber(line - 1);
    if (!block.isValid())
        return false;
    // Каретка в спрятанном или сразу под строкой спрятанное — есть что развернуть.
    if (blockFolded(block) || blockFolded(block.next()))
        return true;
    return foldRangeEnd(document, m_indentWidth, block.blockNumber()) >= 0;
}

bool CodeEditorItem::isFoldedAt(int position) const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return false;
    return blockFolded(document->findBlock(clampPosition(document, position)));
}

bool CodeEditorItem::setLinesFolded(int firstLine, int lastLine, bool folded)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return false;
    const QTextBlock first = document->findBlockByNumber(firstLine);
    const QTextBlock last = document->findBlockByNumber(lastLine);
    if (!first.isValid() || !last.isValid() || last.position() < first.position())
        return false;

    int changed = 0;
    {
        // Правка формата — не правка текста: наружу (LSP, вкладка, снимки) о
        // ней знать нечего, поэтому сигналы CodeDocument на это время молчат.
        // Своё QTextDocument у TextEdit — оно и перерисуется.
        const QSignalBlocker blocker(m_document);
        const bool wasModified = document->isModified();
        // Одна запись undo на всю область: иначе Ctrl+Z отменял бы
        // сворачивание построчно, а не сворачивание целиком.
        QTextCursor group(document);
        group.beginEditBlock();
        for (int line = firstLine; line <= lastLine; ++line) {
            const QTextBlock block = document->findBlockByNumber(line);
            if (!block.isValid())
                break;
            if (blockFolded(block) == folded)
                continue;
            QTextBlockFormat format = block.blockFormat();
            if (folded)
                format.setLineHeight(0, QTextBlockFormat::FixedHeight);
            else
                format.setLineHeight(0, QTextBlockFormat::SingleHeight);
            QTextCursor cursor(block);
            cursor.setBlockFormat(format);
            ++changed;
        }
        group.endEditBlock();
        // Как в applyDocument: свёрнутая строка — это вид, а не набор текста,
        // точку «не сохранено» она ставить не должна.
        document->setModified(wasModified);
        if (changed) {
            const int span = first.position();
            const int length = last.position() + last.length() - span;
            // Сначала погасить символы, потом пометить грязным: иначе перекладка
            // блока сотрёт прозрачность, которую мы только что поставили.
            refreshFolds(span, length);
            markBlocksDirty(document, span, span + length);
        }
    }
    if (!changed)
        return false;
    // Высота текста поехала: Flickable и полоса прокрутки считают её от неё.
    emit contentHeightChanged();
    emit foldsChanged();
    return true;
}

bool CodeEditorItem::unfoldRunAt(int line)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document || line < 0)
        return false;
    QTextBlock first = document->findBlockByNumber(line);
    if (!first.isValid() || !blockFolded(first))
        return false;
    while (blockFolded(first.previous()))
        first = first.previous();
    QTextBlock last = document->findBlockByNumber(line);
    while (blockFolded(last.next()))
        last = last.next();
    return setLinesFolded(first.blockNumber(), last.blockNumber(), false);
}

bool CodeEditorItem::toggleFoldAtLine(int line)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document || line <= 0)
        return false;
    const QTextBlock block = document->findBlockByNumber(line - 1);
    if (!block.isValid())
        return false;
    // Строка уже спрятана (каретка оказалась внутри) или под ней спрятанное —
    // это одна и та же область: разворачиваем её прогон целиком.
    if (blockFolded(block))
        return unfoldRunAt(block.blockNumber());
    if (blockFolded(block.next()))
        return unfoldRunAt(block.blockNumber() + 1);
    const int end = foldRangeEnd(document, m_indentWidth, block.blockNumber());
    if (end < 0)
        return false;
    return setLinesFolded(block.blockNumber() + 1, end, true);
}

bool CodeEditorItem::toggleFold(int position)
{
    if (!m_document)
        return false;
    return toggleFoldAtLine(lineAt(position));
}

int CodeEditorItem::foldAll()
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return 0;
    // Только области верхнего уровня: строки внутри уже спрятаны, и второй
    // проход по ним ничего не добавил бы, а вложенные области — это тот же
    // вопрос «какой отступ считать головой», который свёрнутый блок уже решил.
    int folded = 0;
    const int lines = document->blockCount();
    for (int line = 0; line < lines; ++line) {
        const QTextBlock block = document->findBlockByNumber(line);
        if (!block.isValid() || blockFolded(block))
            continue;
        const int end = foldRangeEnd(document, m_indentWidth, line);
        if (end < 0)
            continue;
        if (setLinesFolded(line + 1, end, true))
            ++folded;
    }
    return folded;
}

int CodeEditorItem::unfoldAll()
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return 0;
    int unfolded = 0;
    const int lines = document->blockCount();
    for (int line = 0; line < lines; ++line) {
        QTextBlock block = document->findBlockByNumber(line);
        if (!block.isValid() || !blockFolded(block))
            continue;
        // Прогон спрятанных строк — одна область: разворачиваем целиком, одной
        // записью undo, как и сворачивали.
        const int start = line;
        while (blockFolded(block.next())) {
            block = block.next();
            ++line;
        }
        if (setLinesFolded(start, line, false))
            ++unfolded;
    }
    return unfolded;
}

bool CodeEditorItem::unfoldAt(int position)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return false;
    const QTextBlock block = document->findBlock(clampPosition(document, position));
    if (!block.isValid() || !blockFolded(block))
        return false;
    return unfoldRunAt(block.blockNumber());
}

int CodeEditorItem::indentStepsAt(int line) const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document || line <= 0)
        return 0;
    const QTextBlock block = document->findBlockByNumber(line - 1);
    if (!block.isValid())
        return 0;
    return indentColumns(block.text(), m_indentWidth) / m_indentWidth;
}

// Цепочка вложенности по отступам — запасная модель закреплённой строки, когда
// у файла нет карты объявлений (editor.stickyScroll.defaultModel: outline, потом
// сворачивание/отступы). Строки выше line с меньшим отступом, от внешней к
// внутренней; пустые строки и одни скобки в цепочку не идут.
QVariantList CodeEditorItem::indentChainAt(int line) const
{
    QVariantList chain;
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document || line <= 1)
        return chain;
    const QTextBlock target = document->findBlockByNumber(line - 1);
    if (!target.isValid())
        return chain;
    int indent = indentColumns(target.text(), m_indentWidth) / m_indentWidth;
    if (indent <= 0)
        return chain;
    // Выше уходим не дальше потолка: файл на сто тысяч строк не должен платить
    // за каждую прокрутку полным проходом до начала.
    const int lowestLine = qMax(1, line - 5000);
    QVector<QVariantMap> reversed;
    for (QTextBlock block = target.previous();
         block.isValid() && block.blockNumber() + 1 >= lowestLine; block = block.previous()) {
        const QString text = block.text();
        const QString trimmed = text.trimmed();
        // Скобка и пустая строка — не заголовок: их пропускаем, не сбивая
        // уровень. Иначе «{» на нулевом отступе обрывал бы цепочку раньше
        // объявления, которое стоит строкой выше.
        if (trimmed.isEmpty() || trimmed == QLatin1String("{") || trimmed == QLatin1String("}"))
            continue;
        const int steps = indentColumns(text, m_indentWidth) / m_indentWidth;
        if (steps >= indent)
            continue;
        indent = steps;
        QVariantMap entry;
        entry.insert(QStringLiteral("line"), block.blockNumber() + 1);
        entry.insert(QStringLiteral("name"), trimmed);
        reversed.append(entry);
        if (indent == 0)
            break;
    }
    for (int i = reversed.size() - 1; i >= 0; --i)
        chain.append(reversed.at(i));
    return chain;
}

void CodeEditorItem::refreshFolds(int position, int length)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return;
    const int last = qMax(0, document->characterCount() - 1);
    const int from = qBound(0, position, last);
    const int to = qBound(from, position + length, last);
    for (QTextBlock block = document->findBlock(from); block.isValid() && block.position() <= to;
         block = block.next())
        concealBlock(block);
}

void CodeEditorItem::onDocumentContentsChange(int position, int removed, int added)
{
    // Перекладка блока стирает прозрачность (это формат раскладки, а не
    // документа) — возвращаем её там, где текст изменился.
    refreshFolds(position, qMax(removed, added));
}

bool CodeEditorItem::coveredByOtherHighlight(int start, int end) const
{
    const auto overlaps = [start, end](const QVector<HighlightRange> &ranges) {
        for (const HighlightRange &range : ranges) {
            if (start < range.end && end > range.start)
                return true;
        }
        return false;
    };
    if (overlaps(m_highlightRanges))
        return true;
    // Пара скобок — два отдельных символа, не диапазоны.
    for (int pos : {m_bracketFirst, m_bracketSecond}) {
        if (start <= pos && pos < end)
            return true;
    }
    return false;
}

void CodeEditorItem::paintRanges(const QVector<HighlightRange> &ranges, const QColor &color)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return;
    const int last = qMax(0, document->characterCount() - 1);
    for (const HighlightRange &range : ranges) {
        const int from = qBound(0, range.start, last);
        const int to = qBound(from, range.end, last);
        if (to <= from)
            continue;
        QTextCursor cursor(document);
        cursor.setPosition(from);
        cursor.setPosition(to, QTextCursor::KeepAnchor);
        QTextCharFormat format;
        format.setBackground(color);
        // mergeCharFormat: докидывает фон и не затирает цвет букв от подсветки
        // синтаксиса и семантических токенов.
        cursor.mergeCharFormat(format);
        // mergeCharFormat не сигналит изменения — без этого подсветка не
        // появится до следующей правки текста.
        markBlocksDirty(document, from, to);
    }
}

void CodeEditorItem::unpaintRanges(QVector<HighlightRange> &ranges)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (document) {
        const int last = qMax(0, document->characterCount() - 1);
        for (const HighlightRange &range : ranges) {
            const int from = qBound(0, range.start, last);
            const int to = qBound(from, range.end, last);
            if (to <= from)
                continue;
            QTextCursor cursor(document);
            cursor.setPosition(from);
            cursor.setPosition(to, QTextCursor::KeepAnchor);
            QTextCharFormat format;
            // Кисть без заливки, а не clearBackground(): снятое свойство в
            // mergeCharFormat не задано, и фон от этого не снимался.
            format.setBackground(QBrush(Qt::NoBrush));
            cursor.mergeCharFormat(format);
            markBlocksDirty(document, from, to);
        }
    }
    // Список чистится в любом случае: его координаты — координаты снятого фона.
    ranges.clear();
}

// ── Мультикурсор ──────────────────────────────────────────────────────────
// Границы слова под позицией — wordRangeAt выше: по ним же ищутся вхождения
// слова под кареткой (Ctrl+Shift+F7).
QVector<CodeEditorItem::Caret> CodeEditorItem::allCarets() const
{
    QVector<Caret> carets;
    // Основная каретка — первой: по ней (и по краям) выбирается опора для
    // столбика и место, дальше которого ищется следующее вхождение.
    carets.append(Caret{m_selEnd, m_selStart});
    carets += m_extraCursors;
    return carets;
}

QVariantList CodeEditorItem::extraCursors() const
{
    QVariantList list;
    for (const Caret &caret : m_extraCursors) {
        list.append(QVariantMap{
            {QStringLiteral("start"), qMin(caret.anchor, caret.position)},
            {QStringLiteral("end"), qMax(caret.anchor, caret.position)},
        });
    }
    return list;
}

bool CodeEditorItem::hasCaret(int from, int to) const
{
    const int low = qMin(from, to);
    const int high = qMax(from, to);
    for (const Caret &caret : allCarets()) {
        if (qMin(caret.anchor, caret.position) == low && qMax(caret.anchor, caret.position) == high)
            return true;
    }
    return false;
}

void CodeEditorItem::normaliseCarets()
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document) {
        m_extraCursors.clear();
        return;
    }
    const int last = qMax(0, document->characterCount() - 1);
    const int primaryFrom = qBound(0, qMin(m_selStart, m_selEnd), last);
    const int primaryTo = qBound(0, qMax(m_selStart, m_selEnd), last);

    QVector<Caret> kept;
    for (Caret caret : m_extraCursors) {
        caret.anchor = qBound(0, caret.anchor, last);
        caret.position = qBound(0, caret.position, last);
        const int from = qMin(caret.anchor, caret.position);
        const int to = qMax(caret.anchor, caret.position);

        // Две каретки в одном месте — это одна правка дважды: текст задвоился
        // бы. Пустая каретка внутри основного выделения тоже лишняя — она там
        // же, где и основная.
        bool overlap = (from == to) ? (primaryFrom < from && from < primaryTo)
                                    : (from < primaryTo && primaryFrom < to);
        for (int i = 0; !overlap && i < kept.size(); ++i) {
            const int keptFrom = qMin(kept.at(i).anchor, kept.at(i).position);
            const int keptTo = qMax(kept.at(i).anchor, kept.at(i).position);
            overlap = (keptFrom == keptTo) ? (keptFrom == from && to == from)
                                           : (from < keptTo && keptFrom < to);
        }
        if (!overlap)
            kept.append(caret);
    }

    std::sort(kept.begin(), kept.end(), [](const Caret &a, const Caret &b) {
        return qMin(a.anchor, a.position) < qMin(b.anchor, b.position);
    });
    m_extraCursors = kept;
}

bool CodeEditorItem::applyAtCarets(const QVector<CaretEdit> &edits)
{
    // На время правки зеркало выделения — наше: TextEdit двигает свою каретку
    // сам, и setSelection() от него не должен ни стирать каретки, ни
    // переписывать то, что мы посчитаем после правки.
    m_editing = true;
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document || edits.isEmpty())
        return false;
    const int last = qMax(0, document->characterCount() - 1);

    QVector<CaretEdit> order = edits;
    for (CaretEdit &edit : order) {
        edit.from = qBound(0, edit.from, last);
        edit.to = qBound(edit.from, edit.to, last);
    }
    // Правки идут от конца текста к началу: смещения уже применённых правок не
    // сдвигают ещё не применённые. Перекрывающиеся (две каретки в одном слове)
    // пропускаем — иначе один символ удалился бы дважды.
    std::sort(order.begin(), order.end(),
              [](const CaretEdit &a, const CaretEdit &b) { return a.from > b.from; });
    QVector<bool> applied(order.size(), false);
    int guard = last;
    for (int i = 0; i < order.size(); ++i) {
        if (order.at(i).to > guard)
            continue;
        applied[i] = true;
        guard = order.at(i).from;
    }

    // Меняет ли что-то текст: «переступить символ» (caretForward) — нет. Пустой
    // блок оставил бы в undo-стеке запись, которая ничего не откатывает, и
    // Ctrl+Z съедал бы нажатие впустую.
    const bool changes = std::any_of(order.cbegin(), order.cend(), [](const CaretEdit &edit) {
        return !edit.text.isEmpty() || edit.to > edit.from;
    });

    QTextCursor cursor(document);
    if (changes)
        cursor.beginEditBlock();
    for (int i = 0; i < order.size(); ++i) {
        if (!applied.at(i))
            continue;
        const CaretEdit &edit = order.at(i);
        cursor.setPosition(edit.from);
        if (edit.to > edit.from)
            cursor.setPosition(edit.to, QTextCursor::KeepAnchor);
        if (edit.text.isEmpty()) {
            if (edit.to > edit.from)
                cursor.removeSelectedText();
        } else {
            cursor.insertText(edit.text);
        }
    }
    if (changes)
        cursor.endEditBlock();

    // Новая каретка каждой правки: конец вставленного текста плюс сдвиг от
    // правок, которые целиком левее (правка правее позицию не двигает).
    QVector<Caret> extras(m_extraCursors.size());
    QVector<bool> hasExtra(m_extraCursors.size(), false);
    int primaryCaret = m_selStart;
    for (int i = 0; i < order.size(); ++i) {
        const CaretEdit &edit = order.at(i);
        int shift = 0;
        for (int j = 0; j < order.size(); ++j) {
            if (j == i || !applied.at(j))
                continue;
            const CaretEdit &other = order.at(j);
            if (other.to <= edit.from)
                shift += other.text.size() - (other.to - other.from);
        }
        // Каретка встаёт за вставленным текстом: текст начинается с from, а не с
        // to — при замене слова (Ctrl+D) to уже за новым текстом. caretForward —
        // случай без вставки: каретка переступает уже стоящий символ.
        const int caret =
            (applied.at(i) ? edit.from + edit.text.size() - qMin(edit.caretBack, edit.text.size()) +
                                 edit.caretForward
                           : edit.from) +
            shift;
        const int anchor = edit.from + shift;
        if (edit.owner < 0) {
            primaryCaret = caret;
        } else if (edit.owner < extras.size()) {
            extras[edit.owner] = Caret{anchor, caret};
            hasExtra[edit.owner] = true;
        }
    }
    // После правки выделения нет — только каретка за вставленным текстом:
    // заменённое слово больше не в рамке (и откат его тоже не выделит).
    m_selStart = primaryCaret;
    m_selEnd = primaryCaret;
    m_editing = false;
    m_extraCursors.clear();
    for (int i = 0; i < extras.size(); ++i) {
        if (hasExtra.at(i))
            m_extraCursors.append(extras.at(i));
    }
    normaliseCarets();
    emit caretsChanged();
    return true;
}

QVector<CodeEditorItem::CaretEdit> CodeEditorItem::caretEdits(const QString &text) const
{
    QVector<CaretEdit> edits;
    CaretEdit primary;
    primary.from = qMin(m_selStart, m_selEnd);
    primary.to = qMax(m_selStart, m_selEnd);
    primary.text = text;
    primary.owner = -1;
    edits.append(primary);
    for (int i = 0; i < m_extraCursors.size(); ++i) {
        const Caret &caret = m_extraCursors.at(i);
        CaretEdit edit;
        edit.from = qMin(caret.anchor, caret.position);
        edit.to = qMax(caret.anchor, caret.position);
        edit.text = text;
        edit.owner = i;
        edits.append(edit);
    }
    return edits;
}

bool CodeEditorItem::insertTextAtCarets(const QString &text)
{
    if (m_extraCursors.isEmpty() || text.isEmpty())
        return false;
    return applyAtCarets(caretEdits(text));
}

bool CodeEditorItem::insertNewlineAtCarets()
{
    if (m_extraCursors.isEmpty())
        return false;
    QVector<CaretEdit> edits;
    const QVector<Caret> carets = allCarets();
    for (int i = 0; i < carets.size(); ++i) {
        const Caret &caret = carets.at(i);
        // Текст Enter считается у каждой каретки до правки: у двух кареток в
        // одном блоке у второй он был бы уже другим.
        const NewlineEdit line = newlineAt(caret.position, caret.anchor);
        CaretEdit edit;
        edit.from = qMin(caret.anchor, caret.position);
        edit.to = qMax(caret.anchor, caret.position);
        edit.text = line.text;
        edit.caretBack = line.caretBack;
        edit.owner = i == 0 ? -1 : i - 1;
        edits.append(edit);
    }
    return applyAtCarets(edits);
}

bool CodeEditorItem::deleteBackwardAtCarets()
{
    if (m_extraCursors.isEmpty())
        return false;
    QVector<CaretEdit> edits;
    const QVector<Caret> carets = allCarets();
    for (int i = 0; i < carets.size(); ++i) {
        const Caret &caret = carets.at(i);
        const int from = qMin(caret.anchor, caret.position);
        const int to = qMax(caret.anchor, caret.position);
        CaretEdit edit;
        // Выделение удаляется целиком, без выделения — символ слева от каретки.
        edit.from = from < to ? from : qMax(0, from - 1);
        edit.to = to;
        edit.owner = i == 0 ? -1 : i - 1;
        edits.append(edit);
    }
    return applyAtCarets(edits);
}

// Backspace между набранной парой (editor.autoClosingDelete): у каретки слева
// открывающая скобка или кавычка, справа — её пара; удаляются обе одной
// записью undo. false — какая-то из кареток в паре не стоит, тогда работает
// обычное удаление: у одной скобка снимается, у другой нет — одна запись undo.
bool CodeEditorItem::deletePairBackwardAtCarets()
{
    if (!m_autoClosingDelete)
        return false;
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return false;
    const int last = qMax(0, document->characterCount() - 1);
    const QVector<Caret> carets = allCarets();
    QVector<CaretEdit> edits;
    for (int i = 0; i < carets.size(); ++i) {
        const Caret &caret = carets.at(i);
        // Выделение — обычное удаление: каретка не «между» символами.
        if (caret.anchor != caret.position)
            return false;
        const int pos = qBound(0, caret.position, last);
        if (pos <= 0 || pos >= last)
            return false;
        const QChar open = document->characterAt(pos - 1);
        const QChar close = document->characterAt(pos);
        const QChar partner = autoclosePartner(open);
        if (partner.isNull() || partner != close)
            return false;
        CaretEdit edit;
        edit.from = pos - 1;
        edit.to = pos + 1;
        edit.owner = i == 0 ? -1 : i - 1;
        edits.append(edit);
    }
    return applyAtCarets(edits);
}

bool CodeEditorItem::deleteForwardAtCarets()
{
    if (m_extraCursors.isEmpty())
        return false;
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return false;
    const int last = qMax(0, document->characterCount() - 1);
    QVector<CaretEdit> edits;
    const QVector<Caret> carets = allCarets();
    for (int i = 0; i < carets.size(); ++i) {
        const Caret &caret = carets.at(i);
        const int from = qMin(caret.anchor, caret.position);
        const int to = qMax(caret.anchor, caret.position);
        CaretEdit edit;
        edit.from = from;
        // Выделение удаляется целиком, иначе — символ справа от каретки.
        edit.to = from < to ? to : qMin(last, from + 1);
        edit.owner = i == 0 ? -1 : i - 1;
        edits.append(edit);
    }
    return applyAtCarets(edits);
}

// Alt+клик. TextEdit обрабатывает щелчок сам и уже увёл каретку на место
// щелчка, поэтому дополнительная каретка ставится туда, где каретка была:
// место щелчка становится основной, прежнее остаётся второй — как в VS Code.
bool CodeEditorItem::addCursorAtPreviousCaret()
{
    if (m_previousCaret < 0)
        return false;
    return addCursorAt(m_previousCaret);
}

bool CodeEditorItem::addCursorAt(int position)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return false;
    const int pos = qBound(0, position, qMax(0, document->characterCount() - 1));
    if (hasCaret(pos, pos))
        return false;
    const QVector<Caret> before = m_extraCursors;
    m_extraCursors.append(Caret{pos, pos});
    normaliseCarets();
    // Нормализация могла выбросить новую каретку (лежит внутри основного
    // выделения) — тогда ничего не изменилось и сигнала не нужно.
    if (m_extraCursors == before)
        return false;
    emit caretsChanged();
    return true;
}

bool CodeEditorItem::addCursorAtLineOffset(int delta)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document || delta == 0)
        return false;
    // Опора — крайняя каретка: повторное нажатие набирает столбик вверх/вниз,
    // а не топчется на одной строке.
    const QVector<Caret> carets = allCarets();
    int reference = 0;
    int referenceLine = lineAt(carets.at(0).position);
    for (int i = 1; i < carets.size(); ++i) {
        const int line = lineAt(carets.at(i).position);
        if ((delta < 0 && line < referenceLine) || (delta > 0 && line > referenceLine)) {
            referenceLine = line;
            reference = i;
        }
    }
    const int column = columnAt(carets.at(reference).position) - 1;
    const int target = referenceLine + delta;
    if (target < 1 || target > document->blockCount())
        return false;
    const QTextBlock block = document->findBlockByNumber(target - 1);
    if (!block.isValid())
        return false;
    // Колонка — в символах, а не в пикселях: табы в чужом файле дадут другое
    // место, чем в VS Code, зато один счёт на всё — тот же, что в статусбаре.
    const int pos = block.position() + qMin(column, qMax(0, block.length() - 1));
    return addCursorAt(pos);
}

bool CodeEditorItem::selectNextOccurrence()
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return false;

    const int from = qMin(m_selStart, m_selEnd);
    const int to = qMax(m_selStart, m_selEnd);

    // Первое нажатие без выделения только выделяет слово под кареткой — так же
    // ведёт себя Ctrl+D в VS Code: правка начинается со второго.
    if (from == to) {
        int wordStart = 0;
        int wordEnd = 0;
        if (!wordRangeAt(document, from, &wordStart, &wordEnd))
            return false;
        m_selStart = wordEnd; // каретка — в конце слова
        m_selEnd = wordStart; // якорь — в начале
        emit caretsChanged();
        return true;
    }

    QTextCursor range(document);
    range.setPosition(from);
    range.setPosition(to, QTextCursor::KeepAnchor);
    const QString needle = range.selectedText();
    if (needle.isEmpty())
        return false;

    // Слово ищем целым словом, любой другой текст — как есть: Ctrl+D на
    // идентификаторе не должен цеплять `foo` внутри `foobar`.
    QTextDocument::FindFlags flags = QTextDocument::FindCaseSensitively;
    if (isWordChar(needle.at(0)) && isWordChar(needle.at(needle.size() - 1)))
        flags |= QTextDocument::FindWholeWords;

    // Искать начинаем после последней каретки: следующее вхождение, а не то,
    // что уже выделено.
    int startAfter = to;
    for (const Caret &caret : allCarets())
        startAfter = qMax(startAfter, qMax(caret.position, caret.anchor));

    const int last = qMax(0, document->characterCount() - 1);
    QTextCursor search(document);
    for (int pass = 0; pass < 2; ++pass) {
        // Второй проход — с начала файла: Ctrl+D идёт по кругу.
        if (pass == 1 && startAfter == 0)
            break;
        search.setPosition(pass == 0 ? qMin(startAfter, last) : 0);
        while (true) {
            const QTextCursor hit = document->find(needle, search, flags);
            if (hit.isNull())
                break;
            if (!hasCaret(hit.selectionStart(), hit.selectionEnd())) {
                m_extraCursors.append(Caret{hit.selectionStart(), hit.selectionEnd()});
                normaliseCarets();
                emit caretsChanged();
                return true;
            }
            // Это вхождение уже выделено — идём дальше от него.
            search.setPosition(hit.selectionEnd());
        }
    }
    return false;
}

void CodeEditorItem::clearExtraCursors()
{
    dropExtraCursors();
}

bool CodeEditorItem::dropExtraCursors()
{
    if (m_extraCursors.isEmpty())
        return false;
    m_extraCursors.clear();
    emit caretsChanged();
    return true;
}

QVariantMap CodeEditorItem::lineColumnAt(int position) const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return {};
    const int clamped = qBound(0, position, qMax(0, document->characterCount() - 1));
    const QTextBlock block = document->findBlock(clamped);
    if (!block.isValid())
        return {};
    return {
        {QStringLiteral("line"), block.blockNumber()},
        {QStringLiteral("character"), clamped - block.position()},
    };
}

bool CodeEditorItem::isUndoAvailable() const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    return document && document->isUndoAvailable();
}

bool CodeEditorItem::isRedoAvailable() const
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    return document && document->isRedoAvailable();
}

// Отмена и повтор через документ, но с одной оговоркой: в стеке undo лежит и
// правка формата (сворачивание), а Qt считает изменённым всё, что двигает стек.
// Если текст до и после один и тот же — это была не правка файла, и точку «не
// сохранено» поднимать не за что. Сверка стоит копии текста, но она только на
// отмене — то есть на действии человека, а не в цикле набора.
static void undoOrRedo(QTextDocument *document, bool undo)
{
    if (!document)
        return;
    const QString before = document->toPlainText();
    const bool wasModified = document->isModified();
    if (undo)
        document->undo();
    else
        document->redo();
    if (document->isModified() != wasModified && document->toPlainText() == before)
        document->setModified(wasModified);
}

void CodeEditorItem::undo()
{
    // Позиции лишних кареток после отката неизвестны: правок могло быть сколько
    // угодно, и каждая двигала текст. Оставлять их на угаданных местах — хуже,
    // чем свернуть до одной.
    dropExtraCursors();
    undoOrRedo(m_document ? m_document->textDocument() : nullptr, true);
}

void CodeEditorItem::redo()
{
    dropExtraCursors();
    undoOrRedo(m_document ? m_document->textDocument() : nullptr, false);
}

void CodeEditorItem::beginUndoBlock()
{
    // QTextDocument не умеет группировать правки через begin/endUndoBlock.
    // Группировка делается на уровне курсора: beginEditBlock()/endEditBlock()
    // схлопывает всё между ними в одну запись undo-стека. Поэтому блок держим
    // открытым на объекте-члене, а не в локальной переменной.
    if (m_undoBlock.isNull())
        return;
    m_undoBlock.beginEditBlock();
    m_undoBlockOpen = true;
}

void CodeEditorItem::endUndoBlock()
{
    if (!m_undoBlockOpen || m_undoBlock.isNull())
        return;
    m_undoBlock.endEditBlock();
    m_undoBlockOpen = false;
}

void CodeEditorItem::applyDocument()
{
    if (!m_sink)
        return;
    // QQuickTextDocument::setTextDocument(nullptr) в Qt 6 роняет приложение:
    // TextEdit внутри дёргает q_textChanged() -> QTextDocument::begin() на нуле.
    // Поэтому nullptr не передаём никогда — держим только реальный документ.
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document) {
        // Документа нет: вкладку закрыли, и CodeDocument уходит в deleteLater().
        // Если оставить sink привязанным к его QTextDocument, то следующий
        // setTextDocument() (открытие любого файла) внутри Qt делает
        // QObject::disconnect от уже освобождённого объекта — SIGSEGV.
        // Уводим sink на пустой «парковочный» документ, живущий вместе с item.
        if (!m_park)
            m_park = new QTextDocument(this);
        if (m_sink->textDocument() != m_park)
            m_sink->setTextDocument(m_park);
        // Документа больше нет — запомненные диапазоны подсветки к нему не вернуть.
        m_highlightRanges.clear();
        return;
    }

    // У QTextDocument по умолчанию documentMargin = 4 px: Qt добавляет его
    // вокруг текста внутри TextEdit. Своего отступа у панели уже хватает
    // (EditorPane: anchors.margins 4), поэтому рамку документа обнуляем —
    // иначе код стоит на 4 px правее и ниже, чем остальной текст в панели,
    // и левое поле выглядит заметно больше верхнего.
    //
    // Но рамка — свойство вёрстки, а QTextDocument считает её правкой формата
    // корневой рамки, поднимает contentsChanged и помечает документ
    // изменённым. Вкладку это делать не должно: человек ничего не правил, а
    // привязка идёт при каждом показе файла — иначе каждый открытый файл
    // получал бы точку «не сохранено» и попадал в снимок сессии как
    // несохранённый. Поэтому правим без undo и возвращаем прежний флаг.
    // Флаг «есть несохранённое» на время привязки: и рамка, и шрифт ниже —
    // правки вёрстки, а изменённым вкладку делает только набор текста.
    const bool wasModified = document->isModified();
    // Правка текста перекладывает блок и стирает прозрачность спрятанных строк
    // (это формат раскладки, а не документа): гасим заново ровно в изменившемся
    // куске. UniqueConnection — applyDocument зовут и повторно, на тот же
    // документ, а второй обработчик делал бы ту же работу дважды.
    connect(document, &QTextDocument::contentsChange, this,
            &CodeEditorItem::onDocumentContentsChange, Qt::UniqueConnection);
    if (document->documentMargin() != 0) {
        const bool undoWasEnabled = document->isUndoRedoEnabled();
        document->setUndoRedoEnabled(false);
        document->setDocumentMargin(0);
        document->setUndoRedoEnabled(undoWasEnabled);
    }

    // Повторный setTextDocument() тем же указателем ОЧИЩАЕТ документ: Qt
    // отвязывает его и оставляет внутри TextEdit пустой. attachTextDocument
    // вызывается дважды (onCompleted и onDocumentChanged), поэтому уже
    // установленный документ не трогаем.
    if (m_sink->textDocument() == document) {
        document->setModified(wasModified);
        return;
    }

    m_sink->setTextDocument(document);
    // У нового документа свои координаты: снимать фон по прежним диапазонам
    // значит чистить чужие символы, а каретки — ставить в чужие места.
    m_highlightRanges.clear();
    m_occurrenceRanges.clear();
    m_bracketFirst = -1;
    m_bracketSecond = -1;
    m_extraCursors.clear();
    // Документ пересоздан: прежние участки правки к нему не относятся, а
    // перерисовать их по номерам строк должна модель обзора правки.
    m_diffMarks.clear();
    // Шрифт задаём ПОСЛЕ привязки: setTextDocument не переносит font() из
    // TextEdit в документ модели, а документ по умолчанию приходит с
    // "Sans Serif". Без этого редактор рисует системным шрифтом.
    applyDocumentFont();
    // Флаг возвращаем последним: шрифт по умолчанию QTextDocument тоже считает
    // правкой (он меняет формат текста без формата), и без этого каждый
    // открытый файл показывал бы точку «не сохранено».
    document->setModified(wasModified);
}
