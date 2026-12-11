#include "app/FileSymbolsModel.h"

#include <QVariantMap>

#include <algorithm>
#include <utility>

namespace {

// Потолок строк островка: карта сгенерированного заголовка — это тысячи
// объявлений, и список из них не читается ни глазом, ни стрелкой. Палитра
// держит свой такой же потолок; здесь он свой, потому что островок живёт
// дольше палитры и перерисовывается на каждое движение.
constexpr int kOutlineRows = 500;

} // namespace

FileSymbolsModel::FileSymbolsModel(QObject *parent) : QObject(parent) {}

void FileSymbolsModel::setPath(const QString &path)
{
    if (path == m_path)
        return;
    m_path = path;
    // Прежняя карта — чужого файла: строки и границы не те.
    m_items.clear();
    m_fromServer = false;
    // Заметка пересчитывается вместе со строками: пустой список объясняет себя
    // («Нет открытого файла» / «Объявлений не нашлось»), а не молчит.
    rebuildRows();
    ++m_revision;
    emit mapChanged();
    emit rowsChanged();
}

void FileSymbolsModel::setQuery(const QString &query)
{
    if (query == m_query)
        return;
    m_query = query;
    rebuildRows();
    emit rowsChanged();
}

FileSymbolsModel::Item FileSymbolsModel::itemFrom(const QVariantMap &symbol)
{
    Item item;
    item.name = symbol.value(QStringLiteral("name")).toString();
    item.container = symbol.value(QStringLiteral("container")).toString();
    item.kind = symbol.value(QStringLiteral("kindName")).toString();
    item.detail = symbol.value(QStringLiteral("detail")).toString();
    // Глубже восьми уровней не бывает даже в шаблонах, а отрицательная глубина
    // сдвинула бы строку влево за край островка.
    item.depth = qBound(0, symbol.value(QStringLiteral("depth")).toInt(), 8);
    item.line = qMax(0, symbol.value(QStringLiteral("line")).toInt());
    // Конец объявления: у ответа сервера строка имени (selectionRange) и конец
    // тела (range) — разные поля, поэтому берётся blockEndLine, а нет его — то,
    // что есть.
    const QVariant block = symbol.value(QStringLiteral("blockEndLine"));
    item.endLine = block.isValid() ? block.toInt() : symbol.value(QStringLiteral("endLine")).toInt();
    if (item.endLine < item.line)
        item.endLine = item.line;
    return item;
}

void FileSymbolsModel::applySymbols(const QString &path, const QVariantList &items, bool fromServer)
{
    // Карта чужого файла: активная вкладка уже другая.
    if (path.isEmpty() || path != m_path)
        return;
    if (fromServer) {
        m_fromServer = true;
        // Пустой ответ сервера (индекс ещё греется, язык разобран не до конца)
        // не стирает свою карту: «объявлений нет» было бы неправдой там, где
        // они есть.
        if (!items.isEmpty()) {
            m_items.clear();
            m_items.reserve(items.size());
            for (const QVariant &value : items)
                m_items.append(itemFrom(value.toMap()));
        }
    } else {
        // Своя карта опоздала: сервер уже ответил, и его границы точнее.
        if (m_fromServer)
            return;
        m_items.clear();
        m_items.reserve(items.size());
        for (const QVariant &value : items)
            m_items.append(itemFrom(value.toMap()));
    }
    ++m_revision;
    rebuildRows();
    emit mapChanged();
    emit rowsChanged();
}

void FileSymbolsModel::rebuildRows()
{
    QVariantList out;
    out.reserve(qMin(m_items.size(), kOutlineRows));
    for (const Item &item : std::as_const(m_items)) {
        if (item.name.isEmpty())
            continue;
        if (!m_query.isEmpty() && !item.name.contains(m_query, Qt::CaseInsensitive) &&
            !item.container.contains(m_query, Qt::CaseInsensitive) &&
            !item.kind.contains(m_query, Qt::CaseInsensitive)) {
            continue;
        }
        QVariantMap row;
        row.insert(QStringLiteral("name"), item.name);
        // Подпись строки — где объявлено и что это: одинаковые имена методов у
        // разных классов иначе не различить. Вид приходит только от сервера.
        QString where = item.container;
        if (!item.kind.isEmpty())
            where = where.isEmpty() ? item.kind : where + QStringLiteral(" · ") + item.kind;
        row.insert(QStringLiteral("dir"), where);
        row.insert(QStringLiteral("depth"), item.depth);
        // Строки карты считаются с нуля, gotoLine — с единицы.
        row.insert(QStringLiteral("line"), item.line + 1);
        out.append(row);
        if (out.size() >= kOutlineRows)
            break;
    }
    m_rows = out;

    if (!m_rows.isEmpty()) {
        m_note.clear();
    } else if (!m_items.isEmpty()) {
        m_note = tr("Ничего не найдено");
    } else if (m_path.isEmpty()) {
        m_note = tr("Нет открытого файла");
    } else if (m_fromServer) {
        m_note = tr("Сервер не нашёл объявлений в файле");
    } else {
        m_note = tr("Объявлений в файле не нашлось");
    }
}

QVariantList FileSymbolsModel::crumbs(int line) const
{
    QVariantList out;
    if (line <= 0 || m_items.isEmpty())
        return out;
    // Карта считает строки с нуля, каретка редактора — с единицы.
    const int target = line - 1;

    // Кандидаты — объявления, накрывающие строку: вложенность видна по их
    // границам, поэтому дерево разбора здесь не нужно. Соседи одну строку
    // накрывать не могут, так что цепочка — это их глубина по возрастанию.
    QVector<int> found;
    found.reserve(m_items.size());
    for (int i = 0; i < m_items.size(); ++i) {
        const Item &item = m_items.at(i);
        if (item.line <= target && target <= item.endLine)
            found.append(i);
    }
    std::sort(found.begin(), found.end(), [this](int left, int right) {
        const Item &first = m_items.at(left);
        const Item &second = m_items.at(right);
        if (first.depth != second.depth)
            return first.depth < second.depth;
        // Одна глубина при наложении (сервер бывает странным) — внешнее первым.
        return first.line < second.line;
    });

    // Цепочка — по одному объявлению на глубину: два на одной глубине накрывали
    // бы строку одновременно только в кривой карте.
    int lastDepth = -1;
    out.reserve(found.size());
    for (int index : std::as_const(found)) {
        const Item &item = m_items.at(index);
        if (item.depth <= lastDepth)
            continue;
        lastDepth = item.depth;
        QVariantMap crumb;
        crumb.insert(QStringLiteral("name"), item.name);
        crumb.insert(QStringLiteral("line"), item.line + 1);
        if (!item.kind.isEmpty())
            crumb.insert(QStringLiteral("kind"), item.kind);
        out.append(crumb);
    }
    return out;
}

int FileSymbolsModel::lineAt(int row) const
{
    if (row < 0 || row >= m_rows.size())
        return 0;
    return m_rows.at(row).toMap().value(QStringLiteral("line")).toInt();
}
