#include "app/EditReviewModel.h"

#include "document/CodeDocument.h"
#include "document/LineDiff.h"

#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>

namespace {

// Текст снимка лежит байтами с диска (BOM и CRLF как были), а буфер вкладки —
// всегда без них: сравнение иначе увидело бы отличия в каждой строке.
QString normalised(QString text)
{
    if (text.startsWith(QChar(0xFEFF)))
        text.remove(0, 1);
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    return text;
}

} // namespace

EditReviewModel::EditReviewModel(QObject *parent) : QObject(parent)
{
    // Пересчёт участков после правки буфера: набор в редакторе иначе гонял бы
    // LineDiff по всему файлу на каждую букву.
    m_rebuildTimer.setSingleShot(true);
    m_rebuildTimer.setInterval(250);
    connect(&m_rebuildTimer, &QTimer::timeout, this, [this] { rebuild(); });
}

bool EditReviewModel::active() const
{
    return m_document && !m_hunks.isEmpty();
}

int EditReviewModel::pendingCount() const
{
    int pending = 0;
    for (const Hunk &hunk : m_hunks) {
        if (!hunk.accepted)
            ++pending;
    }
    return pending;
}

int EditReviewModel::currentLine() const
{
    if (m_current < 0 || m_current >= m_hunks.size())
        return 0;
    return m_hunks.at(m_current).line();
}

QVariantMap EditReviewModel::current() const
{
    QVariantMap map;
    if (m_current < 0 || m_current >= m_hunks.size())
        return map;
    const Hunk &hunk = m_hunks.at(m_current);
    map.insert(QStringLiteral("index"), m_current);
    map.insert(QStringLiteral("oldFirst"), hunk.oldFirst);
    map.insert(QStringLiteral("oldLast"), hunk.oldLast);
    map.insert(QStringLiteral("newFirst"), hunk.newFirst);
    map.insert(QStringLiteral("newLast"), hunk.newLast);
    map.insert(QStringLiteral("oldText"), hunk.oldLines.join(QLatin1Char('\n')));
    map.insert(QStringLiteral("newText"), hunk.newLines.join(QLatin1Char('\n')));
    map.insert(QStringLiteral("state"),
               hunk.accepted ? QStringLiteral("accepted") : QStringLiteral("pending"));
    map.insert(QStringLiteral("line"), hunk.line());
    const int from = hunk.newFirst > 0 ? hunk.newFirst : hunk.line();
    const int to = hunk.newLast > 0 ? hunk.newLast : from;
    map.insert(QStringLiteral("label"),
               QStringLiteral("участок %1 из %2 · строки %3–%4")
                   .arg(m_current + 1)
                   .arg(m_hunks.size())
                   .arg(from)
                   .arg(to));
    return map;
}

QVariantList EditReviewModel::marks() const
{
    QVariantList list;
    for (const Hunk &hunk : m_hunks) {
        // Принятый участок в файле уже остаётся — его не красим: подсветка
        // отвечает на вопрос «что ещё решать».
        if (hunk.accepted)
            continue;
        if (hunk.newCount() > 0) {
            list.append(QVariantMap{{QStringLiteral("firstLine"), hunk.newFirst},
                                    {QStringLiteral("lastLine"), hunk.newLast},
                                    {QStringLiteral("kind"), QStringLiteral("added")}});
        } else {
            // Строк, которых агент не оставил, в буфере нет — красим строку,
            // перед которой стоял удалённый кусок: место правки видно.
            list.append(QVariantMap{{QStringLiteral("firstLine"), qMax(1, hunk.newAt)},
                                    {QStringLiteral("lastLine"), qMax(1, hunk.newAt)},
                                    {QStringLiteral("kind"), QStringLiteral("removed")}});
        }
    }
    return list;
}

void EditReviewModel::setShowBefore(bool before)
{
    if (m_showBefore == before)
        return;
    m_showBefore = before;
    emit showBeforeChanged();
}

bool EditReviewModel::toggleBefore()
{
    setShowBefore(!m_showBefore);
    return m_showBefore;
}

QString EditReviewModel::note() const
{
    if (!m_document)
        return QString();
    if (m_hunks.isEmpty())
        return QStringLiteral("%1: в буфере ровно то, что было до правки").arg(m_path);
    const int pending = pendingCount();
    if (pending == 0)
        return QStringLiteral("%1 · правка оставлена целиком").arg(m_path);
    return QStringLiteral("%1 · правка агента: участков %2, решено %3")
        .arg(m_path)
        .arg(m_hunks.size())
        .arg(m_hunks.size() - pending);
}

