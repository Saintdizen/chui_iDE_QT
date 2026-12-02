#include "document/CodeDocument.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPlainTextDocumentLayout>
#include <QSaveFile>
#include <QTextDocument>

namespace {
// Текст из документа: без завершающего параграфа-артефакта QTextDocument.
QString textFrom(const QTextDocument *doc)
{
    return doc ? doc->toPlainText() : QString();
}
} // namespace

CodeDocument::CodeDocument(QObject *parent)
    : QObject(parent)
{
    initDocument();
}

void CodeDocument::initDocument()
{
    m_textDocument = new QTextDocument(this);
    // QPlainTextEdit принимает чужой документ только с QPlainTextDocumentLayout;
    // без этого setDocument отказывает и редактор остаётся пустым.
    m_textDocument->setDocumentLayout(new QPlainTextDocumentLayout(m_textDocument));
    connect(m_textDocument, &QTextDocument::contentsChange, this,
            [this](int, int, int) { onTextChanged(); });
}

void CodeDocument::onTextChanged()
{
    if (m_applyingContents)
        return;
    emit contentsChanged();
    setModified(true);
}

CodeDocument::CodeDocument(const QString &filePath, QObject *parent)
    : QObject(parent)
{
    initDocument();
    load(filePath);
}

CodeDocument::~CodeDocument() = default;

int CodeDocument::lineCount() const
{
    return m_textDocument ? m_textDocument->blockCount() : 0;
}

QString CodeDocument::contents() const
{
    return textFrom(m_textDocument);
}

QString CodeDocument::fileName() const
{
    if (!m_displayName.isEmpty())
        return m_displayName;
    if (m_filePath.isEmpty())
        return QStringLiteral("Untitled");
    return QFileInfo(m_filePath).fileName();
}

void CodeDocument::setFileContent(const QString &filePath, const QString &contents)
{
    m_readOnly = !filePath.isEmpty() && !QFileInfo(filePath).isWritable();
    setFilePath(filePath.isEmpty() ? QString() : QFileInfo(filePath).absoluteFilePath());
    setContents(contents);
    setModified(false);
    emit contentsReloaded(contents);
}

void CodeDocument::setDisplayName(const QString &name)
{
    if (m_displayName == name)
        return;
    m_displayName = name;
    emit filePathChanged();
}

QString CodeDocument::title() const
{
    const QString base = fileName();
    return m_modified ? base + QStringLiteral(" •") : base;
}

QUrl CodeDocument::fileUrl() const
{
    return m_filePath.isEmpty() ? QUrl() : QUrl::fromLocalFile(m_filePath);
}

bool CodeDocument::load(const QString &filePath, QString *error)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const QString msg = QStringLiteral("Не удалось открыть %1: %2")
                                .arg(filePath, file.errorString());
        if (error)
            *error = msg;
        return false;
    }

    const QByteArray raw = file.readAll();
    file.close();

    const QString contents = QString::fromUtf8(raw);
    m_readOnly = !QFileInfo(filePath).isWritable();
    setFilePath(QFileInfo(filePath).absoluteFilePath());
    setContents(contents);
    setModified(false);
    emit contentsReloaded(contents);
    return true;
}

bool CodeDocument::save(QString *error)
{
    if (m_filePath.isEmpty()) {
        if (error)
            *error = QStringLiteral("У документа нет пути");
        return false;
    }
    return saveAs(m_filePath, error);
}

bool CodeDocument::saveAs(const QString &filePath, QString *error)
{
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        const QString msg = QStringLiteral("Не удалось записать %1: %2")
                                .arg(filePath, file.errorString());
        if (error)
            *error = msg;
        emit saveFailed(msg);
        return false;
    }

    const QByteArray data = contents().toUtf8();
    if (file.write(data) != data.size()) {
        const QString msg = QStringLiteral("Ошибка записи %1").arg(filePath);
        if (error)
            *error = msg;
        file.cancelWriting();
        emit saveFailed(msg);
        return false;
    }
    if (!file.commit()) {
        const QString msg = QStringLiteral("Ошибка сохранения %1: %2")
                                .arg(filePath, file.errorString());
        if (error)
            *error = msg;
        emit saveFailed(msg);
        return false;
    }

    setFilePath(QFileInfo(filePath).absoluteFilePath());
    setModified(false);
    emit saved();
    return true;
}

void CodeDocument::reload()
{
    if (!m_filePath.isEmpty())
        load(m_filePath);
}

void CodeDocument::setModified(bool modified)
{
    if (m_modified == modified)
        return;
    m_modified = modified;
    emit modifiedChanged();
    emit modificationChanged(modified);
}

void CodeDocument::setContents(const QString &contents)
{
    if (!m_textDocument || textFrom(m_textDocument) == contents)
        return;
    // Правка пришла извне: не считаем её действием пользователя —
    // иначе reload пометит документ изменённым.
    m_applyingContents = true;
    m_textDocument->setPlainText(contents);
    m_applyingContents = false;
    emit contentsChanged();
}

void CodeDocument::setFilePath(const QString &path)
{
    if (m_filePath == path)
        return;
    m_filePath = path;
    emit filePathChanged();
}
