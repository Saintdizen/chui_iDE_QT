#include "lsp/DiagnosticsModel.h"

#include "project/ProjectPath.h"

#include <QDir>

#include <algorithm>

DiagnosticsModel::DiagnosticsModel(QObject *parent)
    : QAbstractListModel(parent)
{
}

int DiagnosticsModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return int(m_entries.size());
}

QVariant DiagnosticsModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_entries.size())
        return {};

    const Entry &entry = m_entries.at(index.row());
    switch (role) {
    case FileRole:
        // От корня: в панели нужен короткий путь, а не абсолютный.
        return m_root.isEmpty() ? entry.path : QDir(m_root).relativeFilePath(entry.path);
    case PathRole:
        return entry.path;
    case LineRole:
        return entry.line;
    case ColumnRole:
        return entry.column;
    case EndLineRole:
        return entry.endLine;
    case EndCharacterRole:
        return entry.endCharacter;
    case SeverityRole:
        return entry.severity;
    case MessageRole:
        return entry.message;
    case SourceRole:
        return entry.source;
    default:
        return {};
    }
}

QHash<int, QByteArray> DiagnosticsModel::roleNames() const
{
    return {
        {FileRole, QByteArrayLiteral("file")},
        {PathRole, QByteArrayLiteral("path")},
        {LineRole, QByteArrayLiteral("line")},
        {ColumnRole, QByteArrayLiteral("column")},
        {EndLineRole, QByteArrayLiteral("endLine")},
        {EndCharacterRole, QByteArrayLiteral("endCharacter")},
        {SeverityRole, QByteArrayLiteral("severity")},
        {MessageRole, QByteArrayLiteral("message")},
        {SourceRole, QByteArrayLiteral("source")},
    };
}

void DiagnosticsModel::setRootPath(const QString &path)
{
    const QString clean = path.isEmpty() ? QString() : QDir(path).absolutePath();
    if (clean == m_root)
        return;
    m_root = clean;
    emit rootPathChanged();
    // Показ пути считается на лету, но модель всё равно сбрасываем: файлы
    // прежнего корня к новому проекту отношения не имеют.
    clearAll();
}

void DiagnosticsModel::setFileDiagnostics(const QString &path, const QVariantList &items)
{
    beginResetModel();
    m_entries.erase(std::remove_if(m_entries.begin(), m_entries.end(),
                                   [&path](const Entry &entry) { return entry.path == path; }),
                    m_entries.end());

    // Канон файла считается один раз на весь список: по нему errorCountFor
    // сверяет диагностику с путём записи (проект может быть открыт через
    // ссылку, и тогда пути расходятся, оставаясь одним файлом).
    const QString canonicalPath = ProjectPath::canonical(path);
    m_entries.reserve(m_entries.size() + items.size());
    for (const QVariant &value : items) {
        const QVariantMap item = value.toMap();
        Entry entry;
        entry.path = path;
        entry.canonical = canonicalPath;
        entry.line = item.value(QStringLiteral("line")).toInt();
        entry.column = item.value(QStringLiteral("character")).toInt();
        entry.endLine = item.value(QStringLiteral("endLine"), entry.line).toInt();
        entry.endCharacter = item.value(QStringLiteral("endCharacter"), entry.column).toInt();
        entry.severity = item.value(QStringLiteral("severity")).toInt();
        entry.message = item.value(QStringLiteral("message")).toString();
        entry.source = item.value(QStringLiteral("source")).toString();
        entry.code = item.value(QStringLiteral("code")).toString();
        m_entries.append(entry);
    }
    // Порядок — по файлу и строке: так список читается сверху вниз по проекту,
    // а не в порядке прихода ответов от сервера.
    std::stable_sort(m_entries.begin(), m_entries.end(), [](const Entry &left, const Entry &right) {
        if (left.path != right.path)
            return left.path < right.path;
        if (left.line != right.line)
            return left.line < right.line;
        return left.column < right.column;
    });
    rebuild();
}

void DiagnosticsModel::clearFile(const QString &path)
{
    setFileDiagnostics(path, {});
}

void DiagnosticsModel::clearAll()
{
    if (m_entries.isEmpty() && m_errors == 0 && m_warnings == 0)
        return;
    beginResetModel();
    m_entries.clear();
    rebuild();
}

void DiagnosticsModel::setCurrentRow(int row)
{
    // Номер вне списка — не ошибка зова, а «выбранного нет»: панель живёт
    // с -1, когда строку ещё не тронули.
    const int next = (row >= 0 && row < int(m_entries.size())) ? row : -1;
    if (next == m_currentRow)
        return;
    m_currentRow = next;
    emit currentRowChanged();
}

