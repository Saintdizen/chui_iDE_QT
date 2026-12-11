#include "lsp/DiagnosticsGroupsModel.h"

#include "lsp/DiagnosticsModel.h"

#include <QFileInfo>
#include <QMap>
#include <QStringList>

#include <utility>

namespace {
// Фильтр — подстрока без учёта регистра по тому, что написано в строке
// панели: текст сообщения, путь файла и имя сервера. Искать по невидимому
// было бы странно: человек не понимает, почему строка осталась.
bool matchesFilter(const QVariantMap &item, const QString &needle)
{
    return item.value(QStringLiteral("message")).toString().toLower().contains(needle)
        || item.value(QStringLiteral("file")).toString().toLower().contains(needle)
        || item.value(QStringLiteral("source")).toString().toLower().contains(needle);
}
} // namespace

DiagnosticsGroupsModel::DiagnosticsGroupsModel(DiagnosticsModel *source, QObject *parent)
    : QAbstractListModel(parent), m_source(source)
{
    if (!m_source)
        return;
    // Плоская модель меняет строки только сбросом (приход диагностики по файлу,
    // чистка, смена корня) — этого и достаточно: вставок по одной у неё нет.
    connect(m_source, &QAbstractItemModel::modelReset, this, &DiagnosticsGroupsModel::rebuild);
    connect(m_source, &DiagnosticsModel::currentRowChanged, this,
            &DiagnosticsGroupsModel::currentProblemChanged);
    // Строки, которые уже есть: модель могли наполнить до того, как её
    // показали панели (тесты и восстановление сессии делают именно так).
    rebuild();
}

int DiagnosticsGroupsModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return int(m_rows.size());
}

QVariant DiagnosticsGroupsModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size())
        return {};

    const Row &row = m_rows.at(index.row());
    switch (role) {
    case KindRole:
        return row.kind;
    case ProblemRowRole:
        return row.flat;
    case DepthRole:
        return row.depth;
    case LabelRole:
        return row.label;
    case FileRole:
        return row.file;
    case PathRole:
        return row.path;
    case LineRole:
        return row.line;
    case ColumnRole:
        return row.column;
    case SeverityRole:
        return row.severity;
    case MessageRole:
        return row.message;
    case SourceRole:
        return row.source;
    case ProblemsRole:
        return row.problems;
    case ErrorsRole:
        return row.errors;
    case WarningsRole:
        return row.warnings;
    default:
        return {};
    }
}

QHash<int, QByteArray> DiagnosticsGroupsModel::roleNames() const
{
    return {
        {KindRole, QByteArrayLiteral("kind")},
        {ProblemRowRole, QByteArrayLiteral("problemRow")},
        {DepthRole, QByteArrayLiteral("depth")},
        {LabelRole, QByteArrayLiteral("label")},
        {FileRole, QByteArrayLiteral("file")},
        {PathRole, QByteArrayLiteral("path")},
        {LineRole, QByteArrayLiteral("line")},
        {ColumnRole, QByteArrayLiteral("column")},
        {SeverityRole, QByteArrayLiteral("severity")},
        {MessageRole, QByteArrayLiteral("message")},
        {SourceRole, QByteArrayLiteral("source")},
        {ProblemsRole, QByteArrayLiteral("problems")},
        {ErrorsRole, QByteArrayLiteral("errors")},
        {WarningsRole, QByteArrayLiteral("warnings")},
    };
}

void DiagnosticsGroupsModel::setFilter(const QString &filter)
{
    if (filter == m_filter)
        return;
    m_filter = filter;
    rebuild();
    emit filterChanged();
}

int DiagnosticsGroupsModel::currentProblem() const
{
    return m_source ? m_source->currentRow() : -1;
}

QVariantMap DiagnosticsGroupsModel::rowInfo(int row) const
{
    if (row < 0 || row >= m_rows.size())
        return {};
    const Row &entry = m_rows.at(row);
    return {
        {QStringLiteral("kind"), entry.kind},
        {QStringLiteral("problemRow"), entry.flat},
        {QStringLiteral("depth"), entry.depth},
        {QStringLiteral("label"), entry.label},
        {QStringLiteral("file"), entry.file},
        {QStringLiteral("path"), entry.path},
        {QStringLiteral("line"), entry.line},
        {QStringLiteral("column"), entry.column},
        {QStringLiteral("severity"), entry.severity},
        {QStringLiteral("message"), entry.message},
        {QStringLiteral("source"), entry.source},
        {QStringLiteral("problems"), entry.problems},
        {QStringLiteral("errors"), entry.errors},
        {QStringLiteral("warnings"), entry.warnings},
    };
}

int DiagnosticsGroupsModel::viewRowForProblem(int problemRow) const
{
    if (problemRow < 0)
        return -1;
    for (int row = 0; row < m_rows.size(); ++row) {
        const Row &entry = m_rows.at(row);
        if (entry.kind == ProblemKind && entry.flat == problemRow)
            return row;
    }
    return -1;
}

void DiagnosticsGroupsModel::setCurrentProblem(int problemRow)
{
    if (m_source)
        m_source->setCurrentRow(problemRow);
}

