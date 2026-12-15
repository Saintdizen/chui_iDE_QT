#include "document/DocumentModel.h"

#include "document/CodeDocument.h"

DocumentModel::DocumentModel(QObject *parent)
    : QAbstractListModel(parent)
{
}

DocumentModel::~DocumentModel() = default;

int DocumentModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return m_documents.size();
}

QVariant DocumentModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_documents.size())
        return {};

    CodeDocument *doc = m_documents.at(index.row());
    if (!doc)
        return {};

    switch (role) {
    case FileNameRole:
        return doc->fileName();
    case FilePathRole:
        return doc->filePath();
    case TooltipRole:
        return doc->filePath().isEmpty() ? doc->title() : doc->filePath();
    case ModifiedRole:
        return doc->isModified();
    case ActiveRole:
        return index.row() == m_active;
    default:
        return {};
    }
}

QHash<int, QByteArray> DocumentModel::roleNames() const
{
    return {
        {FileNameRole, "fileName"},
        {FilePathRole, "filePath"},
        {TooltipRole, "tooltip"},
        {ModifiedRole, "modified"},
        {ActiveRole, "active"},
    };
}

void DocumentModel::setActiveIndex(int index)
{
    if (index < -1 || index >= m_documents.size() || index == m_active)
        return;

    const int previous = m_active;
    m_active = index;

    if (previous >= 0 && previous < m_documents.size())
        emit dataChanged(this->index(previous), this->index(previous), {ActiveRole});
    if (m_active >= 0 && m_active < m_documents.size())
        emit dataChanged(this->index(m_active), this->index(m_active), {ActiveRole});

    emit activeIndexChanged();
}

CodeDocument *DocumentModel::documentAt(int row) const
{
    if (row < 0 || row >= m_documents.size())
        return nullptr;
    return m_documents.at(row);
}

void DocumentModel::noteActivated(CodeDocument *document, bool fromMru)
{
    if (!document || rowOfDocument(document) < 0)
        return;
    m_mru.removeAll(document);
    m_mru.prepend(document);
    // Клик по вкладке, открытие файла, закрытие — обход начинается заново:
    // только сам обход (fromMru) продолжает свой снимок.
    if (!fromMru)
        resetMruCycle();
}

void DocumentModel::resetMruCycle()
{
    m_cycle.clear();
    m_cyclePos = 0;
}

void DocumentModel::normalizeMru()
{
    for (int i = m_mru.size() - 1; i >= 0; --i) {
        if (rowOfDocument(m_mru.at(i)) < 0)
            m_mru.removeAt(i);
    }
    if (CodeDocument *current = documentAt(m_active)) {
        m_mru.removeAll(current);
        m_mru.prepend(current);
    }
    for (CodeDocument *doc : std::as_const(m_documents)) {
        if (!m_mru.contains(doc))
            m_mru.append(doc);
    }
}

int DocumentModel::nextMruRow(int step)
{
    const int count = m_documents.size();
    if (count < 2 || step == 0)
        return -1;
    normalizeMru();

    // Снимок обхода живёт, только пока в нём те же вкладки: открыли, закрыли
    // или переставили — начинаем с истории.
    bool fresh = m_cycle.size() == count && !m_cycle.isEmpty();
    if (fresh) {
        for (CodeDocument *doc : std::as_const(m_documents)) {
            if (!m_cycle.contains(doc)) {
                fresh = false;
                break;
            }
        }
    }
    if (!fresh) {
        m_cycle = m_mru;
        m_cyclePos = 0;
    }

    m_cyclePos = ((m_cyclePos + step) % count + count) % count;
    return rowOfDocument(m_cycle.at(m_cyclePos));
}

int DocumentModel::indexOfDocument(const CodeDocument *doc) const
{
    return rowOfDocument(doc);
}

int DocumentModel::rowOfDocument(const CodeDocument *doc) const
{
    if (!doc)
        return -1;
    for (int i = 0; i < m_documents.size(); ++i) {
        if (m_documents.at(i) == doc)
            return i;
    }
    return -1;
}

void DocumentModel::refreshModifiedCount()
{
    int count = 0;
    for (CodeDocument *doc : std::as_const(m_documents)) {
        if (doc && doc->isModified())
            ++count;
    }
    if (count == m_modifiedCount)
        return;
    m_modifiedCount = count;
    emit modifiedCountChanged();
}

