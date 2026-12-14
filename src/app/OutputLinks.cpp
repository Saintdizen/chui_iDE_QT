#include "app/OutputLinks.h"

#include "project/ProjectPath.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>

namespace OutputLinks {
namespace {

// Символы пути. Точка и дефис входят: «src/my-file.cpp», «./x.py».
bool isPathChar(QChar c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('.') ||
           c == QLatin1Char('-') || c == QLatin1Char('+') || c == QLatin1Char('/') ||
           c == QLatin1Char('\\') || c == QLatin1Char('~');
}

// Перед началом пути стоит что-то, что путём не является: пробел, кавычка,
// скобка, двоеточие («--> src/x.rs») или начало строки.
bool isBoundaryChar(QChar c)
{
    return c.isSpace() || c == QLatin1Char('"') || c == QLatin1Char('\'') ||
           c == QLatin1Char('(') || c == QLatin1Char('[') || c == QLatin1Char('{') ||
           c == QLatin1Char('<') || c == QLatin1Char('>') || c == QLatin1Char('=') ||
           c == QLatin1Char(',') || c == QLatin1Char(';') || c == QLatin1Char(':') ||
           c == QLatin1Char('`') || c == QLatin1Char('|');
}

// Расширения из одной буквы, которые встречаются у исходников (main.c, x.h).
// Односимвольное расширение вне этого списка — скорее «e.g» из прозы.
bool isSingleLetterSource(QChar c)
{
    static const QString letters = QStringLiteral("chmsS");
    return letters.contains(c);
}

// Похоже ли на имя файла: в последнем сегменте точка и правдоподобное
// расширение. Отсеивает числа (1.2.3, 0.5s), флаги (--target) и слова с
// точкой в конце (конец предложения).
bool looksLikeFile(const QString &path)
{
    if (path.isEmpty())
        return false;
    // Дефис и плюс в начале — метка диффа (+++ b/x.cpp), а не путь.
    if (path.startsWith(QLatin1Char('-')) || path.startsWith(QLatin1Char('+')))
        return false;

    const int slash =
        std::max(path.lastIndexOf(QLatin1Char('/')), path.lastIndexOf(QLatin1Char('\\')));
    const QString name = slash >= 0 ? path.mid(slash + 1) : path;
    const int dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0 || dot == name.size() - 1)
        return false;

    const QString stem = name.left(dot);
    const QString suffix = name.mid(dot + 1);
    if (suffix.size() > 6)
        return false;
    bool suffixHasLetter = false;
    for (const QChar c : suffix) {
        if (!c.isLetterOrNumber())
            return false;
        if (c.isLetter())
            suffixHasLetter = true;
    }
    if (!suffixHasLetter)
        return false;
    if (suffix.size() == 1 && !isSingleLetterSource(suffix.at(0)))
        return false;

    // Стем без букв — «1.2.3», «3.14», «0.5s»: числа, а не файлы.
    for (const QChar c : stem) {
        if (c.isLetter() || c == QLatin1Char('_'))
            return true;
    }
    return false;
}

// Номер строки и столбца сразу после пути. end — докуда тянется кликабельная
// часть: только цифры, без завершающего двоеточия.
struct Suffix
{
    int end = 0;
    int line = 0;
    int column = 0;
};

Suffix parseSuffix(const QString &line, int position)
{
    Suffix suffix;
    suffix.end = position;
    if (position >= line.size())
        return suffix;

    const QChar next = line.at(position);
    if (next == QLatin1Char(':')) {
        int digits = position + 1;
        int stop = digits;
        while (stop < line.size() && line.at(stop).isDigit())
            ++stop;
        if (stop == digits || stop - digits > 6)
            return suffix; // «path: message» — двоеточие есть, числа нет
        suffix.line = line.mid(digits, stop - digits).toInt();
        suffix.end = stop;
        if (stop < line.size() && line.at(stop) == QLatin1Char(':')) {
            const int columnStart = stop + 1;
            int columnStop = columnStart;
            while (columnStop < line.size() && line.at(columnStop).isDigit())
                ++columnStop;
            if (columnStop > columnStart && columnStop - columnStart <= 4) {
                suffix.column = line.mid(columnStart, columnStop - columnStart).toInt();
                suffix.end = columnStop;
            }
        }
        return suffix;
    }

    // MSVC: «путь(12,5)» и «путь(12)».
    if (next == QLatin1Char('(')) {
        int stop = position + 1;
        const int lineStart = stop;
        while (stop < line.size() && line.at(stop).isDigit())
            ++stop;
        if (stop == lineStart || stop - lineStart > 6)
            return suffix;
        const int number = line.mid(lineStart, stop - lineStart).toInt();
        int column = 0;
        int after = stop;
        if (after < line.size() && line.at(after) == QLatin1Char(',')) {
            const int columnStart = after + 1;
            int columnStop = columnStart;
            while (columnStop < line.size() && line.at(columnStop).isDigit())
                ++columnStop;
            if (columnStop == columnStart || columnStop - columnStart > 4)
                return suffix;
            column = line.mid(columnStart, columnStop - columnStart).toInt();
            after = columnStop;
        }
        if (after >= line.size() || line.at(after) != QLatin1Char(')'))
            return suffix;
        suffix.line = number;
        suffix.column = column;
        suffix.end = after + 1;
    }
    return suffix;
}

// Traceback Python: File "путь", line 12. Номер стоит после кавычки и слова, а
// не сразу за путём, поэтому разбирается отдельно. Кликабельной остаётся
// только путь — кавычка и «line 12» в ссылку не входят.
int lineAfterWord(const QString &line, int position)
{
    int p = position;
    if (p < line.size() && (line.at(p) == QLatin1Char('"') || line.at(p) == QLatin1Char('\'')))
        ++p;
    while (p < line.size() && (line.at(p).isSpace() || line.at(p) == QLatin1Char(',')))
        ++p;
    if (line.mid(p, 4).compare(QStringLiteral("line"), Qt::CaseInsensitive) != 0)
        return 0;
    p += 4;
    if (p >= line.size() || !line.at(p).isSpace())
        return 0;
    while (p < line.size() && line.at(p).isSpace())
        ++p;
    const int start = p;
    while (p < line.size() && line.at(p).isDigit())
        ++p;
    if (p == start || p - start > 6)
        return 0;
    return line.mid(start, p - start).toInt();
}

// Стоит ли за кандидатом ссылка: имя файла, и при этом не метка диффа и не
// адрес в сети. Правила здесь, а не в looksLikeFile(): им нужен контекст
// строки, а не только само слово.
bool isClickable(const QString &line, int start, const QString &path)
{
    if (!looksLikeFile(path))
        return false;

    // Метка диффа: «+++ b/x.cpp» и «--- a/x.cpp». Ровно три знака: две
    // черты перед путём — это стрелка rust (--> src/x.rs), после неё путь
    // настоящий.
    int back = start;
    while (back > 0 && line.at(back - 1).isSpace())
        --back;
    if (back > 0) {
        const QChar marker = line.at(back - 1);
        if (marker == QLatin1Char('+') || marker == QLatin1Char('-')) {
            int run = 0;
            while (back - run > 0 && line.at(back - run - 1) == marker)
                ++run;
            if (run == 3)
                return false;
        }
    }

    // «//хост/путь» — адрес (protocol-relative). Три и больше косых — уже
    // путь: file:///tmp/x.py значит /tmp/x.py.
    if (path.startsWith(QStringLiteral("//")) && !path.startsWith(QStringLiteral("///")))
        return false;

    return true;
}

} // namespace

