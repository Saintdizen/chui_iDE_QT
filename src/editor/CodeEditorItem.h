#pragma once

#include <QFont>
#include <QQmlEngine>
#include <QQuickItem>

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
    Q_PROPERTY(int contentWidth READ contentWidth NOTIFY contentWidthChanged)
    // Полная высота текста. Нужна, потому что TextEdit в Flickable больше не
    // растягивается на весь текст: его contentHeight равен видимой области, и
    // Flickable не смог бы долистать до конца (недоскролл).
    Q_PROPERTY(int contentHeight READ contentHeight NOTIFY contentHeightChanged)

public:
    explicit CodeEditorItem(QQuickItem *parent = nullptr);
    ~CodeEditorItem() override;

    CodeDocument *document() const { return m_document; }
    void setDocument(CodeDocument *document);

    int lineCount() const;
    int contentWidth() const;
    int contentHeight() const;

    // Вызывается QML-обёрткой, когда TextEdit создал свой QQuickTextDocument:
    // только тогда есть куда отдать документ модели.
    Q_INVOKABLE void attachTextDocument(QObject *quickDocument);

    // Шрифт, которым TextEdit рисует текст. setTextDocument() НЕ переносит его
    // в документ модели: тот приходит со своим defaultFont ("Sans Serif"), и
    // редактор молча рисует системным шрифтом вместо JetBrains Mono.
    Q_INVOKABLE void setEditorFont(const QFont &font);

signals:
    void documentChanged();
    void lineCountChanged();
    void contentWidthChanged();
    void contentHeightChanged();

private:
    void applyDocument();
    void applyDocumentFont();

    CodeDocument *m_document = nullptr;
    QQuickTextDocument *m_sink = nullptr;
    QFont m_editorFont;
};