int DocumentModel::append(CodeDocument *document)
{
    if (!document)
        return -1;

    const int row = m_documents.size();
    beginInsertRows(QModelIndex(), row, row);
    m_documents.append(document);
    endInsertRows();

    connect(document, &CodeDocument::modificationChanged, this,
            &DocumentModel::onDocumentModifiedChanged, Qt::UniqueConnection);

    // «Сохранить как» меняет путь и имя файла — вкладка должна это увидеть.
    connect(document, &CodeDocument::filePathChanged, this, [this, document]() {
        const int row = rowOfDocument(document);
        if (row < 0)
            return;
        const QModelIndex idx = index(row, 0);
        emit dataChanged(idx, idx, {FileNameRole, FilePathRole, TooltipRole});
    });

    // Вкладка приходит уже правленной (снимок сессии, восстановление буфера).
    refreshModifiedCount();
    emit countChanged();
    return row;
}

CodeDocument *DocumentModel::takeDocument(int row)
{
    if (row < 0 || row >= m_documents.size())
        return nullptr;

    CodeDocument *doc = m_documents.at(row);
    if (doc)
        disconnect(doc, nullptr, this, nullptr);
    // Закрытой вкладки в истории нет: иначе обход звал бы на пустую строку.
    m_mru.removeAll(doc);
    if (m_cycle.contains(doc))
        resetMruCycle();

    beginRemoveRows(QModelIndex(), row, row);
    m_documents.removeAt(row);
    endRemoveRows();

    if (m_active == row) {
        m_active = m_documents.isEmpty() ? -1 : qMin(row, m_documents.size() - 1);
        emit activeIndexChanged();
    } else if (m_active > row) {
        --m_active;
        emit activeIndexChanged();
    }

    refreshModifiedCount();
    emit countChanged();
    return doc;
}

bool DocumentModel::moveRow(int from, int to)
{
    if (from < 0 || to < 0 || from >= m_documents.size() || to >= m_documents.size() || from == to)
        return false;

    // Активную вкладку помним документом: её номер после перестановки другой.
    CodeDocument *active =
        (m_active >= 0 && m_active < m_documents.size()) ? m_documents.at(m_active) : nullptr;
    // beginMoveRows ждёт номер строки, ПЕРЕД которой встанет вкладка, причём
    // ещё в старом порядке: при переносе вправо это to + 1, влево — to.
    const int destination = to > from ? to + 1 : to;
    if (!beginMoveRows(QModelIndex(), from, from, QModelIndex(), destination))
        return false;
    m_documents.move(from, to);
    endMoveRows();

    // Подсветка активной вкладки и Ctrl+Tab считают по номеру — его надо
    // пересчитать, иначе они указывали бы на соседнюю.
    const int row = rowOfDocument(active);
    if (row < 0 || row == m_active)
        return true;
    const int previous = m_active;
    m_active = row;
    if (previous >= 0 && previous < m_documents.size())
        emit dataChanged(index(previous), index(previous), {ActiveRole});
    emit dataChanged(index(m_active), index(m_active), {ActiveRole});
    emit activeIndexChanged();
    return true;
}

void DocumentModel::removeAt(int row)
{
    if (CodeDocument *doc = takeDocument(row))
        doc->deleteLater();
}

void DocumentModel::clear()
{
    if (m_documents.isEmpty())
        return;

    beginResetModel();
    for (CodeDocument *doc : std::as_const(m_documents)) {
        if (doc)
            disconnect(doc, nullptr, this, nullptr);
    }
    m_documents.clear();
    m_active = -1;
    m_mru.clear();
    resetMruCycle();
    endResetModel();

    refreshModifiedCount();
    emit countChanged();
    emit activeIndexChanged();
}

void DocumentModel::onDocumentModifiedChanged(bool)
{
    // Правка приходит от CodeDocument; обновляем ровно одну строку и ровно одну роль.
    const int row = rowOfDocument(qobject_cast<CodeDocument *>(sender()));
    if (row < 0)
        return;
    const QModelIndex idx = index(row, 0);
    emit dataChanged(idx, idx, {ModifiedRole});
    // Флаг «есть несохранённое» — единственное, что меняет сводное число.
    refreshModifiedCount();
}