QVector<Link> inLine(const QString &line)
{
    QVector<Link> links;
    int i = 0;
    while (i < line.size()) {
        const QChar c = line.at(i);
        if (!isPathChar(c) || (i > 0 && !isBoundaryChar(line.at(i - 1)))) {
            ++i;
            continue;
        }
        int stop = i;
        while (stop < line.size() && isPathChar(line.at(stop)))
            ++stop;
        const QString path = line.mid(i, stop - i);
        if (!isClickable(line, i, path)) {
            i = stop;
            continue;
        }

        const Suffix suffix = parseSuffix(line, stop);
        int number = suffix.line;
        const int column = suffix.column;
        if (number == 0)
            number = lineAfterWord(line, stop);
        // Ссылкой считается либо «путь:строка», либо путь с каталогом:
        // одинокое «README.md» в прозе — слово, а не файл.
        const bool hasDirectory =
            path.contains(QLatin1Char('/')) || path.contains(QLatin1Char('\\'));
        if (number == 0 && !hasDirectory) {
            i = stop;
            continue;
        }

        Link link;
        link.start = i;
        link.length = suffix.end - i;
        link.path = path;
        link.line = number;
        link.column = column;
        links.append(link);
        i = suffix.end;
    }
    return links;
}

Link at(const QString &text, int position)
{
    if (text.isEmpty())
        return {};
    const int offset = qBound(0, position, text.size());
    const int lineStart = offset > 0 ? text.lastIndexOf(QLatin1Char('\n'), offset - 1) + 1 : 0;
    int lineEnd = text.indexOf(QLatin1Char('\n'), offset);
    if (lineEnd < 0)
        lineEnd = text.size();
    const QString line = text.mid(lineStart, lineEnd - lineStart);
    const int column = offset - lineStart;
    const QVector<Link> links = inLine(line);
    for (const Link &link : links) {
        if (column >= link.start && column < link.start + link.length) {
            Link found = link;
            found.start += lineStart;
            return found;
        }
    }
    return {};
}

QString absolute(const Link &link, const QString &projectRoot)
{
    if (!link.isValid())
        return {};
    QString path = link.path;
    if (path == QStringLiteral("~") || path.startsWith(QStringLiteral("~/")))
        path = QDir::homePath() + path.mid(1);
    return ProjectPath::absolute(projectRoot, path);
}

QVariantMap toMap(const Link &link, const QString &projectRoot)
{
    if (!link.isValid())
        return {};
    const QString absolute = OutputLinks::absolute(link, projectRoot);
    if (absolute.isEmpty())
        return {};
    QString label = QFileInfo(absolute).fileName();
    if (link.line > 0)
        label += QStringLiteral(":%1").arg(link.line);
    if (link.column > 0)
        label += QStringLiteral(":%1").arg(link.column);
    QVariantMap map;
    map.insert(QStringLiteral("path"), absolute);
    map.insert(QStringLiteral("line"), link.line);
    map.insert(QStringLiteral("column"), link.column);
    // Подпись — для подсказки при наведении: полный путь в строке вывода
    // бывает втрое длиннее видимой части.
    map.insert(QStringLiteral("label"), label);
    return map;
}

} // namespace OutputLinks