QVariantMap DiagnosticsModel::rowInfo(int row) const
{
    if (row < 0 || row >= m_entries.size())
        return {};
    const Entry &entry = m_entries.at(row);
    return {
        {QStringLiteral("file"),
         m_root.isEmpty() ? entry.path : QDir(m_root).relativeFilePath(entry.path)},
        {QStringLiteral("path"), entry.path},
        {QStringLiteral("line"), entry.line},
        {QStringLiteral("column"), entry.column},
        {QStringLiteral("endLine"), entry.endLine},
        {QStringLiteral("endCharacter"), entry.endCharacter},
        {QStringLiteral("severity"), entry.severity},
        {QStringLiteral("message"), entry.message},
        {QStringLiteral("source"), entry.source},
    };
}

QVariantList DiagnosticsModel::diagnosticsFor(const QString &path) const
{
    QVariantList items;
    for (const Entry &entry : m_entries) {
        if (entry.path != path)
            continue;
        items.append(QVariantMap{
            {QStringLiteral("line"), entry.line},
            {QStringLiteral("character"), entry.column},
            {QStringLiteral("endLine"), entry.endLine},
            {QStringLiteral("endCharacter"), entry.endCharacter},
            {QStringLiteral("severity"), entry.severity},
            {QStringLiteral("message"), entry.message},
            {QStringLiteral("source"), entry.source},
        });
    }
    return items;
}

QVariantList DiagnosticsModel::codeActionContext(const QString &path, int line) const
{
    QVariantList items;
    for (const Entry &entry : m_entries) {
        if (entry.path != path || entry.line != line)
            continue;
        QVariantMap item;
        item.insert(QStringLiteral("range"),
                    QVariantMap{{QStringLiteral("start"),
                                 QVariantMap{{QStringLiteral("line"), entry.line},
                                             {QStringLiteral("character"), entry.column}}},
                                {QStringLiteral("end"),
                                 QVariantMap{{QStringLiteral("line"), entry.endLine},
                                             {QStringLiteral("character"), entry.endCharacter}}}});
        item.insert(QStringLiteral("severity"), entry.severity);
        item.insert(QStringLiteral("message"), entry.message);
        if (!entry.source.isEmpty())
            item.insert(QStringLiteral("source"), entry.source);
        // code — не украшение: tsserver выбирает быстрые правки по нему.
        // Без code в контексте остаётся только refactor «Move to a new file».
        if (!entry.code.isEmpty())
            item.insert(QStringLiteral("code"), entry.code);
        items.append(item);
    }
    return items;
}

QVariantList DiagnosticsModel::allDiagnostics() const
{
    // Срез для агента: тот же rowInfo, что видит человек в панели, но списком.
    // Копируем в UI-потоке — модель живёт там же, а вызов идёт до пула потоков.
    QVariantList items;
    items.reserve(m_entries.size());
    for (int row = 0; row < m_entries.size(); ++row)
        items.append(rowInfo(row));
    return items;
}

int DiagnosticsModel::errorCountFor(const QString &path) const
{
    if (path.isEmpty())
        return 0;
    // Канон спрашивается один раз на вызов, а у записи он уже посчитан при
    // загрузке (Entry::canonical): stat на каждую диагностику на каждую правку —
    // это тысячи системных вызовов там, где нужна одна цифра.
    const QString cleanPath = QDir::cleanPath(path);
    const QString canonicalPath = ProjectPath::canonical(path);
    int errors = 0;
    for (const Entry &entry : std::as_const(m_entries)) {
        if (entry.severity != 1)
            continue;
        if (entry.path == path || entry.path == cleanPath || entry.canonical == canonicalPath)
            ++errors;
    }
    return errors;
}

void DiagnosticsModel::rebuild()
{
    // Номер текущей проблемы мог выйти за список: сервер переслал диагностику
    // и строк стало меньше. Зажимаем, а не сбрасываем в −1 — при повторном
    // приходе того же списка курсор F8 должен остаться на месте.
    int current = m_currentRow;
    if (current >= int(m_entries.size()))
        current = int(m_entries.size()) - 1;
    if (current < 0)
        current = -1;
    const bool rowMoved = current != m_currentRow;
    m_currentRow = current;

    m_errors = 0;
    m_warnings = 0;
    for (const Entry &entry : std::as_const(m_entries)) {
        if (entry.severity == 1)
            ++m_errors;
        else if (entry.severity == 2)
            ++m_warnings;
    }
    endResetModel();
    emit countChanged();
    if (rowMoved)
        emit currentRowChanged();
}
