#include "app/RecentFilesModel.h"

#include <QFileInfo>

namespace {

// Строка списка: имя файла, каталог (по нему различаются одинаковые имена) и
// место каретки, если оно известно. Те же поля, что у строк палитры файлов, —
// попап у них общий (qml/panels/FilePalette.qml).
QVariantMap entryRow(const QString &path, int line)
{
    const QFileInfo info(path);
    QString dir = info.path();
    // «· строка N» — не украшение: по этой строке видно, что файл откроется
    // там, где его закрыли, а не с начала.
    if (line > 1)
        dir += QStringLiteral(" · строка %1").arg(line);
    return QVariantMap{{QStringLiteral("path"), path},
                       {QStringLiteral("name"), info.fileName()},
                       {QStringLiteral("dir"), dir},
                       {QStringLiteral("line"), line}};
}

QVariantMap entryMap(const QString &path, int line, int column)
{
    return QVariantMap{{QStringLiteral("path"), path},
                       {QStringLiteral("line"), line},
                       {QStringLiteral("column"), column}};
}

} // namespace

RecentFilesModel::RecentFilesModel(QObject *parent) : QObject(parent)
{
    // Пустой список с первого кадра: попап может открыться и до того, как
    // что-то открывали, а note без этого остался бы пустым.
    rebuild();
}

void RecentFilesModel::setQuery(const QString &query)
{
    if (m_query == query)
        return;
    m_query = query;
    emit queryChanged();
    rebuild();
}

QString RecentFilesModel::hint() const
{
    // Подсказка одна на оба состояния: список короткий, и объяснять в поле
    // нечего, кроме того, что это история.
    return m_query.isEmpty() ? tr("Недавние файлы…") : tr("Поиск по недавним…");
}

QString RecentFilesModel::note() const
{
    if (!m_rows.isEmpty())
        return QString();
    // Пустая история и «ничего не нашлось» — разные вещи: в первом случае
    // искать нечего, во втором запрос слишком узкий.
    if (m_recent.isEmpty())
        return tr("Недавних файлов нет");
    return tr("Ничего не найдено");
}

void RecentFilesModel::noteOpened(const QString &path)
{
    if (path.isEmpty())
        return;

    // Файл открыт — «закрытым» он больше не числится. Без этого Ctrl+Shift+U
    // вернул бы вкладку, которая уже открыта, и просто переключил бы на неё.
    const int before = int(m_closed.size());
    m_closed.removeIf([&path](const Entry &entry) { return entry.path == path; });
    if (m_closed.size() != before)
        emit closedChanged();

    touch(path);
}

void RecentFilesModel::noteClosed(const QString &path, int line, int column)
{
    if (path.isEmpty())
        return;

    // Место каретки — с единицы; ноль означает «не знаем» (вкладку ни разу не
    // показывали), и тогда восстанавливать нечего.
    const int safeLine = qMax(0, line);
    const int safeColumn = qMax(0, column);

    // Дважды один путь в стеке не нужен: закрыли, открыли, закрыли — вернуть
    // надо последнее закрытие.
    m_closed.removeIf([&path](const Entry &entry) { return entry.path == path; });
    m_closed.append(Entry{path, safeLine, safeColumn});
    // Старые закрытия уходят первыми: их возвращать уже никто не станет.
    while (m_closed.size() > kMaxClosed)
        m_closed.removeFirst();
    emit closedChanged();

    // «Недавние» помнят то же место: файл, открытый из списка недавних, встаёт
    // там, где его закрыли, — как в JetBrains.
    const int row = indexOfRecent(path);
    if (row >= 0) {
        m_recent[row].line = safeLine;
        m_recent[row].column = safeColumn;
    }
    touch(path);
}

QVariantMap RecentFilesModel::takeClosed()
{
    if (m_closed.isEmpty())
        return {};
    const Entry entry = m_closed.takeLast();
    emit closedChanged();
    return entryMap(entry.path, entry.line, entry.column);
}

void RecentFilesModel::forget(const QString &path)
{
    if (path.isEmpty())
        return;
    m_recent.removeIf([&path](const Entry &entry) { return entry.path == path; });
    const int closedBefore = int(m_closed.size());
    m_closed.removeIf([&path](const Entry &entry) { return entry.path == path; });
    if (m_closed.size() != closedBefore)
        emit closedChanged();
    // Строки собираются заново всегда: даже если в «недавних» ничего не
    // изменилось, подпись пустого списка считается по истории.
    rebuild();
}

void RecentFilesModel::reset()
{
    // Запрос мог остаться от прошлого открытия, а строки — отфильтрованными:
    // попап должен показать целый список с первого кадра.
    const bool hadQuery = !m_query.isEmpty();
    m_query.clear();
    if (hadQuery)
        emit queryChanged();
    rebuild();
}

void RecentFilesModel::activate(int row)
{
    if (row < 0 || row >= m_rows.size())
        return;
    const QVariantMap entry = m_rows.at(row).toMap();
    const QString path = entry.value(QStringLiteral("path")).toString();
    if (path.isEmpty())
        return;
    emit activated(path, entry.value(QStringLiteral("line")).toInt());
}

QVariantMap RecentFilesModel::rowAt(int row) const
{
    if (row < 0 || row >= m_rows.size())
        return {};
    return m_rows.at(row).toMap();
}

int RecentFilesModel::indexOfRecent(const QString &path) const
{
    for (int i = 0; i < m_recent.size(); ++i) {
        if (m_recent.at(i).path == path)
            return i;
    }
    return -1;
}

void RecentFilesModel::touch(const QString &path)
{
    const int existing = indexOfRecent(path);
    Entry entry{path, 0, 0};
    if (existing >= 0) {
        entry = m_recent.takeAt(existing);
    }
    m_recent.prepend(entry);
    while (m_recent.size() > kMaxRecent)
        m_recent.removeLast();
    rebuild();
}

void RecentFilesModel::rebuild()
{
    m_rows.clear();
    const QString needle = m_query.trimmed();
    m_rows.reserve(m_recent.size());
    for (const Entry &entry : m_recent) {
        // Фильтр — по пути целиком, а не по имени: так «src/app» находит всю
        // папку, а не только файлы с этим словом в имени.
        if (!needle.isEmpty() && !entry.path.contains(needle, Qt::CaseInsensitive))
            continue;
        m_rows.append(entryRow(entry.path, entry.line));
    }
    emit rowsChanged();
}
