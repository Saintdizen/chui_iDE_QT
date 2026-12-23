#include "ai/ChatFeedModel.h"

namespace {

// Роль по имени: id ролей задаёт источник, и в разных моделях они разные
// (у контроллера свой enum, у тестовой модели — свой), а шагу нужны только
// «вид строки» и «вызов удался».
int roleId(const QHash<int, QByteArray> &names, const char *name)
{
    for (auto it = names.constBegin(); it != names.constEnd(); ++it) {
        if (it.value() == name)
            return it.key();
    }
    return -1;
}

// Шаг ленты занимает в источнике диапазон [first - count + 1 .. first].
bool sameRange(int firstA, int countA, int firstB, int countB)
{
    return countA > 0 && countA == countB && firstA == firstB;
}

bool rangesOverlap(int firstA, int countA, int firstB, int countB)
{
    const int lowA = firstA - countA + 1;
    const int lowB = firstB - countB + 1;
    return lowA <= firstB && lowB <= firstA;
}

} // namespace

// --- ChatFeedStepModel -----------------------------------------------------

ChatFeedStepModel::ChatFeedStepModel(QAbstractItemModel *source, QObject *parent)
    : QAbstractListModel(parent), m_source(source)
{
    m_roles = source ? source->roleNames() : QHash<int, QByteArray>();
    m_roles.insert(SourceRowRole, QByteArrayLiteral("sourceRow"));
    m_roles.insert(GroupSizeRole, QByteArrayLiteral("groupSize"));
    m_roles.insert(GroupKeyRole, QByteArrayLiteral("groupKey"));
    m_roles.insert(GroupFirstRole, QByteArrayLiteral("groupFirst"));
    m_roles.insert(GroupExpandedRole, QByteArrayLiteral("groupExpanded"));
    m_roles.insert(GroupOkRole, QByteArrayLiteral("groupOk"));
    m_roles.insert(GroupMsRole, QByteArrayLiteral("groupMs"));
    m_roles.insert(GroupPendingRole, QByteArrayLiteral("groupPending"));
    // Роли источника, по которым собирается группа. Чего у источника нет,
    // того и не спрашиваем: id -1, значение по умолчанию.
    m_kindRole = roleId(m_roles, "kind");
    m_okRole = roleId(m_roles, "toolOk");
    m_msRole = roleId(m_roles, "toolMs");
    m_pendingRole = roleId(m_roles, "pending");
    m_groupExpandedRole = roleId(m_roles, "toolGroupExpanded");
}

void ChatFeedStepModel::fill(const QList<int> &rows)
{
    m_rows = rows;
    recomputeGroups();
}

void ChatFeedStepModel::shift(const QVector<int> &oldToNew)
{
    QList<int> rows;
    rows.reserve(m_rows.size());
    for (int row : std::as_const(m_rows)) {
        const int now = row < oldToNew.size() ? oldToNew.at(row) : row;
        if (now >= 0)
            rows.append(now);
    }
    m_rows = rows;
    recomputeGroups();
}

void ChatFeedStepModel::syncTo(const QList<int> &rows)
{
    // Что не изменилось, то не трогаем: общее начало и общий хвост списка
    // остаются на месте, меняется только середина — обычно одна строка.
    int head = 0;
    while (head < m_rows.size() && head < rows.size() && m_rows.at(head) == rows.at(head))
        ++head;
    int oldEnd = m_rows.size();
    int newEnd = rows.size();
    while (oldEnd > head && newEnd > head && m_rows.at(oldEnd - 1) == rows.at(newEnd - 1)) {
        --oldEnd;
        --newEnd;
    }
    if (oldEnd > head) {
        beginRemoveRows(QModelIndex(), head, oldEnd - 1);
        m_rows.erase(m_rows.begin() + head, m_rows.begin() + oldEnd);
        endRemoveRows();
    }
    if (newEnd > head) {
        beginInsertRows(QModelIndex(), head, newEnd - 1);
        for (int i = head; i < newEnd; ++i)
            m_rows.insert(i, rows.at(i));
        endInsertRows();
    }
    // Состав шага поменялся — группы вызовов считаем заново.
    if (recomputeGroups())
        emitGroupsChanged();
}

