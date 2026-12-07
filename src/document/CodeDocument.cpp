#include "document/CodeDocument.h"

#include "ast/AstTokens.h"
#include "editor/CppHighlighter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTimer>

namespace {
// Текст из документа: без завершающего параграфа-артефакта QTextDocument.
QString textFrom(const QTextDocument *doc)
{
    return doc ? doc->toPlainText() : QString();
}

// Потолок открытия: редактор правит текст, а не данные. Файл в десятки
// мегабайт — это OOM на QTextDocument и минуты раскраски (AST + LSP); честный
// отказ лучше зависшего окна.
constexpr qint64 kMaxOpenBytes = 16 * 1024 * 1024;
// Столько первых байт смотрим на NUL: бинарник в редакторе — мусор из U+FFFD,
// а Ctrl+S превращает его в настоящую порчу файла.
constexpr int kBinaryProbeBytes = 8192;
} // namespace

CodeDocument::CodeDocument(QObject *parent)
    : QObject(parent)
{
    initDocument();
}

void CodeDocument::initDocument()
{
    m_textDocument = new QTextDocument(this);
    // Оставляем стандартный QTextDocumentLayout: с ним работает QML TextEdit.
    // QPlainTextDocumentLayout подходит только QPlainTextEdit — QQuickTextEdit
    // на нём падает в updatePaintNode (QTextFrame::begin() на чужих фреймах).
    connect(m_textDocument, &QTextDocument::contentsChange, this,
            [this](int position, int removed, int added) {
                if (m_applyingContents) {
                    onTextChanged();
                    scheduleSyntaxParse();
                    return;
                }
                // Смена формата тоже приходит этим сигналом, но текста не
                // меняет: для языкового сервера такая «правка» пустая.
                if (removed == 0 && added == 0) {
                    onTextChanged();
                    return;
                }
                // Новый текст уже в документе, поэтому вставленный кусок берём
                // из него самого. Граница блока внутри QTextDocument — U+2029,
                // а в тексте файла и в LSP — '\n'.
                QString inserted;
                if (added > 0) {
                    // Границы зажимаем по последней допустимой позиции: при
                    // загрузке файла в документ added равен всей длине, и
                    // position + added попадает на characterCount(), то есть на
                    // единицу дальше конца. Без зажима Qt пишет в лог
                    // «QTextCursor::setPosition: Position N out of range».
                    const int last = qMax(0, m_textDocument->characterCount() - 1);
                    QTextCursor cursor(m_textDocument);
                    cursor.setPosition(qBound(0, position, last));
                    cursor.setPosition(qBound(0, position + added, last),
                                       QTextCursor::KeepAnchor);
                    inserted = cursor.selection().toPlainText();
                    inserted.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
                }
                emit contentsEdited(position, removed, inserted);
                onTextChanged();
                scheduleSyntaxParse();
            });
    // Модифицированность считает сам документ: только он знает про откат undo
    // назад к сохранённому состоянию. Ручной флаг оставался включённым после undo.
    connect(m_textDocument, &QTextDocument::modificationChanged, this,
            [this](bool modified) {
                if (!m_applyingContents)
                    setModified(modified);
            });
    // Подсветка C/C++ живёт вместе с документом (parent = документ). Указатель
    // нужен снаружи: на неё же накладываются семантические токены LSP.
    // Второй QSyntaxHighlighter на том же документе перетирал бы форматы
    // первого, поэтому слой один, а источников цвета два.
    m_highlighter = new CppHighlighter(m_textDocument);

    // Дерево разбора пересобирается после паузы в наборе: подсветка по AST
    // краскает документ целиком, и на каждый символ это была бы лишняя работа.
    m_syntaxTimer = new QTimer(this);
    m_syntaxTimer->setSingleShot(true);
    m_syntaxTimer->setInterval(150);
    connect(m_syntaxTimer, &QTimer::timeout, this, &CodeDocument::reparseSyntax);
}

void CodeDocument::scheduleSyntaxParse(int delayMs)
{
    if (!m_syntaxTimer || !m_highlighter)
        return;
    m_syntaxTimer->start(qMax(0, delayMs));
}

