#pragma once

#include <QPointer>
#include <QPlainTextEdit>

#include "document/CodeDocument.h"
class CppHighlighter;
class LineNumberArea;

// CodeEditor — редактор кода на QPlainTextEdit (QtWidgets).
// Заменяет CodeEditorItem (QQuickPaintedItem + QPlainTextEdit), убирая
// границу C++/QML, на которой терялся документ.
class CodeEditor : public QPlainTextEdit
{
    Q_OBJECT

public:
    explicit CodeEditor(QWidget *parent = nullptr);
    ~CodeEditor() override;

    CodeDocument *codeDocument() const { return m_document; }
    void setDocument(CodeDocument *document);
    // Виджетный документ, общий с CodeDocument (та же память, без копии).
    QTextDocument *textDocument() const { return QPlainTextEdit::document(); }

    int lineNumberAreaWidth() const;
    void lineNumberAreaPaintEvent(QPaintEvent *event);

signals:
    void documentChanged();
    void cursorPositionUpdated(int line, int column);
    void modificationStateChanged(bool modified);

protected:
    void resizeEvent(QResizeEvent *event) override;

private slots:
    void updateLineNumberAreaWidth(int newBlockCount);
    void updateLineNumberArea(const QRect &rect, int dy);
    void onCursorPositionChanged();
    void onTextChanged();
    void onContentsReloaded(const QString &contents);

private:
    void refreshTitleState();

    QPointer<CodeDocument> m_document;
    CppHighlighter *m_highlighter = nullptr;
    LineNumberArea *m_lineNumberArea = nullptr;
    bool m_applyingContents = false;
};

// LineNumberArea — узкая полоса слева, на которой CodeEditor рисует номера строк.
class LineNumberArea : public QWidget
{
public:
    explicit LineNumberArea(CodeEditor *editor) : QWidget(editor), m_editor(editor) {}

    QSize sizeHint() const override { return QSize(m_editor->lineNumberAreaWidth(), 0); }

protected:
    void paintEvent(QPaintEvent *event) override { m_editor->lineNumberAreaPaintEvent(event); }

private:
    CodeEditor *m_editor;
};