void ChatFeedStepModel::notify(int sourceRow, const QList<int> &roles)
{
    const int row = m_rows.indexOf(sourceRow);
    if (row < 0)
        return;
    emit dataChanged(index(row, 0), index(row, 0), roles);
    // Исход вызова, его время и флаг раскрытия группы меняют сводку всей
    // группы: строки группы читают её у первой строки.
    if (recomputeGroups())
        emitGroupsChanged();
}

void ChatFeedStepModel::setGrouping(const QString &mode)
{
    const QString value = mode.trimmed().toLower();
    const QString next = value == QLatin1String("withthinking") ? QStringLiteral("withThinking")
                         : value == QLatin1String("always")     ? QStringLiteral("always")
                                                                : QStringLiteral("off");
    if (next == m_grouping)
        return;
    m_grouping = next;
    if (recomputeGroups())
        emitGroupsChanged();
}

// Вид строки источника: по нему и режется группа — подряд идущие вызовы.
QString ChatFeedStepModel::kindOf(int sourceRow) const
{
    return sourceData(sourceRow, m_kindRole).toString();
}

QVariant ChatFeedStepModel::sourceData(int sourceRow, int role) const
{
    if (!m_source || role < 0 || sourceRow < 0)
        return {};
    return m_source->data(m_source->index(sourceRow, 0), role);
}

// Группа — подряд идущие вызовы шага (от двух), показываемые одной
// карточкой-сводкой. «withThinking» сворачивает их только в шагах, где есть
// размышления: мысли и вызовы тогда два разных раздела свёрнутого шага.
bool ChatFeedStepModel::recomputeGroups()
{
    QList<GroupRow> next(m_rows.size());
    bool group = m_grouping == QLatin1String("always");
    if (m_grouping == QLatin1String("withThinking")) {
        for (int row : std::as_const(m_rows)) {
            if (kindOf(row) == QLatin1String("thinking")) {
                group = true;
                break;
            }
        }
    }
    if (group) {
        int i = 0;
        while (i < m_rows.size()) {
            if (kindOf(m_rows.at(i)) != QLatin1String("tool")) {
                ++i;
                continue;
            }
            int end = i;
            while (end + 1 < m_rows.size() && kindOf(m_rows.at(end + 1)) == QLatin1String("tool"))
                ++end;
            const int size = end - i + 1;
            // Одинокий вызов сворачивать некуда: он и так одна карточка.
            if (size >= 2) {
                GroupRow info;
                info.head = m_rows.at(i);
                info.size = size;
                for (int k = i; k <= end; ++k) {
                    const int sourceRow = m_rows.at(k);
                    if (m_okRole >= 0)
                        info.ok = info.ok && sourceData(sourceRow, m_okRole).toBool();
                    if (m_msRole >= 0)
                        info.ms += sourceData(sourceRow, m_msRole).toInt();
                    if (m_pendingRole >= 0)
                        info.pending =
                            info.pending || sourceData(sourceRow, m_pendingRole).toBool();
                }
                if (m_groupExpandedRole >= 0)
                    info.expanded = sourceData(info.head, m_groupExpandedRole).toBool();
                for (int k = i; k <= end; ++k)
                    next[k] = info;
            }
            i = end + 1;
        }
    }
    if (next == m_groups)
        return false;
    m_groups = next;
    return true;
}

void ChatFeedStepModel::emitGroupsChanged()
{
    if (m_rows.isEmpty())
        return;
    emit dataChanged(index(0, 0), index(m_rows.size() - 1, 0),
                     {GroupSizeRole, GroupKeyRole, GroupFirstRole, GroupExpandedRole, GroupOkRole,
                      GroupMsRole, GroupPendingRole});
}

void ChatFeedStepModel::notifyRenumbered()
{
    if (m_rows.isEmpty())
        return;
    emit dataChanged(index(0, 0), index(m_rows.size() - 1, 0), {SourceRowRole});
}

int ChatFeedStepModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_rows.size();
}

QVariant ChatFeedStepModel::data(const QModelIndex &index, int role) const
{
    if (!m_source || !index.isValid() || index.row() < 0 || index.row() >= m_rows.size())
        return {};
    const int sourceRow = m_rows.at(index.row());
    if (role == SourceRowRole)
        return sourceRow;
    const GroupRow &group = m_groups.at(index.row());
    switch (role) {
    case GroupSizeRole: return group.size;
    case GroupKeyRole: return group.head;
    case GroupFirstRole: return group.size > 0 && sourceRow == group.head;
    case GroupExpandedRole: return group.expanded;
    case GroupOkRole: return group.ok;
    case GroupMsRole: return group.ms;
    case GroupPendingRole: return group.pending;
    default: break;
    }
    return m_source->data(m_source->index(sourceRow, 0), role);
}

