#include "editor/CodeEditorItem.h"

#include "document/CodeDocument.h"

#include <QQuickTextDocument>
#include <QTextDocument>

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
        return;
    }

    // Повторный setTextDocument() тем же указателем ОЧИЩАЕТ документ: Qt
    // отвязывает его и оставляет внутри TextEdit пустой. attachTextDocument
    // вызывается дважды (onCompleted и onDocumentChanged), поэтому уже
    // установленный документ не трогаем.
    if (m_sink->textDocument() == document)
        return;

    m_sink->setTextDocument(document);
    // Шрифт задаём ПОСЛЕ привязки: setTextDocument не переносит font() из
    // TextEdit в документ модели, а документ по умолчанию приходит с
    // "Sans Serif". Без этого редактор рисует системным шрифтом.
    applyDocumentFont();
}
