#include "editor/CodeEditor.h"

#include <QPainter>
#include <QTextBlock>
#include <QTextCursor>
#include <QResizeEvent>

#include "document/CodeDocument.h"
#include "editor/CppHighlighter.h"

CodeEditor::CodeEditor(QWidget *parent)
    : QPlainTextEdit(parent)
{
    setLineWrapMode(QPlainTextEdit::NoWrap);
    setFrameShape(QFrame::NoFrame);
    setTabStopDistance(4 * fontMetrics().horizontalAdvance(QLatin1Char(' ')));
    setUndoRedoEnabled(true);

    QFont f = font();
    f.setFamily(QStringLiteral("Monospace"));
    f.setStyleHint(QFont::TypeWriter);
    f.setPointSize(11);
    setFont(f);

    m_lineNumberArea = new LineNumberArea(this);

    connect(this, &QPlainTextEdit::blockCountChanged,
            this, &CodeEditor::updateLineNumberAreaWidth);
    connect(this, &QPlainTextEdit::updateRequest,
            this, &CodeEditor::updateLineNumberArea);
    connect(this, &QPlainTextEdit::cursorPositionChanged,
            this, &CodeEditor::onCursorPositionChanged);
    connect(this, &QPlainTextEdit::textChanged,
            this, &CodeEditor::onTextChanged);

    updateLineNumberAreaWidth(0);
}

CodeEditor::~CodeEditor() = default;

void CodeEditor::setDocument(CodeDocument *document)
{
    if (m_document == document)
        return;

    if (m_document)
        disconnect(m_document, nullptr, this, nullptr);

    m_document = document;

    if (m_document) {
        connect(m_document, &CodeDocument::contentsReloaded,
                this, &CodeEditor::onContentsReloaded);
    }

    // Документ без подсветки бесполезен — пересоздаём её под новый QTextDocument.
    delete m_highlighter;
    m_highlighter = nullptr;

    // Виджет работает с QTextDocument из модели — одна копия текста на двоих,
    // без пересылки содержимого между CodeDocument и QPlainTextEdit.
    QTextDocument *td = m_document ? m_document->textDocument() : new QTextDocument(this);
    if (td->parent() == nullptr)
        td->setParent(this);
    QPlainTextEdit::setDocument(td);

    if (m_document) {
        m_highlighter = new CppHighlighter(td);
        connect(td, &QTextDocument::modificationChanged, this, [this](bool modified) {
            if (!m_applyingContents && m_document)
                m_document->setModified(modified);
            refreshTitleState();
        });
    }

    QPlainTextEdit::document()->setModified(m_document && m_document->isModified());
    emit documentChanged();
    refreshTitleState();
}

void CodeEditor::refreshTitleState()
{
    emit modificationStateChanged(m_document && m_document->isModified());
}

void CodeEditor::onTextChanged()
{
    if (m_applyingContents || !m_document)
        return;

    // Текст уже в общем QTextDocument; модели достаточно узнать о правке.
    m_document->setModified(QPlainTextEdit::document()->isModified());
    refreshTitleState();
}

void CodeEditor::onContentsReloaded(const QString &contents)
{
    if (toPlainText() == contents)
        return;

    // Перечитывание с диска — единственный случай, когда содержимое модели
    // надо перенести в общий документ (правка пользователя идёт в обратную сторону).
    m_applyingContents = true;
    setPlainText(contents);
    QPlainTextEdit::document()->setModified(false);
    m_applyingContents = false;
    refreshTitleState();
}

void CodeEditor::onCursorPositionChanged()
{
    const QTextCursor cur = textCursor();
    const int line = cur.blockNumber() + 1;
    const int col = cur.positionInBlock() + 1;
    emit cursorPositionUpdated(line, col);
}

int CodeEditor::lineNumberAreaWidth() const
{
    int digits = 1;
    int max = qMax(1, blockCount());
    while (max >= 10) {
        max /= 10;
        ++digits;
    }

    const int space = 10 + fontMetrics().horizontalAdvance(QLatin1Char('9')) * digits;
    return space;
}

void CodeEditor::updateLineNumberAreaWidth(int /*newBlockCount*/)
{
    setViewportMargins(lineNumberAreaWidth(), 0, 0, 0);
}

void CodeEditor::updateLineNumberArea(const QRect &rect, int dy)
{
    if (dy)
        m_lineNumberArea->scroll(0, dy);
    else
        m_lineNumberArea->update(0, rect.y(), m_lineNumberArea->width(), rect.height());

    if (rect.contains(viewport()->rect()))
        updateLineNumberAreaWidth(0);
}

void CodeEditor::resizeEvent(QResizeEvent *event)
{
    QPlainTextEdit::resizeEvent(event);

    const QRect cr = contentsRect();
    m_lineNumberArea->setGeometry(
        QRect(cr.left(), cr.top(), lineNumberAreaWidth(), cr.height()));
}

void CodeEditor::lineNumberAreaPaintEvent(QPaintEvent *event)
{
    QPainter painter(m_lineNumberArea);
    painter.fillRect(event->rect(), palette().color(QPalette::AlternateBase));

    QTextBlock block = firstVisibleBlock();
    int blockNumber = block.blockNumber();
    int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
    int bottom = top + qRound(blockBoundingRect(block).height());

    painter.setPen(palette().color(QPalette::Disabled, QPalette::Text));

    while (block.isValid() && top <= event->rect().bottom()) {
        if (block.isVisible() && bottom >= event->rect().top()) {
            const QString number = QString::number(blockNumber + 1);
            painter.drawText(0, top, m_lineNumberArea->width() - 4, fontMetrics().height(),
                             Qt::AlignRight, number);
        }

        block = block.next();
        top = bottom;
        if (!block.isValid())
            break;
        bottom = top + qRound(blockBoundingRect(block).height());
        ++blockNumber;
    }
}
