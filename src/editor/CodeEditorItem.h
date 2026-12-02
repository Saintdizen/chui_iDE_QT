#pragma once

#include <QPixmap>
#include <QQmlEngine>
#include <QQuickPaintedItem>

class CodeDocument;
class CodeEditor;

// CodeEditorItem — QML-обёртка вокруг CodeEditor (QPlainTextEdit).
// Рисует виджет в FBO через grab(), чтобы держать один и тот же редактор
// и на QtWidgets, и в Quick.
class CodeEditorItem : public QQuickPaintedItem
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(CodeDocument *document READ document WRITE setDocument NOTIFY documentChanged)
    Q_PROPERTY(int lineCount READ lineCount NOTIFY lineCountChanged)
    Q_PROPERTY(int cursorLine READ cursorLine NOTIFY cursorMoved)
    Q_PROPERTY(int cursorColumn READ cursorColumn NOTIFY cursorMoved)

public:
    explicit CodeEditorItem(QQuickItem *parent = nullptr);
    ~CodeEditorItem() override;

    void paint(QPainter *painter) override;

    CodeDocument *document() const { return m_document; }
    void setDocument(CodeDocument *document);

    int lineCount() const;
    int cursorLine() const { return m_cursorLine; }
    int cursorColumn() const { return m_cursorColumn; }

signals:
    void documentChanged();
    void lineCountChanged();
    void cursorMoved();

protected:
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    void keyPressEvent(QKeyEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private slots:
    void onGrabRequested(const QRect &rect, int dy);
    void onCursorPositionUpdated(int line, int column);

private:
    void resizeEditor();

    CodeDocument *m_document = nullptr;
    CodeEditor *m_editor = nullptr;
    QPixmap m_backing;
    int m_cursorLine = 1;
    int m_cursorColumn = 1;
};
