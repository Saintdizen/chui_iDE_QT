#include "document/LineDiff.h"

#include <QHash>
#include <QPair>
#include <QStringList>

namespace {

using Pairs = QVector<QPair<int, int>>;

// Наибольшая возрастающая подпоследовательность по второму полю пар.
// Кандидаты идут в порядке строк диска, а во вкладке их порядок обязан расти:
// иначе пары перекрестятся, и дифф покажет строки навыворот.
Pairs increasingBySecond(const Pairs &candidates)
{
    QVector<int> tails; // индексы в candidates: хвосты возрастающих цепочек
    QVector<int> previous(candidates.size(), -1);
    for (int i = 0; i < candidates.size(); ++i) {
        const int value = candidates.at(i).second;
        int lo = 0;
        int hi = int(tails.size());
        while (lo < hi) {
            const int mid = (lo + hi) / 2;
            if (candidates.at(tails.at(mid)).second < value)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo > 0)
            previous[i] = tails.at(lo - 1);
        if (lo == int(tails.size()))
            tails.append(i);
        else
            tails[lo] = i;
    }

    Pairs result;
    for (int i = tails.isEmpty() ? -1 : tails.last(); i >= 0; i = previous.at(i))
        result.prepend(candidates.at(i));
    return result;
}

// Якоря patience: строка, встречающаяся ровно по одному разу с каждой стороны,
// — надёжная точка совпадения. Повторяющиеся строки («», «}», «#include») в
// якоря не идут: именно они и дают сдвинутые диффы, где всё «изменилось».
Pairs patienceAnchors(const QStringList &a, int a0, int a1, const QStringList &b, int b0, int b1)
{
    // Значение — индекс первого вхождения, −1 — строка повторяется.
    QHash<QString, int> posA;
    posA.reserve(a1 - a0);
    for (int i = a0; i < a1; ++i) {
        auto it = posA.find(a.at(i));
        if (it == posA.end())
            posA.insert(a.at(i), i);
        else
            it.value() = -1;
    }
    QHash<QString, int> posB;
    posB.reserve(b1 - b0);
    for (int j = b0; j < b1; ++j) {
        auto it = posB.find(b.at(j));
        if (it == posB.end())
            posB.insert(b.at(j), j);
        else
            it.value() = -1;
    }

    Pairs candidates;
    for (int i = a0; i < a1; ++i) {
        if (posA.value(a.at(i), -1) != i)
            continue;
        const int j = posB.value(a.at(i), -1);
        if (j >= 0)
            candidates.append({i, j});
    }
    return increasingBySecond(candidates);
}

// Пары совпавших строк в порядке возрастания обеих сторон.
//
// Рекурсия, а не стек: участок делится якорями на части, и каждая часть
// обрабатывается между своими соседями. Глубина — по числу уровней деления
// (обычно единицы), потому что якорей в файле кода много и участки дробятся
// сразу на много частей, а не по строке за шаг.
// Потолок глубины рекурсии. Обещание «глубина обычно в единицах» держится не
// всегда: при одном якоре рекурсия уходит в остаток почти того же размера, и
// на файле с перемешанным порядком строк кадров набирается ~N/2 — для 100
// тыс. строк это переполнение стека, а не медленный дифф. Глубже считаем
// середину изменённой целиком: дифф грубее, но живой.
constexpr int kMaxDepth = 128;

void collectMatches(const QStringList &a, int a0, int a1, const QStringList &b, int b0, int b1,
                    Pairs *matches, int depth)
{
    // Общий префикс.
    while (a0 < a1 && b0 < b1 && a.at(a0) == b.at(b0)) {
        matches->append({a0, b0});
        ++a0;
        ++b0;
    }
    // Общий суффикс: считается сейчас, а в список попадает после середины.
    int aEnd = a1;
    int bEnd = b1;
    while (aEnd > a0 && bEnd > b0 && a.at(aEnd - 1) == b.at(bEnd - 1)) {
        --aEnd;
        --bEnd;
    }

    // Якорей нет — середина меняется целиком, и рекурсировать некуда: звать
    // себя с тем же отрезком — это бесконечная рекурсия, а не работа.
    const Pairs anchors = (depth < kMaxDepth && a0 < aEnd && b0 < bEnd)
                              ? patienceAnchors(a, a0, aEnd, b, b0, bEnd)
                              : Pairs{};
    if (!anchors.isEmpty()) {
        int nextA = a0;
        int nextB = b0;
        for (const auto &anchor : anchors) {
            collectMatches(a, nextA, anchor.first, b, nextB, anchor.second, matches, depth + 1);
            matches->append(anchor);
            nextA = anchor.first + 1;
            nextB = anchor.second + 1;
        }
        collectMatches(a, nextA, aEnd, b, nextB, bEnd, matches, depth + 1);
    }

    while (aEnd < a1) {
        matches->append({aEnd, bEnd});
        ++aEnd;
        ++bEnd;
    }
}

// Строка плоского списка до нарезки на участки: изменённые и неизменённые
// подряд, с номерами обеих сторон.
struct Line
{
    LineDiff::Kind kind = LineDiff::Kind::Context;
    QString text;
    int oldLine = 0;
    int newLine = 0;
};

// «12» или «12–14»: одна строка — без диапазона, иначе он читался бы как «12
// и ещё раз 12».
QString rangeText(int from, int to)
{
    return from == to ? QString::number(from) : QStringLiteral("%1–%2").arg(from).arg(to);
}

} // namespace