QVariantMap DiagnosticsGroupsModel::stepProblem(int step)
{
    if (!m_source)
        return {};

    // Кольцо шага — видимые проблемы. Фильтр спрятал строку — она и из кольца
    // вышла: F8 не должен уводить каретку туда, чего в панели не видно.
    QVector<int> visible;
    visible.reserve(m_problems);
    for (const Row &entry : std::as_const(m_rows)) {
        if (entry.kind == ProblemKind)
            visible.append(entry.flat);
    }
    if (visible.isEmpty()) {
        m_source->setCurrentRow(-1);
        return {};
    }

    const int at = visible.indexOf(m_source->currentRow());
    const int size = int(visible.size());
    int next = 0;
    if (at >= 0)
        next = (at + step % size + size) % size;
    else
        next = step > 0 ? 0 : size - 1; // ещё не ходили — встаём на край по ходу
    m_source->setCurrentRow(visible.at(next));
    return m_source->rowInfo(visible.at(next));
}

QString DiagnosticsGroupsModel::problemText(int row) const
{
    if (row < 0 || row >= m_rows.size())
        return {};
    const Row &entry = m_rows.at(row);
    if (entry.kind != ProblemKind)
        return {}; // у заголовка нет ни строки, ни текста — копировать нечего
    // Строка и колонка — с единицы, как их ждёт человек и как их понимает
    // переход «файл:строка» в терминале.
    QString text = QStringLiteral("%1:%2:%3: %4")
                       .arg(entry.file)
                       .arg(entry.line + 1)
                       .arg(entry.column + 1)
                       .arg(entry.message);
    if (!entry.source.isEmpty())
        text += QStringLiteral(" (%1)").arg(entry.source);
    return text;
}

QString DiagnosticsGroupsModel::allProblemsText() const
{
    QStringList lines;
    for (int row = 0; row < m_rows.size(); ++row) {
        if (m_rows.at(row).kind == ProblemKind)
            lines.append(problemText(row));
    }
    return lines.join(QLatin1Char('\n'));
}

void DiagnosticsGroupsModel::rebuild()
{
    const QVariantList all = m_source ? m_source->allDiagnostics() : QVariantList();
    const QString needle = m_filter.trimmed().toLower();

    // Папка → файл → проблемы: QMap держит ключи по порядку, поэтому список
    // читается сверху вниз по проекту — как и плоский, из которого он собран.
    QMap<QString, QMap<QString, QVector<Row>>> tree;

    for (int flat = 0; flat < all.size(); ++flat) {
        const QVariantMap item = all.at(flat).toMap();
        if (!needle.isEmpty() && !matchesFilter(item, needle))
            continue;

        Row row;
        row.kind = ProblemKind;
        row.depth = 2;
        row.flat = flat;
        row.file = item.value(QStringLiteral("file")).toString();
        row.path = item.value(QStringLiteral("path")).toString();
        row.line = item.value(QStringLiteral("line")).toInt();
        row.column = item.value(QStringLiteral("column")).toInt();
        row.severity = item.value(QStringLiteral("severity")).toInt();
        row.message = item.value(QStringLiteral("message")).toString();
        row.source = item.value(QStringLiteral("source")).toString();
        row.problems = 1;
        row.errors = row.severity == 1 ? 1 : 0;
        row.warnings = row.severity == 2 ? 1 : 0;

        // Файл в корне проекта: QFileInfo даёт «.», и это же видно в заголовке
        // папки — иначе такие файлы пришлось бы держать без заголовка вовсе.
        tree[QFileInfo(row.file).path()][row.file].append(row);
    }

    QVector<Row> rows;
    int problems = 0;
    int errors = 0;
    int warnings = 0;

    for (auto folder = tree.cbegin(); folder != tree.cend(); ++folder) {
        Row folderRow;
        folderRow.kind = FolderKind;
        folderRow.depth = 0;
        folderRow.label = folder.key();
        for (auto file = folder.value().cbegin(); file != folder.value().cend(); ++file) {
            for (const Row &problem : file.value()) {
                folderRow.problems += problem.problems;
                folderRow.errors += problem.errors;
                folderRow.warnings += problem.warnings;
            }
        }
        rows.append(folderRow);

        for (auto file = folder.value().cbegin(); file != folder.value().cend(); ++file) {
            Row fileRow;
            fileRow.kind = FileKind;
            fileRow.depth = 1;
            fileRow.file = file.key();
            fileRow.label = QFileInfo(file.key()).fileName();
            for (const Row &problem : file.value()) {
                fileRow.problems += problem.problems;
                fileRow.errors += problem.errors;
                fileRow.warnings += problem.warnings;
            }
            rows.append(fileRow);

            for (const Row &problem : file.value()) {
                rows.append(problem);
                ++problems;
                errors += problem.errors;
                warnings += problem.warnings;
            }
        }
    }

    beginResetModel();
    m_rows = std::move(rows);
    m_problems = problems;
    m_errors = errors;
    m_warnings = warnings;
    m_total = int(all.size());
    endResetModel();
    emit countChanged();
}
