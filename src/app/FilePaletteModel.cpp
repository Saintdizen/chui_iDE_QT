#include "app/FilePaletteModel.h"

#include "project/FileTreeModel.h"
#include "project/ProjectSearchModel.h"

#include <QFileInfo>
#include <QTimer>

namespace {

// Сколько строк показывать. Без запроса — меньше: полный обход проекта ради
// списка, который всё равно прокрутят, — лишняя работа (тот же довод, что был
// в палитре до префиксов).
constexpr int kFileRowsTyped = 200;
constexpr int kFileRowsEmpty = 50;
constexpr int kSymbolRows = 200;
constexpr int kSearchRows = 60;
// Пауза перед поиском по тексту: буква за буквой проход по дереву не нужен
// (у панели Ctrl+Shift+F та же пауза).
constexpr int kSearchDebounceMs = 250;

// Режим по первому символу запроса. Префикс — часть поля: отдельного
// сочетания клавиш нет, `Ctrl+P` открывает сразу «всё».
FilePaletteModel::Mode modeOf(const QString &query, QString *needle)
{
    if (query.startsWith(QLatin1Char(':'))) {
        *needle = query.mid(1);
        return FilePaletteModel::Line;
    }
    if (query.startsWith(QLatin1Char('@'))) {
        *needle = query.mid(1);
        return FilePaletteModel::Symbol;
    }
    if (query.startsWith(QLatin1Char('#'))) {
        *needle = query.mid(1);
        return FilePaletteModel::Text;
    }
    *needle = query;
    return FilePaletteModel::Files;
}

} // namespace

FilePaletteModel::FilePaletteModel(QObject *parent) : QObject(parent)
{
    m_searchTimer = new QTimer(this);
    m_searchTimer->setSingleShot(true);
    m_searchTimer->setInterval(kSearchDebounceMs);
    connect(m_searchTimer, &QTimer::timeout, this, [this]() {
        if (!m_search || m_mode != Text || m_needle.isEmpty())
            return;
        m_search->setQuery(m_needle);
        m_search->search();
        m_busy = m_search->searching();
        emit rowsChanged();
    });
    // Пустой список с первого же кадра: палитра может открыться и до того, как
    // ей дали дерево и поиск, а note без этого остался бы пустым.
    rebuild();
}

void FilePaletteModel::setTree(FileTreeModel *tree)
{
    m_tree = tree;
    rebuild();
}

void FilePaletteModel::setSearch(ProjectSearchModel *search)
{
    m_search = search;
    if (!m_search)
        return;
    // Строки поиска приходят, когда проход закончится: палитра показывает их
    // только в своём режиме — панель Ctrl+Shift+F её не касается.
    connect(m_search, &ProjectSearchModel::resultChanged, this, [this]() {
        if (m_mode == Text)
            rebuild();
    });
    connect(m_search, &ProjectSearchModel::searchingChanged, this, [this]() {
        if (m_mode == Text)
            rebuild();
    });
}

QString FilePaletteModel::modeName() const
{
    switch (m_mode) {
    case Line: return QStringLiteral("line");
    case Symbol: return QStringLiteral("symbol");
    case Text: return QStringLiteral("text");
    case Files: break;
    }
    return QStringLiteral("files");
}

void FilePaletteModel::setQuery(const QString &query)
{
    if (query == m_query)
        return;
    m_query = query;

    QString needle;
    const Mode mode = modeOf(query, &needle);
    m_mode = mode;
    // Пробелы по краям не в счёт: `@ send` и `@send` — один и тот же символ.
    m_needle = needle.trimmed();
    emit queryChanged();
    rebuild();
}

void FilePaletteModel::setActivePath(const QString &path)
{
    if (path == m_activePath)
        return;
    m_activePath = path;
    // Карта принадлежала прежнему файлу: чужой ответ теперь не наш.
    m_symbols.clear();
    m_symbolsPath.clear();
    m_symbolsFromServer = false;
    m_symbolsAsked = false;
    emit activePathChanged();
    // В режиме файлов и поиска от активного файла ничего не зависит: лишнего
    // обхода проекта при каждом переключении вкладки не надо.
    if (m_mode == Line || m_mode == Symbol)
        rebuild();
}

