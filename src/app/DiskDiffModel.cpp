#include "app/DiskDiffModel.h"

#include "document/CodeDocument.h"

#include <QFileInfo>

#include <utility>

namespace {

// Вид строки для QML: делегат красит по нему, а не разбирает номер строки.
QString kindName(LineDiff::Kind kind)
{
    switch (kind) {
    case LineDiff::Kind::Hunk: return QStringLiteral("hunk");
    case LineDiff::Kind::Removed: return QStringLiteral("removed");
    case LineDiff::Kind::Added: return QStringLiteral("added");
    case LineDiff::Kind::Note: return QStringLiteral("note");
    case LineDiff::Kind::Context: break;
    }
    return QStringLiteral("context");
}

} // namespace

DiskDiffModel::DiskDiffModel(QObject *parent) : QAbstractListModel(parent)
{
    // Пустое окно тоже говорит словами: попасть в него можно до открытия
    // вкладки, и «строк нет» без объяснения — не ответ.
    m_note = tr("Сравнивать нечего: нет активной вкладки");
}

int DiskDiffModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return int(m_result.rows.size());
}

QVariant DiskDiffModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_result.rows.size())
        return {};
    const LineDiff::Row &row = m_result.rows.at(index.row());
    switch (role) {
    case KindRole: return kindName(row.kind);
    case TextRole: return row.text;
    case OldLineRole: return row.oldLine;
    case NewLineRole: return row.newLine;
    default: return {};
    }
}

QHash<int, QByteArray> DiskDiffModel::roleNames() const
{
    return {{KindRole, QByteArrayLiteral("kind")},
            {TextRole, QByteArrayLiteral("text")},
            {OldLineRole, QByteArrayLiteral("oldLine")},
            {NewLineRole, QByteArrayLiteral("newLine")}};
}

QVariantMap DiskDiffModel::rowAt(int row) const
{
    if (row < 0 || row >= m_result.rows.size())
        return {};
    const LineDiff::Row &line = m_result.rows.at(row);
    return QVariantMap{{QStringLiteral("kind"), kindName(line.kind)},
                       {QStringLiteral("text"), line.text},
                       {QStringLiteral("oldLine"), line.oldLine},
                       {QStringLiteral("newLine"), line.newLine}};
}

void DiskDiffModel::setResult(State state, LineDiff::Result result, const QString &note)
{
    beginResetModel();
    m_state = state;
    m_result = std::move(result);
    m_note = note;
    endResetModel();
    emit diffChanged();
}

void DiskDiffModel::clear()
{
    m_path.clear();
    LineDiff::Result empty;
    setResult(State::Empty, empty, tr("Сравнивать нечего: нет активной вкладки"));
}

void DiskDiffModel::compare(const QString &path, const QString &bufferText)
{
    m_path = path;

    // Вкладка без файла: «Безымянный» на диске не лежит, сравнивать не с чем.
    if (path.isEmpty()) {
        LineDiff::Result empty;
        setResult(State::Untitled, empty,
                  tr("Вкладка без файла: сравнивать не с чем — сначала сохраните её"));
        return;
    }
    // Файла нет: либо вкладку ещё не сохраняли, либо файл удалили снаружи.
    if (!QFileInfo::exists(path)) {
        LineDiff::Result empty;
        setResult(State::Missing, empty,
                  tr("Файла на диске нет: вкладку ещё не сохраняли или файл удалили"));
        return;
    }

    QString disk;
    bool bom = false;
    bool crlf = false;
    QString error;
    if (!CodeDocument::readDiskText(path, &disk, &bom, &crlf, &error)) {
        LineDiff::Result empty;
        setResult(State::Unreadable, empty, error);
        return;
    }

    if (disk == bufferText) {
        LineDiff::Result empty;
        setResult(State::Same, empty, tr("На диске и во вкладке одно и то же"));
        return;
    }

    LineDiff::Result result = LineDiff::compare(disk, bufferText);
    // Отличия видно по строкам и числам — подпись только говорит, что это они.
    setResult(State::Differs, result, tr("«−» — строки на диске, «+» — строки вкладки"));
}
