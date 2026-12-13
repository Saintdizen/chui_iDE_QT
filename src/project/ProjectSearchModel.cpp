#include "project/ProjectSearchModel.h"

#include "project/ProjectPath.h"

#include <QDir>
#include <QFutureWatcher>
#include <QRegularExpression>
#include <QSet>
#include <QtConcurrent/QtConcurrentRun>

ProjectSearchModel::ProjectSearchModel(QObject *parent) : QAbstractListModel(parent) {}

int ProjectSearchModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return int(m_matches.size());
}

QVariant ProjectSearchModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_matches.size())
        return {};

    const ProjectIndex::Match &match = m_matches.at(index.row());
    switch (role) {
    case FileRole: return match.file;
    case PathRole: return m_paths.value(index.row());
    case LineRole: return match.line;
    case TextRole: return match.text;
    default: return {};
    }
}

QHash<int, QByteArray> ProjectSearchModel::roleNames() const
{
    return {
        {FileRole, QByteArrayLiteral("file")},
        {PathRole, QByteArrayLiteral("path")},
        {LineRole, QByteArrayLiteral("line")},
        {TextRole, QByteArrayLiteral("text")},
    };
}

QVariantMap ProjectSearchModel::rowInfo(int row) const
{
    if (row < 0 || row >= m_matches.size())
        return {};

    const ProjectIndex::Match &match = m_matches.at(row);
    return {
        {QStringLiteral("file"), match.file},
        {QStringLiteral("path"), m_paths.value(row)},
        {QStringLiteral("line"), match.line},
        {QStringLiteral("text"), match.text},
    };
}

QStringList ProjectSearchModel::resultPaths() const
{
    // Один файл — один путь: совпадений в нём обычно несколько, а замена
    // идёт по файлу целиком, не по строке.
    QStringList paths;
    QSet<QString> seen;
    paths.reserve(qMin(m_paths.size(), 512));
    for (const QString &path : m_paths) {
        if (seen.contains(path))
            continue;
        seen.insert(path);
        paths.append(path);
    }
    return paths;
}

void ProjectSearchModel::setRootPath(const QString &path)
{
    const QString clean = path.isEmpty() ? QString() : QDir(path).absolutePath();
    if (clean == m_root)
        return;
    m_root = clean;
    // Результаты принадлежат прежнему корню: показывать их поверх нового дерева
    // нельзя, а летящий ответ надо отбросить — он про другой корень.
    clear();
    emit rootPathChanged();
}

void ProjectSearchModel::setQuery(const QString &query)
{
    if (query == m_query)
        return;
    m_query = query;
    emit queryChanged();
}

void ProjectSearchModel::setScope(const QString &scope)
{
    // Хранится путь от корня — тем же его понимает индекс. Абсолютный путь в
    // поле пришёл бы из QML, но удобнее одно представление.
    QString clean = scope.trimmed();
    while (clean.startsWith(QLatin1Char('/')))
        clean.remove(0, 1);
    while (clean.endsWith(QLatin1Char('/')))
        clean.chop(1);
    if (clean == QLatin1String("."))
        clean.clear();
    if (clean == m_scope)
        return;
    m_scope = clean;
    // Результаты принадлежат прежней области: старые строки в новой только
    // путали бы, а поиск перезапустит тот, кто поменял область.
    clear();
    emit scopeChanged();
    emit resultChanged();
}

void ProjectSearchModel::setInclude(const QString &include)
{
    if (include == m_include)
        return;
    m_include = include;
    emit filtersChanged();
    emit resultChanged();
}

void ProjectSearchModel::setExclude(const QString &exclude)
{
    if (exclude == m_exclude)
        return;
    m_exclude = exclude;
    emit filtersChanged();
    emit resultChanged();
}

void ProjectSearchModel::setScopePath(const QString &absolutePath)
{
    const QString clean = absolutePath.trimmed();
    if (clean.isEmpty() || m_root.isEmpty()) {
        setScope(QString());
        return;
    }
    // inside() канонизирует обе стороны: символические ссылки в пути папки не
    // должны выглядеть как чужой каталог.
    if (!ProjectPath::inside(m_root, clean)) {
        setScope(QString());
        return;
    }
    setScope(QDir(m_root).relativeFilePath(clean));
}

void ProjectSearchModel::clearFilters()
{
    setInclude(QString());
    setExclude(QString());
    setScope(QString());
}