QHash<int, QByteArray> ChatFeedStepModel::roleNames() const
{
    return m_roles;
}

// --- ChatFeedModel --------------------------------------------------------

ChatFeedModel::ChatFeedModel(QObject *parent) : QAbstractItemModel(parent) {}

void ChatFeedModel::setSource(QAbstractItemModel *source)
{
    if (m_source == source)
        return;

    // Перевёрнутая лента — это другая модель целиком: строки меняют номера
    // все разом, поэтому дешевле сбросить, чем пересчитывать диапазоны.
    beginResetModel();
    QList<ChatFeedStepModel *> gone;
    for (const Step &step : std::as_const(m_steps)) {
        if (step.model)
            gone.append(step.model);
    }
    m_steps.clear();
    m_pending.clear();
    if (m_source)
        m_source->disconnect(this);
    m_source = source;
    m_kindRole = -1;
    m_okRole = -1;
    if (m_source) {
        const QHash<int, QByteArray> names = m_source->roleNames();
        m_kindRole = roleId(names, "kind");
        m_okRole = roleId(names, "toolOk");
        connect(m_source, &QAbstractItemModel::rowsAboutToBeInserted, this,
                &ChatFeedModel::onRowsAboutToBeInserted);
        connect(m_source, &QAbstractItemModel::rowsInserted, this, &ChatFeedModel::onRowsInserted);
        connect(m_source, &QAbstractItemModel::rowsAboutToBeRemoved, this,
                &ChatFeedModel::onRowsAboutToBeRemoved);
        connect(m_source, &QAbstractItemModel::rowsRemoved, this, &ChatFeedModel::onRowsRemoved);
        connect(m_source, &QAbstractItemModel::dataChanged, this,
                &ChatFeedModel::onSourceDataChanged);
        connect(m_source, &QAbstractItemModel::modelReset, this, &ChatFeedModel::onSourceReset);
        const QList<Step> shapes = buildSteps();
        for (const Step &shape : shapes)
            m_steps.append(withModel(shape));
    }
    endResetModel();
    release(gone);
    emit sourceChanged();
}

void ChatFeedModel::release(const QList<ChatFeedStepModel *> &models)
{
    // Модели шагов уходят вместе с делегатами: вью отпускает их уже после
    // endRemoveRows, поэтому удаляем не сразу, а следующим ходом цикла.
    for (ChatFeedStepModel *model : models) {
        if (model)
            model->deleteLater();
    }
}

bool ChatFeedModel::isToolRow(int sourceRow) const
{
    if (!m_source || m_kindRole < 0 || sourceRow < 0)
        return false;
    return m_source->data(m_source->index(sourceRow, 0), m_kindRole).toString() ==
           QLatin1String("tool");
}

bool ChatFeedModel::isThinkingRow(int sourceRow) const
{
    if (!m_source || m_kindRole < 0 || sourceRow < 0)
        return false;
    return m_source->data(m_source->index(sourceRow, 0), m_kindRole).toString() ==
           QLatin1String("thinking");
}

// Строка лестницы: соседние вызовы и размышления шага идут одной лестницей —
// у размышлений своя ступень с серым узлом, у вызова — своя карточка.
bool ChatFeedModel::isStepRow(int sourceRow) const
{
    return isToolRow(sourceRow) || isThinkingRow(sourceRow);
}

bool ChatFeedModel::stepOk(const Step &step) const
{
    if (!m_source || m_okRole < 0)
        return true;
    for (int i = 0; i < step.count; ++i) {
        const int row = step.first - i;
        if (!m_source->data(m_source->index(row, 0), m_okRole).toBool())
            return false;
    }
    return true;
}

// Свернуть шаг в «Плотной» можно только если это удачные вызовы: размышления
// прятать нельзя — их просят держать в ленте всегда (карточкой-ступенью).
bool ChatFeedModel::stepQuiet(const Step &step) const
{
    if (!stepOk(step))
        return false;
    for (int i = 0; i < step.count; ++i) {
        if (!isToolRow(step.first - i))
            return false;
    }
    return true;
}

