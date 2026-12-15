#include "app/LocalHistoryModel.h"

#include "document/CodeDocument.h"
#include "project/ProjectPath.h"

#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <utility>

namespace {

// Вид строки для QML: делегат красит по нему, а не разбирает номер строки —
// та же форма, что у DiskDiffModel, чтобы окна рисовались одними делегатами.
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

// Текст снимка лежит байтами с диска (BOM и CRLF как были), а файл на диске
// читается без них: сравнение иначе увидело бы отличия в каждой строке.
QString normalised(QString text)
{
    if (text.startsWith(QChar(0xFEFF)))
        text.remove(0, 1);
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    return text;
}

// Когда снят слой — местным временем и словами: «сегодня 14:05», «12.03
// 14:05» в этом году, с годом — если слой старше.
QString timeLabel(const QDateTime &at)
{
    if (!at.isValid())
        return QStringLiteral("время неизвестно");
    const QDateTime local = at.toLocalTime();
    const QDate today = QDate::currentDate();
    if (local.date() == today)
        return QStringLiteral("сегодня %1").arg(local.toString(QStringLiteral("HH:mm")));
    if (local.date().year() == today.year())
        return local.toString(QStringLiteral("dd.MM HH:mm"));
    return local.toString(QStringLiteral("dd.MM yyyy HH:mm"));
}

// Откуда слой — словами: один и тот же стек хранит и правки агента, и
// сохранения редактора, и в списке их надо различать.
QString originLabel(const FileHistory::Entry &entry)
{
    QString label = entry.origin == QLatin1String("save") ? QStringLiteral("сохранение")
                                                          : QStringLiteral("правка агента");
    if (entry.absent)
        label += QStringLiteral(" · файла не было");
    if (!entry.movedTo.isEmpty())
        label += QStringLiteral(" · перемещение → %1").arg(entry.movedTo);
    return label;
}

QString sizeLabel(qint64 bytes)
{
    if (bytes < 1024)
        return QStringLiteral("%1 Б").arg(bytes);
    return QStringLiteral("%1 КБ").arg(double(bytes) / 1024.0, 0, 'f', 1);
}

// «12» или «12–14» — тем же видом, что у заголовка участка LineDiff.
QString rangeText(int from, int to)
{
    return from == to ? QString::number(from) : QStringLiteral("%1–%2").arg(from).arg(to);
}

// Заголовок участка говорит словами этого окна: у LineDiff он про вкладку
// («@@ во вкладке 3»), а здесь сравниваются выбранная версия и диск — вкладка
// тут ни при чём, и «во вкладке» читалось бы как «то, что сейчас в редакторе».
// Номер — по диску (как и у LineDiff — по второй стороне): это тот файл,
// который лежит сейчас. Нет на диске этих строк (они только в версии) — так и
// сказано, а не «строки удалены».
void relabelHunks(QVector<LineDiff::Row> *rows)
{
    for (int i = 0; i < rows->size(); ++i) {
        if (rows->at(i).kind != LineDiff::Kind::Hunk)
            continue;
        int oldFrom = 0;
        int oldTo = 0;
        int newFrom = 0;
        int newTo = 0;
        int j = i + 1;
        for (; j < rows->size() && rows->at(j).kind != LineDiff::Kind::Hunk; ++j) {
            const LineDiff::Row &line = rows->at(j);
            if (line.oldLine > 0) {
                if (oldFrom == 0)
                    oldFrom = line.oldLine;
                oldTo = line.oldLine;
            }
            if (line.newLine > 0) {
                if (newFrom == 0)
                    newFrom = line.newLine;
                newTo = line.newLine;
            }
        }
        (*rows)[i].text =
            newFrom > 0 ? LocalHistoryModel::tr("@@ на диске %1").arg(rangeText(newFrom, newTo))
                        : LocalHistoryModel::tr("@@ в версии %1 (на диске этих строк нет)")
                              .arg(rangeText(oldFrom, oldTo));
    }
}

} // namespace

LocalHistoryModel::LocalHistoryModel(QObject *parent) : QAbstractListModel(parent)
{
    // Пустое окно тоже говорит словами: в него можно попасть до открытия
    // вкладки, и «строк нет» без объяснения — не ответ.
    m_note = tr("История не открыта: нет активной вкладки");
}

int LocalHistoryModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return int(m_result.rows.size());
}

QVariant LocalHistoryModel::data(const QModelIndex &index, int role) const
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

QHash<int, QByteArray> LocalHistoryModel::roleNames() const
{
    return {{KindRole, QByteArrayLiteral("kind")},
            {TextRole, QByteArrayLiteral("text")},
            {OldLineRole, QByteArrayLiteral("oldLine")},
            {NewLineRole, QByteArrayLiteral("newLine")}};
}

QVariantMap LocalHistoryModel::rowAt(int row) const
{
    if (row < 0 || row >= m_result.rows.size())
        return {};
    const LineDiff::Row &line = m_result.rows.at(row);
    return QVariantMap{{QStringLiteral("kind"), kindName(line.kind)},
                       {QStringLiteral("text"), line.text},
                       {QStringLiteral("oldLine"), line.oldLine},
                       {QStringLiteral("newLine"), line.newLine}};
}

QVariantMap LocalHistoryModel::versionAt(int index) const
{
    if (index < 0 || index >= m_entries.size())
        return {};
    const FileHistory::Entry &entry = m_entries.at(index);
    return QVariantMap{{QStringLiteral("id"), entry.id},
                       {QStringLiteral("label"), timeLabel(entry.at)},
                       {QStringLiteral("originLabel"), originLabel(entry)},
                       {QStringLiteral("sizeLabel"), sizeLabel(entry.size)},
                       {QStringLiteral("selected"), index == m_selected}};
}