ProjectIndex::Filters ProjectSearchModel::makeFilters() const
{
    ProjectIndex::Filters filters;
    filters.subdir = m_scope;
    // Запятая и пробел — разделители: в VS Code маски пишут и так, и так.
    const auto split = [](const QString &text) {
        return text.split(QRegularExpression(QStringLiteral("[,;\\s]+")), Qt::SkipEmptyParts);
    };
    filters.include = split(m_include);
    filters.exclude = split(m_exclude);
    return filters;
}

void ProjectSearchModel::setLimit(int limit)
{
    if (limit <= 0 || limit == m_limit)
        return;
    m_limit = limit;
    emit limitChanged();
}

void ProjectSearchModel::setRegex(bool on)
{
    if (on == m_regex)
        return;
    m_regex = on;
    m_regexError.clear();
    emit regexChanged();
}

void ProjectSearchModel::search()
{
    const QString query = m_query.trimmed();
    if (m_root.isEmpty() || query.isEmpty()) {
        clear();
        return;
    }

    // Битый шаблон: говорим причину и не идём по дереву — поиск всё равно
    // ничего бы не нашёл, а проход стоит секунды.
    if (m_regex && !QRegularExpression(query).isValid()) {
        const QString why = QRegularExpression(query).errorString();
        clear();
        if (m_regexError != why) {
            m_regexError = why;
            emit resultChanged();
        }
        return;
    }
    if (!m_regexError.isEmpty()) {
        m_regexError.clear();
        emit resultChanged();
    }

    // Новый запрос делает прежний результат устаревшим, даже если старый поиск
    // ещё идёт: его ответ придёт с другим поколением и будет отброшен.
    ++m_generation;
    if (m_searching) {
        m_pendingRestart = true;
        return;
    }
    launch(query);
}

void ProjectSearchModel::clear()
{
    // Поколение растёт и здесь: ответ на отменённый запрос не должен вернуть
    // строки в уже очищенную панель.
    ++m_generation;
    m_pendingRestart = false;
    if (!m_matches.isEmpty()) {
        beginResetModel();
        m_matches.clear();
        m_paths.clear();
        endResetModel();
        emit countChanged();
    }
    if (m_more || m_listTruncated || m_indexed > 0 || m_fromDisk > 0) {
        m_more = false;
        m_listTruncated = false;
        m_indexed = 0;
        m_fromDisk = 0;
        emit resultChanged();
    }
}

void ProjectSearchModel::launch(const QString &query)
{
    const int generation = m_generation;
    const QString root = m_root;
    const int limit = m_limit;
    // Флаг берётся сейчас: переключённый во время прохода тумблер относится
    // к следующему запуску, а не к этому. Область (папка и маски) — тоже:
    // проход идёт в другом потоке, а модель могут поменять по дороге.
    const bool regex = m_regex;
    const ProjectIndex::Filters filters = makeFilters();

    m_searching = true;
    m_pendingRestart = false;
    emit searchingChanged();

    auto *watcher = new QFutureWatcher<ProjectIndex::Search>(this);
    connect(watcher, &QFutureWatcher<ProjectIndex::Search>::finished, this,
            [this, watcher, generation]() {
                const ProjectIndex::Search found = watcher->result();
                watcher->deleteLater();

                m_searching = false;
                emit searchingChanged();

                if (generation != m_generation) {
                    // Ответ на устаревший запрос: показывать его нельзя, но если
                    // за время прохода пришёл новый — запускаем его сейчас.
                    const QString pending = m_query.trimmed();
                    if (m_pendingRestart && !m_root.isEmpty() && !pending.isEmpty())
                        launch(pending);
                    return;
                }
                apply(found);
            });
    // Проход идёт вне UI-потока: индексация холодного дерева занимает секунды,
    // а окно всё это время должно рисоваться.
    watcher->setFuture(QtConcurrent::run([root, query, limit, regex, filters]() {
        if (!regex)
            return ProjectIndex::search(root, query, filters, limit);
        // Регистр не важен по умолчанию: так же ведут себя подстрочный поиск
        // и замена (там это отдельный тумблер).
        return ProjectIndex::searchRegex(
            root, QRegularExpression(query, QRegularExpression::CaseInsensitiveOption), filters,
            limit);
    }));
}

void ProjectSearchModel::apply(const ProjectIndex::Search &found)
{
    beginResetModel();
    m_matches = found.matches;
    m_paths.clear();
    m_paths.reserve(m_matches.size());
    const QDir base(m_root);
    for (const ProjectIndex::Match &match : m_matches)
        m_paths.append(base.absoluteFilePath(match.file));
    m_more = found.more;
    m_listTruncated = found.listTruncated;
    m_indexed = found.indexed;
    m_fromDisk = found.fromDisk;
    endResetModel();

    emit countChanged();
    emit resultChanged();
}