QList<int> ChatFeedModel::stepRows(const Step &step) const
{
    // Старые сверху: лестница шагов читается сверху вниз, как шёл ход.
    QList<int> rows;
    rows.reserve(step.count);
    for (int i = step.count - 1; i >= 0; --i)
        rows.append(step.first - i);
    return rows;
}

QList<ChatFeedModel::Step> ChatFeedModel::buildSteps() const
{
    QList<Step> steps;
    if (!m_source)
        return steps;
    const int total = m_source->rowCount();
    steps.reserve(total);
    bool prevStep = false;
    for (int row = total - 1; row >= 0; --row) {
        const bool stepRow = isStepRow(row);
        if (stepRow && prevStep) {
            // Тот же шаг: строка дописывается к пачке, самый свежий номер
            // шага не меняется.
            steps.last().count += 1;
        } else {
            steps.append(Step{row, 1, nullptr});
        }
        prevStep = stepRow;
    }
    return steps;
}

ChatFeedModel::Step ChatFeedModel::withModel(const Step &shape)
{
    Step step{shape.first, shape.count, nullptr};
    step.model = new ChatFeedStepModel(m_source, this);
    step.model->setGrouping(m_grouping);
    step.model->fill(stepRows(step));
    return step;
}

// Режим группировки меняется на лету: ступени пересобирают сводки своих
// вызовов, строки ленты при этом те же самые.
void ChatFeedModel::setGrouping(const QString &mode)
{
    const QString value = mode.trimmed().toLower();
    const QString next = value == QLatin1String("withthinking") ? QStringLiteral("withThinking")
                         : value == QLatin1String("always")     ? QStringLiteral("always")
                                                                : QStringLiteral("off");
    if (next == m_grouping)
        return;
    m_grouping = next;
    for (const Step &step : std::as_const(m_steps)) {
        if (step.model)
            step.model->setGrouping(m_grouping);
    }
    emit groupingChanged();
}

void ChatFeedModel::resetFromSource()
{
    beginResetModel();
    QList<ChatFeedStepModel *> gone;
    for (const Step &step : std::as_const(m_steps)) {
        if (step.model)
            gone.append(step.model);
    }
    m_steps.clear();
    if (m_source) {
        const QHash<int, QByteArray> names = m_source->roleNames();
        m_kindRole = roleId(names, "kind");
        m_okRole = roleId(names, "toolOk");
        const QList<Step> shapes = buildSteps();
        for (const Step &shape : shapes)
            m_steps.append(withModel(shape));
    }
    endResetModel();
    release(gone);
}

int ChatFeedModel::rowOfSourceRow(int sourceRow) const
{
    for (int row = 0; row < m_steps.size(); ++row) {
        const Step &step = m_steps.at(row);
        if (sourceRow <= step.first && sourceRow > step.first - step.count)
            return row;
    }
    return -1;
}

QModelIndex ChatFeedModel::index(int row, int column, const QModelIndex &parent) const
{
    if (parent.isValid() || row < 0 || row >= m_steps.size())
        return QModelIndex();
    if (column < 0 || column >= columnCount())
        return QModelIndex();
    return createIndex(row, column);
}

QModelIndex ChatFeedModel::parent(const QModelIndex &child) const
{
    Q_UNUSED(child);
    return QModelIndex();
}

int ChatFeedModel::rowCount(const QModelIndex &parent) const
{
    if (!m_source || parent.isValid())
        return 0;
    return m_steps.size();
}

int ChatFeedModel::columnCount(const QModelIndex &parent) const
{
    if (!m_source || parent.isValid())
        return 0;
    return m_source->columnCount();
}

QVariant ChatFeedModel::data(const QModelIndex &index, int role) const
{
    if (!m_source || !index.isValid() || index.row() < 0 || index.row() >= m_steps.size())
        return {};
    const Step &step = m_steps.at(index.row());
    switch (role) {
    case SourceRowRole:
        // Номер записи у контроллера — единственная роль, которой у
        // источника нет: она и держит связь вёрстки с моделью. У шага это
        // самая свежая его строка.
        return step.first;
    case StepCountRole: return step.count;
    case StepRowsRole: {
        QVariantList rows;
        rows.reserve(step.count);
        for (int i = step.count - 1; i >= 0; --i)
            rows.append(step.first - i);
        return rows;
    }
    case StepModelRole: return QVariant::fromValue<QObject *>(step.model);
    case StepOkRole: return stepOk(step);
    case StepQuietRole: return stepQuiet(step);
    default: break;
    }
    return m_source->data(m_source->index(step.first, index.column()), role);
}