void CodeDocument::reparseSyntax()
{
    if (!m_highlighter || !m_textDocument)
        return;
    const QString ext = QFileInfo(m_filePath).suffix().toLower();
    if (!Ast::supports(ext)) {
        // Грамматики нет (Markdown, TypeScript, «Безымянный») — остаются
        // правила-регексы.
        m_astSession.reset();
        m_highlighter->clearAstTokens();
        return;
    }
    // Через Session документа, а не разовым Ast::tokens: прошлое дерево
    // позволяет пересобрать только затронутые правкой поддеревья.
    if (!m_astSession)
        m_astSession = std::make_unique<Ast::Session>();
    m_highlighter->setAstTokens(m_astSession->tokens(ext, textFrom(m_textDocument)));
}

void CodeDocument::onTextChanged()
{
    if (m_applyingContents)
        return;
    emit contentsChanged();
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
    // Содержимое пришло готовым: ни BOM, ни CRLF в нём уже нет.
    m_crlf = false;
    m_bom = false;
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

bool CodeDocument::readDiskContents(const QString &filePath, QString *contents, QString *error)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("Не удалось открыть %1: %2").arg(filePath, file.errorString());
        return false;
    }
    if (file.size() > kMaxOpenBytes) {
        if (error)
            *error = QStringLiteral("%1 не открыт: %2 МБ больше потолка %3 МБ")
                         .arg(filePath)
                         .arg(double(file.size()) / (1024.0 * 1024.0), 0, 'f', 1)
                         .arg(kMaxOpenBytes / (1024 * 1024));
        return false;
    }

    QByteArray raw = file.readAll();
    file.close();

    // Проверка до декодирования: NUL в текстовом файле не встречается, а
    // fromUtf8 на бинарнике даёт нечитаемые U+FFFD, которые легко сохранить
    // обратно поверх файла.
    if (raw.left(kBinaryProbeBytes).contains('\0')) {
        if (error)
            *error = QStringLiteral("%1 не открыт: похоже на двоичный файл").arg(filePath);
        return false;
    }

    // BOM иначе попадает в текст документа первым невидимым символом, но
    // помним его: сохранение вернёт байты на место.
    const bool hadBom = raw.startsWith("\xEF\xBB\xBF");
    if (hadBom)
        raw.remove(0, 3);

    m_bom = hadBom;
    m_crlf = raw.contains("\r\n");
    QString text = QString::fromUtf8(raw);
    if (m_crlf)
        text.remove(QLatin1Char('\r'));
    if (contents)
        *contents = text;
    return true;
}

bool CodeDocument::load(const QString &filePath, QString *error)
{
    QString contents;
    if (!readDiskContents(filePath, &contents, error))
        return false;

    m_readOnly = !QFileInfo(filePath).isWritable();
    setFilePath(QFileInfo(filePath).absoluteFilePath());
    setContents(contents);
    m_textDocument->setModified(false);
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
    if (!file.open(QIODevice::WriteOnly)) {
        const QString msg = QStringLiteral("Не удалось записать %1: %2")
                                .arg(filePath, file.errorString());
        if (error)
            *error = msg;
        emit saveFailed(msg);
        return false;
    }

    QByteArray data = contents().toUtf8();
    if (m_crlf)
        data.replace('\n', "\r\n");
    // BOM возвращаем: файл был с ним, а меняли мы текст, а не кодировку.
    if (m_bom)
        data.prepend("\xEF\xBB\xBF");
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

    // У бывшего «Безымянного» заголовок теперь берётся из пути.
    m_displayName.clear();
    m_readOnly = !QFileInfo(filePath).isWritable();
    setFilePath(QFileInfo(filePath).absoluteFilePath());
    m_textDocument->setModified(false);
    setModified(false);
    emit saved();
    return true;
}

void CodeDocument::reload()
{
    if (!m_filePath.isEmpty())
        load(m_filePath);
}

bool CodeDocument::reloadIfChanged(QString *error)
{
    if (m_filePath.isEmpty())
        return false;
    QString contents;
    QString why;
    if (!readDiskContents(m_filePath, &contents, &why)) {
        if (error)
            *error = why;
        return false;
    }
    // Сравниваем уже нормализованный текст: собственное сохранение (QSaveFile)
    // тоже поднимает fileChanged, и безусловное перечитывание сбрасывало бы
    // undo и положение каретки после каждого Ctrl+S.
    if (contents == this->contents())
        return false;

    m_readOnly = !QFileInfo(m_filePath).isWritable();
    setContents(contents);
    m_textDocument->setModified(false);
    setModified(false);
    emit contentsReloaded(contents);
    return true;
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
    // Расширение могло смениться («Сохранить как…»): у нового языка может не
    // быть грамматики, и слой токенов надо снять или пересобрать.
    scheduleSyntaxParse(0);
}
