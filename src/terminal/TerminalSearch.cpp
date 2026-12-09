#include "terminal/TerminalSearch.h"

#include "terminal/VtScreen.h"

namespace TerminalSearch {
namespace {

// Строка и карта «индекс в строке → ячейка». Широкий символ занимает две
// ячейки сетки, и без карты подсветка уезжала бы влево на каждом таком символе.
struct Row
{
    QString text;
    QVector<int> cell;  // ячейка, с которой начинается символ
    QVector<int> width; // сколько ячеек занимает символ (1 или 2)
};

Row makeRow(const VtScreen &screen, int row)
{
    Row out;
    const int columns = screen.columns();
    out.text.reserve(columns);
    out.cell.reserve(columns);
    out.width.reserve(columns);
    for (int column = 0; column < columns; ++column) {
        const VtScreen::Cell cell = screen.cellAt(row, column);
        if (cell.wide == 2)
            continue; // вторая половина широкого символа — своего символа у неё нет
        const char32_t codepoint = cell.ch;
        out.text += QString::fromUcs4(&codepoint, 1);
        out.cell.append(column);
        out.width.append(cell.wide == 1 ? 2 : 1);
    }
    // Хвост из пробелов не ищем: в сетке он есть, а в строке его нет.
    while (!out.text.isEmpty() && out.text.endsWith(QLatin1Char(' '))) {
        out.text.chop(1);
        out.cell.removeLast();
        out.width.removeLast();
    }
    return out;
}

} // namespace

QString rowText(const VtScreen &screen, int row)
{
    return makeRow(screen, row).text;
}

QVector<Hit> findAll(const VtScreen &screen, const QString &needle, bool caseSensitive)
{
    QVector<Hit> hits;
    if (needle.isEmpty())
        return hits;

    // Регистр сравнивает сам indexOf (Qt::CaseInsensitive), а не заранее
    // сложенная копия строки: складывание регистра у редких букв меняет длину
    // («ß» → «ss»), и карта ячеек после него разъехалась бы с подсветкой.
    const Qt::CaseSensitivity sense = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    for (int row = -screen.scrollbackCount(); row < screen.rows(); ++row) {
        const Row line = makeRow(screen, row);
        if (line.text.size() < needle.size())
            continue;
        int from = 0;
        while (from <= line.text.size() - needle.size()) {
            const int at = line.text.indexOf(needle, from, sense);
            if (at < 0)
                break;
            const int last = at + needle.size() - 1;
            const int firstCell = line.cell.at(at);
            const int lastCell = line.cell.at(last) + line.width.at(last);
            hits.append(Hit{row, firstCell, lastCell - firstCell});
            // Шаг на длину иглы, а не на символ: перекрывающиеся вхождения
            // («aa» в «aaaa») — это одно и то же место, и поиск в редакторе
            // (CodeEditorItem::findMatches) считает так же.
            from = at + qMax(1, int(needle.size()));
        }
    }
    return hits;
}

} // namespace TerminalSearch
