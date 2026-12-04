#include "project/ProjectSearchModel.h"

#include <QDir>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>

ProjectSearchModel::ProjectSearchModel(QObject *parent)
    : QAbstractListModel(parent)
{
}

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
    case FileRole:
        return match.file;
    case PathRole:
        return m_paths.value(index.row());
    case LineRole:
        return match.line;
    case TextRole:
        return match.text;
    default:
        return {};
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

void ProjectSearchModel::setLimit(int limit)
{
    if (limit <= 0 || limit == m_limit)
        return;
    m_limit = limit;
    emit limitChanged();
}

void ProjectSearchModel::search()
{
    const QString query = m_query.trimmed();
    if (m_root.isEmpty() || query.isEmpty()) {
        clear();
        return;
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
    watcher->setFuture(QtConcurrent::run([root, query, limit]() {
        return ProjectIndex::search(root, query, QString(), limit);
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