QHash<int, QByteArray> ChatFeedModel::roleNames() const
{
    QHash<int, QByteArray> names = m_source ? m_source->roleNames() : QHash<int, QByteArray>();
    names.insert(SourceRowRole, QByteArrayLiteral("sourceRow"));
    names.insert(StepModelRole, QByteArrayLiteral("stepModel"));
    names.insert(StepRowsRole, QByteArrayLiteral("stepRows"));
    names.insert(StepCountRole, QByteArrayLiteral("stepCount"));
    names.insert(StepOkRole, QByteArrayLiteral("stepOk"));
    names.insert(StepQuietRole, QByteArrayLiteral("stepQuiet"));
    return names;
}

void ChatFeedModel::refresh(const QVector<int> &oldToNew)
{
    if (!m_source)
        return;

    const QList<Step> fresh = buildSteps();

    // Прежние шаги в новых номерах источника. Строки, которых больше нет,
    // выпадают; шаг, у которого выпала середина (пачку разорвали вставкой),
    // считается новым — его придётся собрать заново.
    QList<Step> was;
    was.reserve(m_steps.size());
    QList<ChatFeedStepModel *> doomed;
    for (const Step &step : std::as_const(m_steps)) {
        QList<int> rows;
        rows.reserve(step.count);
        for (int i = 0; i < step.count; ++i) {
            const int oldRow = step.first - i;
            const int now = oldRow < oldToNew.size() ? oldToNew.at(oldRow) : oldRow;
            if (now >= 0)
                rows.append(now);
        }
        bool whole = !rows.isEmpty();
        for (int i = 1; whole && i < rows.size(); ++i)
            whole = rows.at(i) == rows.at(i - 1) - 1;
        if (!whole) {
            // Модель не трогаем: шаг с нулём строк никогда не совпадёт ни с
            // головой, ни с хвостом — его унесёт общее удаление середины.
            was.append(Step{0, 0, nullptr});
            continue;
        }
        was.append(Step{rows.first(), int(rows.size()), step.model});
    }

    // Общая голова и общий хвост — шаги, которые не поменялись вовсе.
    int head = 0;
    while (head < was.size() && head < fresh.size() &&
           sameRange(was.at(head).first, was.at(head).count, fresh.at(head).first,
                     fresh.at(head).count)) {
        ++head;
    }
    int oldEnd = was.size();
    int newEnd = fresh.size();
    while (oldEnd > head && newEnd > head &&
           sameRange(was.at(oldEnd - 1).first, was.at(oldEnd - 1).count, fresh.at(newEnd - 1).first,
                     fresh.at(newEnd - 1).count)) {
        --oldEnd;
        --newEnd;
    }

    const int removed = oldEnd - head;
    const int added = newEnd - head;

    // Пачка просто выросла или укоротилась (в ход дописали вызов): шаг
    // остаётся на своём месте. Пересобирать его нельзя — лестница мигала бы
    // на каждом вызове инструмента.
    const bool kept = removed == 1 && added == 1 && was.at(head).model &&
                      rangesOverlap(was.at(head).first, was.at(head).count, fresh.at(head).first,
                                    fresh.at(head).count);

    if (!kept) {
        if (removed > 0) {
            beginRemoveRows(QModelIndex(), head, oldEnd - 1);
            for (int i = 0; i < removed; ++i) {
                if (m_steps.at(head).model)
                    doomed.append(m_steps.at(head).model);
                m_steps.removeAt(head);
            }
            endRemoveRows();
        }
        if (added > 0) {
            beginInsertRows(QModelIndex(), head, head + added - 1);
            for (int i = head; i < newEnd; ++i)
                m_steps.insert(i, withModel(fresh.at(i)));
            endInsertRows();
        }
    }

    // Оставшиеся на месте шаги: догоняем их номера и состав вызовов.
    for (int row = 0; row < m_steps.size(); ++row) {
        Step &step = m_steps[row];
        const Step &shape = fresh.at(row);
        if (step.first == shape.first && step.count == shape.count)
            continue;
        step.first = shape.first;
        step.count = shape.count;
        if (!step.model) // новый шаг — уже собран по месту
            continue;
        step.model->shift(oldToNew);
        step.model->syncTo(stepRows(step));
        step.model->notifyRenumbered();
        // Роли строки шага читаются с его самой свежей строки: она могла
        // смениться вместе с составом пачки. Роли перечислены точно: без них
        // dataChanged помечает изменившимися все роли, и делегат шага (а с ним
        // и вся лестница вызовов) перепривязывается целиком на каждой вставке.
        emit dataChanged(index(row, 0), index(row, 0),
                         {SourceRowRole, StepRowsRole, StepCountRole, StepOkRole, StepQuietRole});
    }

    release(doomed);
}

