#include "editor/CodeEditorItem.h"

#include "document/CodeDocument.h"

#include <QFontMetricsF>
#include <QQuickTextDocument>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>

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

CodeEditorItem::CodeEditorItem(QQuickItem *parent)
    : QQuickItem(parent)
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

// Границы слова — те же, что у идентификатора в LSP: [A-Za-z0-9_]. Unicode-буквы
// сюда не входят намеренно: прежний QML-вариант считал так же, а смена границы
// поехала бы по уже набранному префиксу автодополнения.
static bool isWordChar(QChar c)
{
    const ushort u = c.unicode();
    return (u >= '0' && u <= '9') || (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z')
           || u == '_';
}

static bool isOpeningBracket(QChar c)
{
    return c == QLatin1Char('{') || c == QLatin1Char('[') || c == QLatin1Char('(');
}

static bool isClosingBracket(QChar c)
{
    return c == QLatin1Char('}') || c == QLatin1Char(']') || c == QLatin1Char(')');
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
    // У нового документа свои координаты — прежние диапазоны подсветки к нему
    // отношения не имеют.
    m_highlightRanges.clear();

    if (m_document) {
        connect(m_document, &CodeDocument::contentsChanged,
                this, &CodeEditorItem::lineCountChanged);
        connect(m_document, &CodeDocument::contentsChanged,
                this, &CodeEditorItem::contentWidthChanged);
        connect(m_document, &CodeDocument::contentsChanged,
                this, &CodeEditorItem::contentHeightChanged);
        // QTextDocument может быть пересоздан (перечитывание с диска) — тогда
        // мост нужно перепривязать, иначе TextEdit останется на старом.
        connect(m_document, &CodeDocument::textDocumentChanged,
                this, &CodeEditorItem::applyDocument);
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
    document->setDefaultFont(m_editorFont);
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
    const int from = qBound(0, m_selStart, document->characterCount() - 1);
    const int to = qBound(from, m_selEnd, document->characterCount() - 1);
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
    m_selStart = qMax(0, start);
    m_selEnd = qMax(m_selStart, end);
}

void CodeEditorItem::deleteSelectedText()
{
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

void CodeEditorItem::insertNewline()
{
    QTextCursor cursor = editCursor();
    if (cursor.isNull())
        return;

    // Всё считается по блоку каретки: отступ текущей строки, скобка перед
    // кареткой, скобка сразу после неё. Копии всего текста здесь нет.
    const QTextBlock block = cursor.block();
    const QString line = block.text();
    const int inBlock = qBound(0, cursor.position() - block.position(), line.size());

    int indent = 0;
    while (indent < inBlock
           && (line.at(indent) == QLatin1Char(' ') || line.at(indent) == QLatin1Char('\t'))) {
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
    const QString inner = (opens || closesAhead) ? base + step
                          : (closesLine          ? base.mid(m_indentWidth)
                                                 : base);

    QString text = QLatin1Char('\n') + inner;
    if (opens && closesAhead)
        text += QLatin1Char('\n') + base;

    // Одна правка — одна запись в undo-стеке.
    cursor.beginEditBlock();
    cursor.insertText(text);
    if (opens && closesAhead) {
        // Каретку — на «внутреннюю» строку, между скобками.
        cursor.setPosition(cursor.position() - (1 + base.size()));
    }
    cursor.endEditBlock();
    pushCursor(cursor);
}

void CodeEditorItem::surroundSelection(const QString &prefix, const QString &suffix)
{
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
                if (block.text().size() > offset + prefix.size()
                    && block.text().at(offset + prefix.size()) == QLatin1Char(' ')) {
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

void CodeEditorItem::undo()
{
    if (QTextDocument *document = m_document ? m_document->textDocument() : nullptr)
        document->undo();
}

void CodeEditorItem::redo()
{
    if (QTextDocument *document = m_document ? m_document->textDocument() : nullptr)
        document->redo();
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
    if (document->documentMargin() != 0)
        document->setDocumentMargin(0);

    // Повторный setTextDocument() тем же указателем ОЧИЩАЕТ документ: Qt
    // отвязывает его и оставляет внутри TextEdit пустой. attachTextDocument
    // вызывается дважды (onCompleted и onDocumentChanged), поэтому уже
    // установленный документ не трогаем.
    if (m_sink->textDocument() == document)
        return;

    m_sink->setTextDocument(document);
    // У нового документа свои координаты: снимать фон по прежним диапазонам
    // значит чистить чужие символы.
    m_highlightRanges.clear();
    // Шрифт задаём ПОСЛЕ привязки: setTextDocument не переносит font() из
    // TextEdit в документ модели, а документ по умолчанию приходит с
    // "Sans Serif". Без этого редактор рисует системным шрифтом.
    applyDocumentFont();
}