void EditReviewModel::openFor(CodeDocument *document, const QString &relativePath, const QString &before)
{
    // Прошлый документ (если был) больше не наш: его правки обзор не касаются.
    if (m_document)
        disconnect(m_document, nullptr, this, nullptr);
    m_rebuildTimer.stop();
    m_document = document;
    m_path = relativePath;
    m_before = normalised(before);
    m_accepted.clear();
    m_current = -1;
    m_showBefore = false;
    if (m_document) {
        // Правка буфера — своя (откат куска) или чужая (человек поправил) —
        // меняет участки: пересчитываем по паузе.
        connect(m_document, &CodeDocument::contentsEdited, this,
                [this] { scheduleRebuild(); });
        // Правку агента вкладка узнаёт не правкой буфера, а перечитыванием с
        // диска (contentsReloaded): файл уже нов, а текста в документе ещё
        // старый. Без этой связи обзор, открытый до перечитывания, так и
        // остался бы пустым, а плашка — невидимой.
        connect(m_document, &CodeDocument::contentsReloaded, this, [this] { scheduleRebuild(); });
    }
    rebuild();
    emit showBeforeChanged();
}

void EditReviewModel::clear()
{
    if (m_document)
        disconnect(m_document, nullptr, this, nullptr);
    m_rebuildTimer.stop();
    m_document = nullptr;
    m_path.clear();
    m_before.clear();
    m_accepted.clear();
    m_hunks.clear();
    m_current = -1;
    m_showBefore = false;
    emit showBeforeChanged();
    emit currentChanged();
    emit changed();
}

void EditReviewModel::scheduleRebuild()
{
    if (!m_document)
        return;
    m_rebuildTimer.start();
}

void EditReviewModel::setCurrent(int index)
{
    if (index < -1 || index >= m_hunks.size())
        index = m_hunks.isEmpty() ? -1 : 0;
    if (m_current == index)
        return;
    m_current = index;
    emit currentChanged();
}

void EditReviewModel::rebuild()
{
    if (!m_document) {
        setHunks({});
        return;
    }
    const QString after = m_document->contents();
    const LineDiff::Result result = LineDiff::compare(m_before, after, 0);
    if (result.identical) {
        setHunks({});
        return;
    }

    QVector<Hunk> hunks;
    Hunk current;
    bool open = false;
    // Сдвиг «новых» строк относительно старых после уже пройденных участков:
    // по нему считается место вставки у чистого удаления (новых строк у него
    // нет, а куда их возвращать — неоткуда взять, кроме счёта).
    int shift = 0;
    auto finish = [&] {
        if (!open)
            return;
        const int oldCount = current.oldCount();
        current.newAt = current.newFirst > 0 ? 0 : current.oldFirst + shift;
        shift += current.newCount() - oldCount;
        hunks.append(current);
        current = Hunk();
        open = false;
    };
    for (const LineDiff::Row &row : result.rows) {
        if (row.kind == LineDiff::Kind::Hunk) {
            finish();
            open = true;
            continue;
        }
        if (row.kind == LineDiff::Kind::Note || row.kind == LineDiff::Kind::Context)
            continue;
        if (!open)
            continue;
        if (row.kind == LineDiff::Kind::Removed) {
            if (current.oldFirst == 0)
                current.oldFirst = row.oldLine;
            current.oldLast = row.oldLine;
            current.oldLines.append(row.text);
        } else if (row.kind == LineDiff::Kind::Added) {
            if (current.newFirst == 0)
                current.newFirst = row.newLine;
            current.newLast = row.newLine;
            current.newLines.append(row.text);
        }
    }
    finish();
    setHunks(hunks);
}

void EditReviewModel::setHunks(QVector<Hunk> hunks)
{
    // Память о принятых — по старым строкам участка: номера новых строк после
    // отката соседа сдвигаются, а старые — его лицо.
    for (Hunk &hunk : hunks)
        hunk.accepted = m_accepted.contains(hunk.key());
    m_hunks = hunks;
    if (m_hunks.isEmpty()) {
        m_current = -1;
    } else if (m_current < 0 || m_current >= m_hunks.size()) {
        m_current = 0;
    }
    // Принятые всех участков — решать больше нечего: обзор закрывается сам, а
    // подсветка в редакторе гаснет вместе с ним.
    if (!m_hunks.isEmpty() && pendingCount() == 0) {
        m_hunks.clear();
        m_current = -1;
    }
    emit currentChanged();
    emit changed();
}

bool EditReviewModel::select(int index)
{
    if (index < 0 || index >= m_hunks.size())
        return false;
    setCurrent(index);
    return true;
}

bool EditReviewModel::next()
{
    if (m_hunks.size() < 2)
        return false;
    setCurrent((m_current + 1) % m_hunks.size());
    return true;
}

bool EditReviewModel::prev()
{
    if (m_hunks.size() < 2)
        return false;
    setCurrent((m_current - 1 + m_hunks.size()) % m_hunks.size());
    return true;
}