void ChatFeedModel::onRowsAboutToBeInserted(const QModelIndex &parent, int first, int last)
{
    if (parent.isValid() || !m_source)
        return;
    // Данных вставленных строк ещё нет — вид строки узнаем только после
    // вставки, поэтому здесь запоминаем диапазон.
    m_pending.append(PendingChange{first, last, m_source->rowCount(), true});
}

void ChatFeedModel::onRowsInserted(const QModelIndex &parent)
{
    if (parent.isValid() || !m_source)
        return;
    PendingChange change;
    if (!takePending(true, &change) || change.last < change.first)
        return;
    const int added = change.last - change.first + 1;
    QVector<int> oldToNew(change.count);
    for (int row = 0; row < change.count; ++row)
        oldToNew[row] = row < change.first ? row : row + added;
    refresh(oldToNew);
}

void ChatFeedModel::onRowsAboutToBeRemoved(const QModelIndex &parent, int first, int last)
{
    if (parent.isValid() || !m_source)
        return;
    m_pending.append(PendingChange{first, last, m_source->rowCount(), false});
}

void ChatFeedModel::onRowsRemoved(const QModelIndex &parent)
{
    if (parent.isValid() || !m_source)
        return;
    PendingChange change;
    if (!takePending(false, &change) || change.last < change.first)
        return;
    const int gone = change.last - change.first + 1;
    QVector<int> oldToNew(change.count);
    for (int row = 0; row < change.count; ++row) {
        if (row < change.first)
            oldToNew[row] = row;
        else if (row <= change.first + gone - 1)
            oldToNew[row] = -1;
        else
            oldToNew[row] = row - gone;
    }
    refresh(oldToNew);
}

// Вложенные изменения закрываются в обратном порядке: ищем ближайшую к концу
// запись того же вида. Несошедшиеся записи (источник съел сигнал или его
// прислал кто-то третий) выбрасываем — иначе чужой диапазон уехал бы в
// следующий пересчёт ленты.
bool ChatFeedModel::takePending(bool insert, PendingChange *out)
{
    while (!m_pending.isEmpty()) {
        const PendingChange change = m_pending.takeLast();
        if (change.insert != insert)
            continue;
        if (out)
            *out = change;
        return true;
    }
    return false;
}

void ChatFeedModel::onSourceReset()
{
    // Незакрытые диапазоны после сброса уже ничего не значат.
    m_pending.clear();
    resetFromSource();
}

void ChatFeedModel::onSourceDataChanged(const QModelIndex &topLeft, const QModelIndex &bottomRight,
                                        const QList<int> &roles)
{
    if (!topLeft.isValid() || !bottomRight.isValid())
        return;
    for (int sourceRow = topLeft.row(); sourceRow <= bottomRight.row(); ++sourceRow) {
        const int row = rowOfSourceRow(sourceRow);
        if (row < 0)
            continue;
        const Step &step = m_steps.at(row);
        // Вызов внутри шага — своей строке его модели.
        if (step.model)
            step.model->notify(sourceRow, roles);
        // Роли строки шага читаются с самой свежей его строки, но лента (HTML)
        // собирает шаг из всех ступеней: её подпись и разметка зависят и от
        // прочих строк, поэтому наружу говорим о любой из них — иначе клик по
        // карточке внутри шага не перерисовывал бы её.
        emit dataChanged(index(row, topLeft.column()), index(row, bottomRight.column()), roles);
    }
}
