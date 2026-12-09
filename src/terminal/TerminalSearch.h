#pragma once

#include <QString>
#include <QVector>

class VtScreen;

// Поиск по экрану и истории терминала — чистый C++: только VtScreen и строка.
// Ни PTY, ни рисования, поэтому проверяется тестом (сам TerminalItem —
// QQuickPaintedItem — так не проверить).
//
// Текст строки собирается тем же способом, что копирование выделения
// (TerminalItem::selectedText): широкий символ даёт один символ, вторая
// половина его ячейки пропускается, хвостовые пробелы срезаны. Правило простое:
// что можно скопировать — то и находится.
namespace TerminalSearch {

struct Hit
{
    // Координаты VtScreen::cellAt: 0 — верх видимой сетки, отрицательные —
    // история (-scrollbackCount() — самая старая сохранённая строка).
    int row = 0;
    int column = 0;
    // Длина в ячейках, а не в символах строки: подсветка рисуется по сетке,
    // и широкий символ занимает в ней две ячейки.
    int length = 0;

    bool operator==(const Hit &other) const = default;
};

// Текст строки без хвостовых пробелов. За пределами экрана и истории — пустая
// строка (cellAt отдаёт там пробелы).
QString rowText(const VtScreen &screen, int row);

// Вхождения сверху вниз: сначала история от старой к новой, потом экран.
// Перекрывающиеся вхождения видны («aa» в «aaaa» — два, как в редакторе).
// Пустая игла — пустой список: иначе поиск подсветил бы всю сетку.
QVector<Hit> findAll(const VtScreen &screen, const QString &needle,
                     bool caseSensitive = false);

} // namespace TerminalSearch
