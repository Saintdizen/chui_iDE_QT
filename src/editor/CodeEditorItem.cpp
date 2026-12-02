#include "editor/CodeEditorItem.h"

#include <QApplication>

#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QTextCursor>
#include <QWheelEvent>

#include "document/CodeDocument.h"
#include "editor/CodeEditor.h"

CodeEditorItem::CodeEditorItem(QQuickItem *parent)
    : QQuickPaintedItem(parent)
{
    setAcceptedMouseButtons(Qt::AllButtons);
    setFlag(QQuickItem::ItemIsFocusScope, true);
    setFlag(QQuickItem::ItemAcceptsInputMethod, true);
    setFocus(true);

    m_editor = new CodeEditor;
    m_editor->setAttribute(Qt::WA_DontShowOnScreen, true);
    m_editor->resize(800, 600);
    m_editor->show();

    connect(m_editor, &CodeEditor::cursorPositionUpdated,
            this, &CodeEditorItem::onCursorPositionUpdated);
    connect(m_editor, &QPlainTextEdit::updateRequest,
            this, &CodeEditorItem::onGrabRequested);
}

CodeEditorItem::~CodeEditorItem()
{
    delete m_editor;
}

void CodeEditorItem::setDocument(CodeDocument *document)
{
    if (m_document == document)
        return;

    m_document = document;
    if (m_editor)
        m_editor->setDocument(document);

    emit documentChanged();
    emit lineCountChanged();
    update();
}

int CodeEditorItem::lineCount() const
{
    return m_editor ? m_editor->blockCount() : 0;
}

void CodeEditorItem::paint(QPainter *painter)
{
    if (!m_editor)
        return;

    const QSize size = boundingRect().size().toSize();
    if (size.isEmpty())
        return;

    if (m_backing.size() != size)
        m_backing = QPixmap(size);

    m_backing.fill(Qt::transparent);
    m_editor->render(&m_backing);
    painter->drawPixmap(0, 0, m_backing);
}

void CodeEditorItem::onGrabRequested(const QRect &rect, int dy)
{
    Q_UNUSED(rect)
    Q_UNUSED(dy)
    update();
}

void CodeEditorItem::onCursorPositionUpdated(int line, int column)
{
    if (m_cursorLine == line && m_cursorColumn == column)
        return;
    m_cursorLine = line;
    m_cursorColumn = column;
    emit cursorMoved();
}

void CodeEditorItem::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry)
{
    QQuickPaintedItem::geometryChange(newGeometry, oldGeometry);
    resizeEditor();
}

void CodeEditorItem::resizeEditor()
{
    if (!m_editor)
        return;

    const QSize size = boundingRect().size().toSize();
    if (size.isValid() && !size.isEmpty())
        m_editor->resize(size);
    update();
}

void CodeEditorItem::keyPressEvent(QKeyEvent *event)
{
    if (m_editor) {
        QApplication::sendEvent(m_editor, event);
        if (event->isAccepted()) {
            update();
            emit lineCountChanged();
            return;
        }
    }
    QQuickPaintedItem::keyPressEvent(event);
}

void CodeEditorItem::mousePressEvent(QMouseEvent *event)
{
    if (m_editor) {
        QMouseEvent translated(event->type(), event->position(), event->scenePosition(),
                               event->globalPosition(), event->button(), event->buttons(),
                               event->modifiers());
        QApplication::sendEvent(m_editor, &translated);
        update();
    }
    forceActiveFocus();
    event->accept();
}

void CodeEditorItem::mouseMoveEvent(QMouseEvent *event)
{
    if (m_editor) {
        QMouseEvent translated(event->type(), event->position(), event->scenePosition(),
                               event->globalPosition(), event->button(), event->buttons(),
                               event->modifiers());
        QApplication::sendEvent(m_editor, &translated);
        update();
    }
    event->accept();
}

void CodeEditorItem::wheelEvent(QWheelEvent *event)
{
    if (m_editor) {
        QWheelEvent translated(event->position(), event->globalPosition(),
                               event->pixelDelta(), event->angleDelta(),
                               event->buttons(), event->modifiers(),
                               event->phase(), event->inverted());
        QApplication::sendEvent(m_editor, &translated);
        update();
    }
    event->accept();
}
