#pragma once

#include <QFont>
#include <QPointer>
#include <QQmlEngine>
#include <QQuickItem>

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
    // contentWidth зависит от его же width, отсюда binding loop.
    Q_PROPERTY(int contentWidth READ contentWidth NOTIFY contentWidthChanged)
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

    // QPointer: документ модели и QQuickTextDocument живут на стороне C++/QML
    // и могут умереть раньше item (закрыли вкладку, TextEdit пересоздали).
    QPointer<CodeDocument> m_document;
    QPointer<QQuickTextDocument> m_sink;
    // Пустой документ-«парковка»: QRTextEdit нельзя оставлять привязанным к
    // QTextDocument, который сейчас удалят (см. applyDocument).
    QTextDocument *m_park = nullptr;
    QFont m_editorFont;
};