namespace LineDiff {

Result compare(const QString &disk, const QString &buffer, int context)
{
    Result result;

    // split, а не split с пропуском пустых: пустая строка в конце — это перевод
    // строки в конце файла, и «файл без него» отличается от «файл с ним».
    const QStringList a = disk.split(QLatin1Char('\n'));
    const QStringList b = buffer.split(QLatin1Char('\n'));

    Pairs matches;
    matches.reserve(qMin(a.size(), b.size()));
    collectMatches(a, 0, int(a.size()), b, 0, int(b.size()), &matches, 0);

    QVector<Line> flat;
    flat.reserve(a.size() + b.size());
    int ai = 0;
    int bi = 0;
    // Участок между соседними совпадениями: сначала строки диска (их нет во
    // вкладке), потом строки вкладки (их нет на диске) — как в обычном диффе.
    auto appendChanged = [&](int aEnd, int bEnd) {
        for (; ai < aEnd; ++ai) {
            flat.append({Kind::Removed, a.at(ai), ai + 1, 0});
            ++result.removed;
        }
        for (; bi < bEnd; ++bi) {
            flat.append({Kind::Added, b.at(bi), 0, bi + 1});
            ++result.added;
        }
    };
    for (const auto &match : matches) {
        appendChanged(match.first, match.second);
        flat.append({Kind::Context, a.at(match.first), match.first + 1, match.second + 1});
        ai = match.first + 1;
        bi = match.second + 1;
    }
    appendChanged(int(a.size()), int(b.size()));

    result.identical = (result.added == 0 && result.removed == 0);
    if (result.identical)
        return result;

    // Участки: правка плюс context строк вокруг. Участки, у которых контексты
    // смыкаются (между ними не длиннее 2*context неизменённых строк),
    // склеиваются — иначе между двумя заголовками стояла бы пара строк.
    const int shown = qMax(0, context);
    QVector<QPair<int, int>> blocks; // [начало, конец) по flat
    int row = 0;
    while (row < flat.size()) {
        int firstChange = row;
        while (firstChange < flat.size() && flat.at(firstChange).kind == Kind::Context)
            ++firstChange;
        if (firstChange >= flat.size())
            break;
        int lastChange = firstChange;
        for (int j = firstChange; j < flat.size() && j - lastChange <= 2 * shown; ++j) {
            if (flat.at(j).kind != Kind::Context)
                lastChange = j;
        }
        const int start = qMax(0, firstChange - shown);
        const int end = qMin(lastChange + 1 + shown, int(flat.size()));
        if (!blocks.isEmpty() && start <= blocks.last().second) {
            blocks.last().second = qMax(blocks.last().second, end);
        } else {
            blocks.append({start, end});
        }
        row = end;
    }
    result.hunks = int(blocks.size());

    result.rows.reserve(flat.size() + blocks.size());
    for (const auto &block : blocks) {
        int oldFrom = 0;
        int oldTo = 0;
        int newFrom = 0;
        int newTo = 0;
        for (int k = block.first; k < block.second; ++k) {
            const Line &line = flat.at(k);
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
        Row header;
        header.kind = Kind::Hunk;
        // Номер — по вкладке: читают её. У чистого удаления строк во вкладке
        // нет, тогда номер берётся с диска и об этом сказано прямо.
        header.text = newFrom > 0
            ? QStringLiteral("@@ во вкладке %1").arg(rangeText(newFrom, newTo))
            : QStringLiteral("@@ на диске %1 (строки удалены)").arg(rangeText(oldFrom, oldTo));
        result.rows.append(header);
        for (int k = block.first; k < block.second; ++k) {
            const Line &line = flat.at(k);
            result.rows.append({line.kind, line.text, line.oldLine, line.newLine});
        }
    }

    if (result.rows.size() > kMaxRows) {
        const int dropped = int(result.rows.size()) - kMaxRows;
        result.rows.resize(kMaxRows);
        Row note;
        note.kind = Kind::Note;
        note.text = QStringLiteral("… ещё %1 строк").arg(dropped);
        result.rows.append(note);
    }
    return result;
}

} // namespace LineDiff
