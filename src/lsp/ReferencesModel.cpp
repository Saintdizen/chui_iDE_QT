#include "lsp/ReferencesModel.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>

#include <algorithm>

namespace {
// Потолок строк: панель читают глазами, а сервер на «общий» символ может
// вернуть десятки тысяч мест. Пишем, что показаны не все, — не молчим.
constexpr int kMaxRows = 500;

// Путь строки — от корня проекта, как в панели поиска. Файл вне корня
// («../чужое/a.cpp») остаётся абсолютным: сокращать его до «..» нечего.
QString shorten(const QString &path, const QString &root)
{
    if (root.isEmpty())
        return path;
    const QString relative = QDir(root).relativeFilePath(path);
    if (relative.isEmpty() || relative.startsWith(QLatin1String("..")))
        return path;
    return relative;
}
} // namespace

ReferencesModel::ReferencesModel(QObject *parent)
    : QAbstractListModel(parent)
{
}

int ReferencesModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return int(m_rows.size());
}

QVariant ReferencesModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size())
        return {};

    const Row &row = m_rows.at(index.row());
    switch (role) {
    case FileRole:
        return row.file;
    case PathRole:
        return row.path;
    case LineRole:
        return row.line;
    case CharacterRole:
        return row.character;
    case TextRole:
        return row.text;
    default:
        return {};
    }
}

QHash<int, QByteArray> ReferencesModel::roleNames() const
{
    return {
        {FileRole, "file"},
        {PathRole, "path"},
        {LineRole, "line"},
        {CharacterRole, "character"},
        {TextRole, "text"},
    };
}

QVariantMap ReferencesModel::rowInfo(int row) const
{
    if (row < 0 || row >= m_rows.size())
        return {};
    const Row &entry = m_rows.at(row);
    return {
        {QStringLiteral("file"), entry.file},
        {QStringLiteral("path"), entry.path},
        {QStringLiteral("line"), entry.line},
        {QStringLiteral("character"), entry.character},
        {QStringLiteral("text"), entry.text},
    };
}

void ReferencesModel::setResults(const QString &root, const QString &symbol,
                                 const QVariantList &locations)
{
    beginResetModel();
    m_rows.clear();
    m_symbol = symbol;

    struct Place {
        QString path;
        int line = 0;
        int character = 0;
    };
    QVector<Place> places;
    places.reserve(locations.size());
    for (const QVariant &value : locations) {
        const QVariantMap entry = value.toMap();
        const QString path = entry.value(QStringLiteral("path")).toString();
        if (path.isEmpty())
            continue;
        places.append({path, entry.value(QStringLiteral("line")).toInt(),
                       entry.value(QStringLiteral("character")).toInt()});
    }

    // Порядок сервера — порядок обхода им своего индекса: по файлу и строке
    // читать и переходить удобнее, и один и тот же ответ всегда выглядит
    // одинаково.
    std::sort(places.begin(), places.end(), [](const Place &left, const Place &right) {
        if (left.path != right.path)
            return left.path < right.path;
        if (left.line != right.line)
            return left.line < right.line;
        return left.character < right.character;
    });

    // Текст строк читается с диска один раз на файл, а не на каждую ссылку.
    QHash<QString, QStringList> fileLines;
    const int limit = qMin(int(places.size()), kMaxRows);
    for (int i = 0; i < limit; ++i) {
        const Place &place = places.at(i);
        auto it = fileLines.constFind(place.path);
        QStringList lines;
        if (it == fileLines.constEnd()) {
            QFile file(place.path);
            if (file.open(QIODevice::ReadOnly))
                lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
            fileLines.insert(place.path, lines);
        } else {
            lines = it.value();
        }

        Row row;
        row.path = place.path;
        row.file = shorten(place.path, root);
        // В панели строки с единицы — так же, как в «Проблемах» и в поиске.
        row.line = place.line + 1;
        row.character = place.character;
        row.text = lines.value(place.line).trimmed();
        m_rows.append(row);
    }

    if (places.isEmpty())
        m_note = QStringLiteral("ничего не найдено");
    else if (places.size() > limit)
        m_note = QStringLiteral("ссылок — %1, показаны первые %2").arg(places.size()).arg(limit);
    else
        m_note = QStringLiteral("ссылок — %1").arg(m_rows.size());
    endResetModel();

    emit countChanged();
    emit resultChanged();
}

void ReferencesModel::setNote(const QString &symbol, const QString &note)
{
    beginResetModel();
    m_rows.clear();
    m_symbol = symbol;
    m_note = note;
    endResetModel();

    emit countChanged();
    emit resultChanged();
}

void ReferencesModel::clear(const QString &symbol)
{
    beginResetModel();
    m_rows.clear();
    if (!symbol.isEmpty())
        m_symbol = symbol;
    m_note.clear();
    endResetModel();

    emit countChanged();
    emit resultChanged();
}
