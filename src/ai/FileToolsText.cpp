#include "ai/FileToolsText.h"

namespace FileTools::text {

// Текст файла в том виде, в каком его видит модель: CRLF и одиночный CR — как \n
// (эквивалент QIODevice::Text, но байты для отпечатка читаются без флагов).
QString toLf(const QString &text)
{
    QString normalized = text;
    normalized.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return normalized;
}

int indentWidth(const QString &line)
{
    int width = 0;
    for (const QChar c : line) {
        if (c == QLatin1Char(' '))
            ++width;
        else if (c == QLatin1Char('\t'))
            width += 4;
        else
            break;
    }
    return width;
}

bool startsWithOneOf(const QString &text, const QStringList &prefixes)
{
    for (const QString &prefix : prefixes) {
        if (text.startsWith(prefix))
            return true;
    }
    return false;
}

// Модель присылает фрагменты с \n, а его find мог быть скопирован из файла
// с CRLF: без нормализации одинаковый текст не совпал бы.
void normalizeEol(QString *text)
{
    text->replace(QLatin1String("\r\n"), QLatin1String("\n"));
    text->replace(QLatin1Char('\r'), QLatin1Char('\n'));
}

QVector<int> lineStartsOf(const QString &text)
{
    QVector<int> starts;
    starts.append(0);
    for (int i = text.indexOf(QLatin1Char('\n')); i >= 0;
         i = text.indexOf(QLatin1Char('\n'), i + 1))
        starts.append(i + 1);
    return starts;
}

int offsetAtLspPosition(const QString &text, const QVector<int> &lineStarts, int line,
                        int character)
{
    if (line < 0 || line >= lineStarts.size())
        return -1;
    int offset = lineStarts.at(line);
    int remaining = qMax(0, character);
    while (remaining > 0 && offset < text.size() && text.at(offset) != QLatin1Char('\n')) {
        ++offset;
        --remaining;
    }
    // Колонка за концом строки — не позиция, а ошибка в ответе сервера.
    return remaining > 0 ? -1 : offset;
}

// Сколько символов влезает в байтовый бюджет: возвращает границу среза.
// Суррогатную пару не разрываем — половина символа на конце вывода это
// испорченный UTF-8, который модель прочитает как «?».
int cutByBytes(const QString &text, int limit)
{
    int used = 0;
    int cut = 0;
    const QChar *data = text.constData();
    const int size = text.size();
    while (cut < size) {
        const ushort unit = data[cut].unicode();
        int step = 3;
        int chars = 1;
        if (unit < 0x80) {
            step = 1;
        } else if (unit < 0x800) {
            step = 2;
        } else if (QChar::isHighSurrogate(unit) && cut + 1 < size &&
                   data[cut + 1].isLowSurrogate()) {
            step = 4;
            chars = 2;
        }
        if (used + step > limit)
            break;
        used += step;
        cut += chars;
    }
    return cut;
}

} // namespace FileTools::text