QVariantList LocalHistoryModel::versions() const
{
    QVariantList list;
    for (int i = 0; i < m_entries.size(); ++i)
        list.append(versionAt(i));
    return list;
}

QString LocalHistoryModel::selectedId() const
{
    if (m_selected < 0 || m_selected >= m_entries.size())
        return {};
    return m_entries.at(m_selected).id;
}

bool LocalHistoryModel::canRestore() const
{
    return m_selected >= 0 && m_selected < m_entries.size() && m_state == State::Differs;
}

void LocalHistoryModel::setResult(State state, LineDiff::Result result, const QString &note)
{
    beginResetModel();
    m_state = state;
    m_result = std::move(result);
    m_note = note;
    endResetModel();
    emit changed();
}

void LocalHistoryModel::clear()
{
    beginResetModel();
    m_root.clear();
    m_path.clear();
    m_relative.clear();
    m_entries.clear();
    m_selected = -1;
    m_diskText.clear();
    m_diskSha1.clear();
    m_result = LineDiff::Result{};
    m_state = State::Empty;
    m_note = tr("История не открыта: нет активной вкладки");
    endResetModel();
    emit changed();
}

void LocalHistoryModel::open(const QString &root, const QString &absolutePath)
{
    // Поля меняются до единственного setResult в конце: модель сбрасывается
    // один раз на открытие, а не на каждое присваивание.
    m_root = root;
    m_path = absolutePath;
    m_relative.clear();
    m_entries.clear();
    m_selected = -1;
    m_diskText.clear();
    m_diskSha1.clear();
    m_result = LineDiff::Result{};
    m_state = State::Empty;

    if (m_path.isEmpty()) {
        setResult(State::Untitled, LineDiff::Result{},
                  tr("Вкладка без файла: истории у неё нет — сначала сохраните её"));
        return;
    }
    // Корень проекта — тот же, что у снимков агента. Проект не открыт —
    // корнем становится папка файла: история этого файла всё равно читается.
    if (m_root.isEmpty())
        m_root = QFileInfo(m_path).absolutePath();
    const QString cleanRoot = ProjectPath::canonical(QDir(m_root).absolutePath());
    const QString cleanPath = ProjectPath::canonical(m_path);
    m_relative = QDir(cleanRoot).relativeFilePath(cleanPath);
    reload(false);
}

void LocalHistoryModel::refresh()
{
    if (m_path.isEmpty()) {
        setResult(State::Untitled, LineDiff::Result{},
                  tr("Вкладка без файла: истории у неё нет — сначала сохраните её"));
        return;
    }
    reload(true);
}

void LocalHistoryModel::reload(bool keepSelection)
{
    const QString keepId = keepSelection ? selectedId() : QString();

    // Диск: байты — для отпечатка (та же сверка, что у FileHistory::restore),
    // текст — тем же чтением, что при открытии файла (BOM снят, CRLF → \n).
    m_diskText.clear();
    m_diskSha1.clear();
    QFile file(m_path);
    if (file.exists() && file.open(QIODevice::ReadOnly)) {
        const QByteArray raw = file.readAll();
        file.close();
        m_diskSha1 = FileHistory::fingerprint(raw);
        QString error;
        if (!CodeDocument::readDiskText(m_path, &m_diskText, nullptr, nullptr, &error))
            m_diskText.clear();
    }

    m_entries = FileHistory::entries(m_root, m_relative);
    m_selected = -1;
    if (!keepId.isEmpty()) {
        for (int i = 0; i < m_entries.size(); ++i) {
            if (m_entries.at(i).id == keepId) {
                m_selected = i;
                break;
            }
        }
    }
    // По умолчанию выбрана верхняя (самая свежая) версия — та, что ближе
    // всего к нынешнему файлу.
    if (m_selected < 0 && !m_entries.isEmpty())
        m_selected = 0;
    applyDiff();
}

void LocalHistoryModel::select(int row)
{
    if (row < -1 || row >= m_entries.size())
        return;
    if (row == m_selected)
        return;
    m_selected = row;
    applyDiff();
}

void LocalHistoryModel::applyDiff()
{
    if (m_entries.isEmpty()) {
        setResult(State::NoHistory, LineDiff::Result{},
                  tr("Версий файла нет: он ещё не сохранялся из редактора и его не правил агент"));
        return;
    }
    if (m_selected < 0 || m_selected >= m_entries.size()) {
        setResult(State::NoHistory, LineDiff::Result{}, tr("Версия не выбрана"));
        return;
    }

    const FileHistory::Entry &entry = m_entries.at(m_selected);
    bool absent = false;
    QString error;
    const QString raw = FileHistory::preview(m_root, m_relative, entry.id, &absent, &error);
    if (!error.isEmpty()) {
        // Слой израсходовали откатом агента между открытием окна и выбором.
        setResult(State::NoHistory, LineDiff::Result{}, error);
        return;
    }
    // Версия «файла не было» — пустой текст: в диффе это «все строки на диске
    // добавлены», а восстановление уберёт файл.
    const QString version = absent ? QString() : normalised(raw);
    if (version == m_diskText) {
        setResult(State::Same, LineDiff::Result{},
                  tr("Выбранная версия совпадает с файлом на диске"));
        return;
    }
    LineDiff::Result result = LineDiff::compare(version, m_diskText);
    relabelHunks(&result.rows);
    // Отличия видно по строкам и числам — подпись только говорит, что с чем
    // сравнивается: «−» — выбранная версия, «+» — то, что на диске сейчас.
    setResult(State::Differs, result,
              tr("«−» — выбранная версия, «+» — файл на диске сейчас"));
}