QString EditReviewModel::revertHunk(const Hunk &hunk)
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return QStringLiteral("документ уже закрыт");
    if (m_document->isReadOnly())
        return QStringLiteral("файл только для чтения");

    const int lineCount = document->blockCount();
    int from = -1;
    int to = -1;
    bool hadNewline = false;
    if (hunk.newFirst > 0) {
        const QTextBlock first = document->findBlockByNumber(hunk.newFirst - 1);
        const QTextBlock last = document->findBlockByNumber(hunk.newLast - 1);
        if (!first.isValid() || !last.isValid())
            return QStringLiteral("строки участка уже уехали: пересчитай обзор");
        from = first.position();
        to = qMin(last.position() + last.length(), document->characterCount() - 1);
        QTextCursor probe(document);
        probe.setPosition(from);
        probe.setPosition(to, QTextCursor::KeepAnchor);
        hadNewline = probe.selectedText().endsWith(QChar::ParagraphSeparator);
    } else {
        // Чистое удаление: возвращаем строки туда, откуда они ушли.
        int at = qMax(1, hunk.newAt);
        if (at <= lineCount) {
            from = document->findBlockByNumber(at - 1).position();
            to = from;
            hadNewline = true;
        } else {
            from = qMax(0, document->characterCount() - 1);
            to = from;
            // Файл кончается переводом строки — значит последний блок пуст, и
            // старые строки встают на его место, а не после лишнего \n.
            const QTextBlock lastBlock = document->lastBlock();
            hadNewline = !lastBlock.text().isEmpty();
        }
    }
    if (from < 0 || to < from)
        return QStringLiteral("не нашлось места для возврата участка");

    QString insert = hunk.oldLines.join(QLatin1Char('\n'));
    if (hunk.newFirst == 0 && hunk.newAt > lineCount) {
        // В конец файла: сначала отделяем новую строку от последней.
        if (!insert.isEmpty() && hadNewline)
            insert.prepend(QLatin1Char('\n'));
    } else if (!insert.isEmpty() && hadNewline) {
        insert += QLatin1Char('\n');
    }
    if (insert.isEmpty() && hunk.newFirst == 0)
        return QStringLiteral("возвращать нечего");

    insert.replace(QLatin1Char('\n'), QChar::ParagraphSeparator);
    QTextCursor cursor(document);
    cursor.setPosition(from);
    cursor.setPosition(to, QTextCursor::KeepAnchor);
    cursor.beginEditBlock();
    cursor.insertText(insert);
    cursor.endEditBlock();
    return QString();
}

QString EditReviewModel::revert(int index)
{
    if (index < 0 || index >= m_hunks.size())
        return QString();
    const Hunk hunk = m_hunks.at(index);
    const QString error = revertHunk(hunk);
    if (!error.isEmpty())
        return error;
    // Откат — правка буфера: сигнал contentsEdited уже запросил пересчёт по
    // паузе, а показывать надо сразу, не дожидаясь её.
    m_rebuildTimer.stop();
    rebuild();
    return QString();
}

QString EditReviewModel::accept(int index)
{
    if (index < 0 || index >= m_hunks.size())
        return QString();
    const QString key = m_hunks.at(index).key();
    if (!m_accepted.contains(key))
        m_accepted.append(key);
    m_hunks[index].accepted = true;
    // Текущим становится следующий нерешённый: человек идёт по списку сверху
    // вниз, и после решения ему нужен тот, что ниже.
    const int count = m_hunks.size();
    int nextIndex = -1;
    for (int step = 1; step <= count; ++step) {
        const int candidate = (index + step) % count;
        if (!m_hunks.at(candidate).accepted) {
            nextIndex = candidate;
            break;
        }
    }
    if (nextIndex < 0) {
        m_hunks.clear();
        m_current = -1;
    } else {
        m_current = nextIndex;
    }
    emit currentChanged();
    emit changed();
    return QString();
}

QString EditReviewModel::acceptAll()
{
    if (m_hunks.isEmpty())
        return QString();
    for (const Hunk &hunk : m_hunks) {
        if (!m_accepted.contains(hunk.key()))
            m_accepted.append(hunk.key());
    }
    m_hunks.clear();
    m_current = -1;
    emit currentChanged();
    emit changed();
    return QStringLiteral("правка %1 оставлена целиком").arg(m_path);
}

QString EditReviewModel::revertAll()
{
    QTextDocument *document = m_document ? m_document->textDocument() : nullptr;
    if (!document)
        return QStringLiteral("документ уже закрыт");
    if (m_document->isReadOnly())
        return QStringLiteral("файл только для чтения");
    if (document->toPlainText() == m_before) {
        clear();
        return QStringLiteral("%1 уже такой: правки в нём нет").arg(m_path);
    }
    QString text = m_before;
    text.replace(QLatin1Char('\n'), QChar::ParagraphSeparator);
    QTextCursor cursor(document);
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    cursor.insertText(text);
    cursor.endEditBlock();
    clear();
    return QStringLiteral("%1 вернул как было в буфере").arg(m_path);
}

void EditReviewModel::close()
{
    clear();
}
