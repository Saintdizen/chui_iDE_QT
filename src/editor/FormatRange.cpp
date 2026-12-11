#include "editor/FormatRange.h"

#include <QTextBlock>
#include <QTextDocument>

namespace FormatRange {

Range fromSelection(const QTextDocument *document, int fromPosition, int toPosition)
{
    Range range;
    if (!document)
        return range;

    // characterCount включает служебный параграф в конце: за его край не пускаем
    // (иначе findBlock вернул бы недействительный блок).
    const int limit = qMax(0, document->characterCount() - 1);
    const int from = qBound(0, qMin(fromPosition, toPosition), limit);
    const int to = qBound(0, qMax(fromPosition, toPosition), limit);
    // Начала и конец совпали — выделения нет. Это не ошибка: та же клавиша без
    // выделения форматирует файл целиком, и решать это здесь незачем.
    if (from == to)
        return range;

    const QTextBlock fromBlock = document->findBlock(from);
    const QTextBlock toBlock = document->findBlock(to);
    if (!fromBlock.isValid() || !toBlock.isValid())
        return range;

    range.valid = true;
    // Целые строки: колонка начала нулевая, колонка конца — «до конца строки».
    range.startLine = fromBlock.blockNumber();
    range.startCharacter = 0;
    range.endLine = toBlock.blockNumber();
    range.endCharacter = kLineEndCharacter;

    // Конец стоит в нулевой колонке — эту строку не выделяли. Shift+Home внутри
    // строки 5 и Shift+↓, доведший выделение до начала строки 6, означают «5-я
    // строка», а не «5-я и 6-я».
    if (to == toBlock.position() && range.endLine > range.startLine)
        range.endLine = toBlock.previous().blockNumber();

    range.firstLine = range.startLine + 1;
    range.lastLine = range.endLine + 1;
    return range;
}

} // namespace FormatRange