void FilePaletteModel::reset()
{
    m_symbols.clear();
    m_symbolsPath.clear();
    m_symbolsFromServer = false;
    m_symbolsAsked = false;
    if (m_searchTimer)
        m_searchTimer->stop();
    if (m_search)
        m_search->clear();
    if (m_query.isEmpty()) {
        rebuild();
        return;
    }
    setQuery(QString());
}

void FilePaletteModel::rebuild()
{
    switch (m_mode) {
    case Line: rebuildLine(); break;
    case Symbol: rebuildSymbols(); break;
    case Text: rebuildText(); break;
    case Files: rebuildFiles(); break;
    }
    emit rowsChanged();
}

void FilePaletteModel::rebuildFiles()
{
    m_hint = tr("Имя файла или путь… — :строка, @символ, #текст по проекту");
    m_busy = false;
    m_rows = m_tree
                 ? m_tree->listFiles(m_needle, m_needle.isEmpty() ? kFileRowsEmpty : kFileRowsTyped)
                 : QVariantList();
    if (m_rows.isEmpty())
        m_note = tr("Ничего не найдено");
    else if (m_tree && m_tree->listTruncated())
        // Индекс путей упёрся в потолок: в проекте есть файлы, которых в
        // палитре нет. Молчать об этом — искать «где-то там» вслепую.
        m_note = tr("Показаны не все файлы: индекс проекта урезан");
    else
        m_note.clear();
}

void FilePaletteModel::rebuildLine()
{
    m_hint = tr("Номер строки в активном файле…");
    m_busy = false;
    m_rows.clear();
    const QString name = m_activePath.isEmpty() ? QString() : QFileInfo(m_activePath).fileName();
    if (m_activePath.isEmpty()) {
        m_note = tr("Активного файла нет — переходить некуда");
        return;
    }
    if (m_needle.isEmpty()) {
        m_note = tr("Строка в %1: наберите число и Enter").arg(name);
        return;
    }
    bool ok = false;
    const int line = m_needle.toInt(&ok);
    if (!ok || line <= 0) {
        m_note = tr("Строка — число, например :42");
        return;
    }
    m_note.clear();
    QVariantMap row;
    row.insert(QStringLiteral("name"), tr("Строка %1").arg(line));
    row.insert(QStringLiteral("dir"), name);
    // Верхнюю границу знает редактор (gotoLine зажимает номер в файл), здесь
    // только число из запроса.
    row.insert(QStringLiteral("path"), m_activePath);
    row.insert(QStringLiteral("line"), line);
    m_rows.append(row);
}

void FilePaletteModel::rebuildSymbols()
{
    m_hint = tr("Символ в активном файле…");
    if (m_activePath.isEmpty()) {
        m_rows.clear();
        m_busy = false;
        m_note = tr("Активного файла нет — символов негде искать");
        return;
    }
    if (m_symbolsPath != m_activePath) {
        m_symbols.clear();
        m_symbolsPath = m_activePath;
        m_symbolsFromServer = false;
        m_symbolsAsked = false;
    }
    // Спрашиваем один раз на файл: набор после @ фильтрует уже полученную карту.
    if (!m_symbolsAsked) {
        m_symbolsAsked = true;
        emit symbolsNeeded(m_activePath);
    }
    filterSymbols();
}

void FilePaletteModel::filterSymbols()
{
    QVariantList out;
    out.reserve(qMin(m_symbols.size(), kSymbolRows));
    for (const QVariant &value : m_symbols) {
        const QVariantMap symbol = value.toMap();
        const QString name = symbol.value(QStringLiteral("name")).toString();
        const QString container = symbol.value(QStringLiteral("container")).toString();
        if (!m_needle.isEmpty() && !name.contains(m_needle, Qt::CaseInsensitive) &&
            !container.contains(m_needle, Qt::CaseInsensitive)) {
            continue;
        }
        QVariantMap row;
        row.insert(QStringLiteral("name"), name);
        // Подпись строки: где объявлено и что это. Вид приходит только от
        // сервера — у своей карты его нет, и подпись остаётся контейнером.
        const QString kind = symbol.value(QStringLiteral("kindName")).toString();
        QString where = container;
        if (!kind.isEmpty())
            where = where.isEmpty() ? kind : where + QStringLiteral(" · ") + kind;
        row.insert(QStringLiteral("dir"), where);
        row.insert(QStringLiteral("path"), m_activePath);
        // Строки сервера и Skeleton считаются с нуля, gotoLine — с единицы.
        row.insert(QStringLiteral("line"), symbol.value(QStringLiteral("line")).toInt() + 1);
        row.insert(QStringLiteral("depth"), symbol.value(QStringLiteral("depth")).toInt());
        out.append(row);
        if (out.size() >= kSymbolRows)
            break;
    }
    m_rows = out;
    m_busy = m_symbols.isEmpty() && !m_symbolsFromServer;
    if (!m_rows.isEmpty())
        m_note.clear();
    else if (!m_symbols.isEmpty())
        m_note = tr("Ничего не найдено");
    else if (m_symbolsFromServer)
        m_note = tr("Сервер не нашёл объявлений в файле");
    else
        m_note = tr("Ждём карту файла от сервера…");
}

void FilePaletteModel::rebuildText()
{
    m_hint = tr("Текст по проекту…");
    if (!m_search) {
        m_rows.clear();
        m_busy = false;
        m_note = tr("Поиск по проекту недоступен");
        return;
    }
    if (m_needle.isEmpty()) {
        m_rows.clear();
        if (m_searchTimer)
            m_searchTimer->stop();
        m_search->clear();
        m_busy = false;
        m_note = tr("Наберите текст — найдём по всему проекту");
        return;
    }
    // Проход по дереву идёт в фоне, поэтому запрос уходит с паузой: буквы,
    // набранные подряд, — один поиск, а не пять. Пауза ставится только когда
    // запрос модели ещё не тот: иначе ответ на этот же запрос запускал бы
    // поиск заново — и так по кругу.
    if (m_searchTimer && m_search->query().trimmed() != m_needle)
        m_searchTimer->start();
    takeSearchRows();
    m_busy = m_search->searching();
    if (!m_rows.isEmpty())
        m_note.clear();
    else if (m_search->searching() || m_search->query().trimmed() != m_needle)
        m_note = tr("Ищем…");
    else
        m_note = tr("Ничего не найдено");
}

void FilePaletteModel::takeSearchRows()
{
    m_rows.clear();
    if (!m_search)
        return;
    // Строки принадлежат запросу модели: пока он другой (пауза ещё не вышла),
    // показывать их нельзя — список отставал бы на букву.
    if (m_search->query().trimmed() != m_needle)
        return;
    const int rows = qMin(m_search->count(), kSearchRows);
    m_rows.reserve(rows);
    for (int i = 0; i < rows; ++i) {
        const QVariantMap hit = m_search->rowInfo(i);
        QVariantMap row;
        // В строке палитры текст совпадения — по нему и узнают нужную.
        row.insert(QStringLiteral("name"), hit.value(QStringLiteral("text")));
        row.insert(QStringLiteral("dir"), tr("%1:%2")
                                              .arg(hit.value(QStringLiteral("file")).toString())
                                              .arg(hit.value(QStringLiteral("line")).toInt()));
        row.insert(QStringLiteral("path"), hit.value(QStringLiteral("path")));
        // Строки индекса уже с единицы — как у gotoLine.
        row.insert(QStringLiteral("line"), hit.value(QStringLiteral("line")).toInt());
        m_rows.append(row);
    }
}

void FilePaletteModel::applySymbols(const QVariantList &items, bool fromServer)
{
    if (m_activePath.isEmpty() || m_symbolsPath != m_activePath)
        return;
    if (fromServer) {
        m_symbolsFromServer = true;
        // Пустой ответ сервера (индекс ещё греется) не стирает свою карту:
        // «объявлений нет» было бы неправдой там, где они есть.
        if (!items.isEmpty())
            m_symbols = items;
    } else {
        // Своя карта опоздала: сервер уже ответил (у него точные границы и виды).
        if (m_symbolsFromServer)
            return;
        m_symbols = items;
    }
    if (m_mode != Symbol)
        return;
    filterSymbols();
    emit rowsChanged();
}

QVariantMap FilePaletteModel::rowAt(int row) const
{
    if (row < 0 || row >= m_rows.size())
        return {};
    return m_rows.at(row).toMap();
}

void FilePaletteModel::activate(int row)
{
    const QVariantMap info = rowAt(row);
    if (info.isEmpty())
        return;
    emit activated(info.value(QStringLiteral("path")).toString(),
                   info.value(QStringLiteral("line")).toInt());
}
