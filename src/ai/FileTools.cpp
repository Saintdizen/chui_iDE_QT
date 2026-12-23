#include "ai/FileTools.h"

#include "ai/FileHistory.h"
#include "ai/ProjectIndex.h"
#include "ai/Shell.h"
#include "ai/Skeleton.h"
#include "project/ProjectPath.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonValue>
#include <QSaveFile>
#include <QSet>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include <algorithm>

namespace FileTools {
namespace {

// Сколько совпадений отдаёт search_text: больше модель всё равно не читает,
// а контекст шага дорожает с каждой строкой. 60 × 160 символов — до 10 КБ
// на один поиск; 30 совпадений хватает, чтобы увидеть картину и сузить запрос.
constexpr int kSearchHits = 30;

// Сколько файлов просматривает globFiles, прежде чем отсортировать и срезать
// по limit. Потолок есть потому, что отбор «первые по алфавиту» иначе стоил бы
// полного обхода дерева, а маска «**/*.h» на большом проекте — это сотни тысяч
// имён ради двенадцати в ответе.
constexpr int kGlobScanLimit = 2000;

// Отпечаток содержимого файла ровно в том виде, в каком он лежит на диске.
// read_file отдаёт его модели, edit_file сверяет: правка поверх устаревшего
// чтения молча затирала чужие изменения (см. TASKS.md). Сама реализация
// одна — в истории правок, где тем же отпечатком подписан снимок.
using FileHistory::fingerprint;

// Текст файла в том виде, в каком его видит модель: CRLF и одиночный CR — как \n
// (эквивалент QIODevice::Text, но байты для отпечатка читаются без флагов).
QString toLf(const QString &text)
{
    QString normalized = text;
    normalized.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return normalized;
}

// Отпечаток защищает только от гонки с инструментами: файл могла изменить
// команда (`git checkout`, скрипт) уже после read_file, и base_sha1 у модели
// устарел бы — а без base_sha1 правка молча легла бы поверх чужого
// содержимого. Поэтому сверяем диск с отпечатком последнего чтения из
// журнала, даже если base_sha1 не передан.
QString staleRead(const Context &context, const QString &key, const QString &disk)
{
    const auto it = context.readStamps.constFind(key);
    if (it == context.readStamps.constEnd() || it.value().compare(disk, Qt::CaseInsensitive) == 0) {
        return QString();
    }
    return QStringLiteral("%1 изменился после чтения: при чтении %2, на диске %3 — "
                          "файл могла изменить команда run_command или другой инструмент; "
                          "перечитай файл и повтори правку; файл не изменён")
        .arg(key, it.value(), disk);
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

// Ветки и вызовы внутри тел функций: в скелет они не нужны, хотя тоже
// заканчиваются на «{» и содержат «(».
bool isControlFlow(const QString &trimmed)
{
    static const QStringList words{QStringLiteral("if "),
                                   QStringLiteral("if("),
                                   QStringLiteral("for "),
                                   QStringLiteral("for("),
                                   QStringLiteral("while "),
                                   QStringLiteral("while("),
                                   QStringLiteral("switch "),
                                   QStringLiteral("switch("),
                                   QStringLiteral("catch "),
                                   QStringLiteral("catch("),
                                   QStringLiteral("else"),
                                   QStringLiteral("do "),
                                   QStringLiteral("return "),
                                   QStringLiteral("case "),
                                   QStringLiteral("throw "),
                                   QStringLiteral("new "),
                                   QStringLiteral("delete "),
                                   QStringLiteral("emit "),
                                   QStringLiteral("using namespace")};
    return startsWithOneOf(trimmed, words);
}

// Строка-сигнатура для скелета. Язык берётся по расширению: полноценный
// разбор требует tree-sitter (см. TASKS.md), а эвристики хватает, чтобы агент
// увидел структуру файла и прочитал только нужный диапазон.
bool isSkeletonLine(const QString &ext, const QString &line)
{
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith(QLatin1String("//")) ||
        trimmed.startsWith(QLatin1String("*")) || trimmed.startsWith(QLatin1String("/*")))
        return false;

    const int indent = indentWidth(line);

    if (ext == QLatin1String("md") || ext == QLatin1String("markdown"))
        return trimmed.startsWith(QLatin1Char('#'));

    if (ext == QLatin1String("py"))
        return trimmed.startsWith(QLatin1String("def ")) ||
               trimmed.startsWith(QLatin1String("class ")) ||
               trimmed.startsWith(QLatin1String("async def "));

    if (ext == QLatin1String("qml")) {
        if (startsWithOneOf(trimmed,
                            QStringList{QStringLiteral("property "), QStringLiteral("readonly "),
                                        QStringLiteral("function "), QStringLiteral("signal "),
                                        QStringLiteral("pragma "), QStringLiteral("enum ")}))
            return true;
        // Открытие компонента: `Item {`, `Rectangle {` — но не обработчик на глубине.
        return indent <= 8 && trimmed.endsWith(QLatin1Char('{')) && trimmed.at(0).isUpper();
    }

    if (ext == QLatin1String("js") || ext == QLatin1String("mjs") || ext == QLatin1String("ts")) {
        const bool declaration =
            indent <= 4 &&
            startsWithOneOf(
                trimmed, QStringList{QStringLiteral("function "), QStringLiteral("class "),
                                     QStringLiteral("export "), QStringLiteral("async function ")});
        return declaration || trimmed.contains(QLatin1String("=>"));
    }

    // C/C++ и заголовки: объявления типов, функций и свойств. В заголовке
    // члены класса живут на отступе 4, в .cpp тела функций начинаются сразу
    // с 4 — поэтому там смотрим только нулевой отступ, иначе в скелет полезут
    // локальные переменные вроде `QFile file(path);`.
    const bool header = ext == QLatin1String("h") || ext == QLatin1String("hpp") ||
                        ext == QLatin1String("hxx") || ext == QLatin1String("hh");
    const int declarationIndent = header ? 4 : 0;
    if (isControlFlow(trimmed) || trimmed.startsWith(QLatin1Char('}')) ||
        trimmed.startsWith(QLatin1Char('#')) || trimmed.startsWith(QLatin1String("template")))
        return false;
    if (startsWithOneOf(trimmed,
                        QStringList{QStringLiteral("class "), QStringLiteral("struct "),
                                    QStringLiteral("enum "), QStringLiteral("union "),
                                    QStringLiteral("namespace "), QStringLiteral("typedef "),
                                    QStringLiteral("using "), QStringLiteral("Q_"),
                                    QStringLiteral("virtual "), QStringLiteral("explicit ")}))
        return true;
    // `void f(int x) {` / `void f(int x);` — только на «верхних» отступах,
    // иначе в скелет попадут вызовы из тел функций.
    // `void f(int x)` без фигурной скобки на той же строке — тоже объявление:
    // стиль проекта переносит `{` на следующую строку.
    const int paren = trimmed.indexOf(QLatin1Char('('));
    const bool hasReturnType = paren > 0 && trimmed.left(paren).contains(QLatin1Char(' '));
    return indent <= declarationIndent && hasReturnType &&
           (trimmed.endsWith(QLatin1Char('{')) || trimmed.endsWith(QLatin1Char(';')) ||
            trimmed.endsWith(QLatin1Char(')')));
}

// ── edit_file: текст файла глазами инструмента ───────────────────────────────
// Модель работает с переводами строк «как в read_file» (\n), а на диске файл
// может быть в CRLF и с BOM. Нормализуем при чтении и восстанавливаем при
// записи: иначе правка одного слова переписывала бы весь файл и давала шумный
// diff (особенно в чужих репозиториях).
struct FileText
{
    QString text; // нормализовано к \n, BOM снят
    bool bom = false;
    bool crlf = false;
};

// Модель присылает фрагменты с \n, а его find мог быть скопирован из файла
// с CRLF: без нормализации одинаковый текст не совпал бы.
void normalizeEol(QString *text)
{
    text->replace(QLatin1String("\r\n"), QLatin1String("\n"));
    text->replace(QLatin1Char('\r'), QLatin1Char('\n'));
}

FileText decode(const QByteArray &raw)
{
    FileText result;
    QByteArray body = raw;
    if (body.startsWith("\xEF\xBB\xBF")) {
        result.bom = true;
        body.remove(0, 3);
    }
    // Смешанные переводы строк считаем CRLF, если их не меньше: так правка
    // не превращает наполовину виндовый файл в юниксовый.
    const int crlfCount = body.count("\r\n");
    const int lfCount = body.count('\n') - crlfCount;
    result.crlf = crlfCount > 0 && crlfCount >= lfCount;
    result.text = QString::fromUtf8(body);
    normalizeEol(&result.text);
    return result;
}

QByteArray encode(const QString &text, bool bom, bool crlf)
{
    QString body = text;
    if (crlf)
        body.replace(QLatin1Char('\n'), QLatin1String("\r\n"));
    QByteArray bytes = body.toUtf8();
    if (bom)
        bytes.prepend("\xEF\xBB\xBF");
    return bytes;
}

// Одна правка в нормализованном тексте. Ошибку возвращаем текстом, чтобы
// модель поправила аргументы, а не гадала, почему файл не изменился.
QString applyEdit(QString *text, const QString &find, const QString &replace, bool all)
{
    if (find.isEmpty())
        return QStringLiteral("пустой фрагмент find: нужен точный текст из файла");
    const int count = int(text->count(find));
    if (count == 0)
        return QStringLiteral("не найдено в файле: фрагмент должен совпадать дословно, "
                              "вместе с отступами — сверься с read_file");
    if (count > 1 && !all)
        return QStringLiteral("фрагмент встречается %1 раз: добавь соседние строки "
                              "для однозначности или all=true")
            .arg(count);
    const QString before = *text;
    text->replace(find, replace);
    if (*text == before)
        return QStringLiteral("правка не изменила файл: find и replace совпадают");
    return QString();
}

// Строки, которые изменились между двумя версиями текста: общий префикс и
// общий суффикс дают границы без сравнения «каждая строка с каждой». Замены
// в разных местах дают широкий диапазон — это честно: сервер отформатирует
// всё тронутое целиком.
QPair<int, int> changedLineRange(const QString &before, const QString &after)
{
    const int limit = qMin(before.size(), after.size());
    int prefix = 0;
    while (prefix < limit && before.at(prefix) == after.at(prefix))
        ++prefix;
    int suffix = 0;
    // Суффикс не должен залезть в префикс: иначе одна вставка посреди текста
    // растянет «изменение» на весь файл.
    while (suffix < limit - prefix &&
           before.at(before.size() - 1 - suffix) == after.at(after.size() - 1 - suffix)) {
        ++suffix;
    }
    const int startOffset = prefix;
    const int endOffset = qMax(prefix, after.size() - suffix);
    const int startLine = int(after.left(startOffset).count(QLatin1Char('\n')));
    const int endLine = int(after.left(endOffset).count(QLatin1Char('\n')));
    return qMakePair(startLine, endLine);
}

QString lineCount(const QString &text)
{
    return QString::number(text.count(QLatin1Char('\n')) + 1);
}

// ── структурная адресация правки ───────────────────────────────────────────
// Кроме дословного find правка адресуется символом (имя из file_skeleton) и
// диапазоном строк (номера из read_file). Оба способа сводятся к одному:
// какой кусок нормализованного текста и на что заменить.
struct Splice
{
    int start = 0; // индексы QString
    int end = 0;
    QString text; // чем заменить
};

// Байтовые смещения UTF-8 → индексы QString: текст в памяти — UTF-16, а разбор
// считает байты. Один проход по тексту: файл бывает в мегабайты, а fromUtf8 на
// каждый срез — копия всего префикса.
QVector<int> charOffsetsForBytes(const QString &text, const QVector<int> &bytes)
{
    QVector<int> result(bytes.size(), -1);
    QVector<int> order;
    order.reserve(bytes.size());
    for (int i = 0; i < bytes.size(); ++i)
        order.append(i);
    std::sort(order.begin(), order.end(),
              [&bytes](int left, int right) { return bytes.at(left) < bytes.at(right); });
    int byteIndex = 0;
    int next = 0;
    for (int index = 0; index <= text.size();) {
        while (next < order.size() && bytes.at(order.at(next)) == byteIndex)
            result[order.at(next++)] = index;
        if (index == text.size())
            break;
        const QChar ch = text.at(index);
        int units = 1;
        int width = ch.unicode() < 0x80 ? 1 : (ch.unicode() < 0x800 ? 2 : 3);
        // Суррогатная пара — один символ в четырёх байтах и две единицы UTF-16.
        if (ch.isHighSurrogate() && index + 1 < text.size() &&
            text.at(index + 1).isLowSurrogate()) {
            units = 2;
            width = 4;
        }
        index += units;
        byteIndex += width;
    }
    return result;
}

// Начало строки line (с нуля).
int lineStartOffset(const QString &text, int line)
{
    int offset = 0;
    for (int i = 0; i < line; ++i) {
        const int next = text.indexOf(QLatin1Char('\n'), offset);
        if (next < 0)
            return text.size();
        offset = next + 1;
    }
    return offset;
}

// Отступ строки, в которую попадает offset: пробелы и табы до первого символа.
QString lineIndent(const QString &text, int offset)
{
    if (offset <= 0)
        return QString();
    int index = text.lastIndexOf(QLatin1Char('\n'), offset - 1) + 1;
    const int start = index;
    while (index < text.size() &&
           (text.at(index) == QLatin1Char(' ') || text.at(index) == QLatin1Char('\t'))) {
        ++index;
    }
    return text.mid(start, index - start);
}

// Отступ первой непустой строки в диапазоне [from, to) — образец для нового
// тела: у файла свой шаг (табы, два пробела, четыре), и угадывать его
// константой — значит переформатировать чужой код.
QString sampleIndent(const QString &text, int from, int to)
{
    from = qMax(0, from);
    to = qMin(to, text.size());
    int offset = from > 0 ? text.lastIndexOf(QLatin1Char('\n'), from - 1) + 1 : 0;
    while (offset < to) {
        int index = offset;
        while (index < text.size() &&
               (text.at(index) == QLatin1Char(' ') || text.at(index) == QLatin1Char('\t'))) {
            ++index;
        }
        if (index < text.size() && text.at(index) != QLatin1Char('\n'))
            return text.mid(offset, index - offset);
        const int next = text.indexOf(QLatin1Char('\n'), offset);
        if (next < 0)
            break;
        offset = next + 1;
    }
    return QString();
}

// Фрагмент с общим отступом indent. Свой отступ присланного текста снимается
// (модель присылает и «как в файле», и без отступа), пустые строки остаются
// пустыми — иначе в файле появятся хвосты из пробелов.
QString reindent(const QString &body, const QString &indent)
{
    QStringList lines = body.split(QLatin1Char('\n'));
    while (!lines.isEmpty() && lines.last().trimmed().isEmpty())
        lines.removeLast();
    QString own;
    for (const QString &line : lines) {
        if (line.trimmed().isEmpty())
            continue;
        int index = 0;
        while (index < line.size() &&
               (line.at(index) == QLatin1Char(' ') || line.at(index) == QLatin1Char('\t'))) {
            ++index;
        }
        own = line.left(index);
        break;
    }
    QStringList out;
    out.reserve(lines.size());
    for (const QString &line : lines) {
        if (line.trimmed().isEmpty()) {
            out.append(QString());
            continue;
        }
        // Свой отступ снимается только если строка его правда начинается: у
        // вложенного блока он больше, и его разница сохраняется.
        const int cut = (!own.isEmpty() && line.startsWith(own)) ? own.size() : 0;
        out.append(indent + line.mid(cut));
    }
    return out.join(QLatin1Char('\n'));
}

// Сколько объявлений называем, когда символ не найден или их несколько.
constexpr int kSymbolHintLimit = 6;
// Потолок числа символов в файле: дальше адресация всё равно уточняется
// контейнером, а полный список крупного файла — тысячи имён.
constexpr int kSymbolLimit = 400;
// Сколько строк и какой длины показывает диф правки: правка адресована, значит
// изменено одно место, и полный юникс-диф дублировал бы контекст, за который
// шаг агента платит токенами.
constexpr int kDiffLines = 8;
constexpr int kDiffLineLimit = 160;

// Имя символа из вызова: модель присылает и «send», и «send()».
QString normalizeSymbolName(const QString &name)
{
    QString query = name.trimmed();
    while (query.endsWith(QLatin1String("()")))
        query.chop(2);
    return query.trimmed();
}

// Символ ищется и по полному имени с контейнером, и по одному последнему
// звену: «send» в файле с одним контроллером — это он и есть.
bool symbolMatches(const QString &symbolName, const QString &query)
{
    return symbolName == query || symbolName.endsWith(QStringLiteral("::") + query);
}

// Замена куска текста по байтовым границам символа.
QString replaceByBytes(const QString &text, int startByte, int endByte, const QString &replacement,
                       Splice *splice)
{
    const QVector<int> chars = charOffsetsForBytes(text, QVector<int>{startByte, endByte});
    if (chars.contains(-1))
        return QStringLiteral("границы не совпали с текстом файла — перечитай файл");
    splice->start = chars.at(0);
    splice->end = chars.at(1);
    splice->text = replacement;
    return QString();
}

// Символ по имени и замена, которую он адресует: тело (если пришёл body) или
// объявление целиком (если пришёл replace). Дерево разбора даёт точные
// границы — поэтому модель может не копировать текст дословно.
QString symbolSplice(const QString &ext, const QString &text, const QJsonObject &edit,
                     Splice *splice)
{
    const QString query = normalizeSymbolName(edit.value(QStringLiteral("symbol")).toString());
    if (query.isEmpty())
        return QStringLiteral("пустое имя символа: нужно имя из file_skeleton");
    const bool replaceBody = edit.contains(QStringLiteral("body"));
    if (!replaceBody && !edit.contains(QStringLiteral("replace")))
        return QStringLiteral("с symbol нужен body (новое тело) или replace (весь символ)");
    const QString replacement =
        (replaceBody ? edit.value(QStringLiteral("body")) : edit.value(QStringLiteral("replace")))
            .toString();

    const Skeleton::Symbols symbols = Skeleton::symbols(ext, text, kSymbolLimit);
    if (!symbols.ok) {
        return QStringLiteral("символы не разбираются (язык без грамматики или сборка без "
                              "tree-sitter): адресуй правку find или start_line/end_line");
    }
    QVector<Skeleton::Symbol> matches;
    for (const Skeleton::Symbol &symbol : symbols.items) {
        if (symbolMatches(symbol.name, query))
            matches.append(symbol);
    }
    if (matches.isEmpty()) {
        // Список объявлений — не похвала, а адрес: без него модель гадает, как
        // называется символ, и тратит на это шаг.
        QStringList known;
        for (const Skeleton::Symbol &symbol : symbols.items) {
            if (known.size() >= kSymbolHintLimit) {
                known.append(QStringLiteral("…"));
                break;
            }
            known.append(symbol.name);
        }
        return QStringLiteral("символ «%1» не найден: в файле %2")
            .arg(query, known.isEmpty() ? QStringLiteral("объявлений нет")
                                        : known.join(QStringLiteral(", ")));
    }
    // Объявление и определение в одном файле — две строки одного символа
    // (void f(); и void f() { … }), причём править обычно надо определение:
    // если оно из совпадений одно, спрос снят.
    if (matches.size() > 1) {
        QVector<Skeleton::Symbol> withBody;
        for (const Skeleton::Symbol &symbol : matches) {
            if (symbol.bodyStartByte >= 0)
                withBody.append(symbol);
        }
        if (withBody.size() == 1)
            matches = withBody;
    }
    if (matches.size() > 1) {
        QStringList places;
        for (const Skeleton::Symbol &symbol : matches) {
            places.append(
                QStringLiteral("строки %1-%2").arg(symbol.startLine + 1).arg(symbol.endLine + 1));
        }
        return QStringLiteral("символ «%1» есть в %2 местах (%3): уточни "
                              "имя контейнером "
                              "или правь start_line/end_line")
            .arg(query)
            .arg(matches.size())
            .arg(places.join(QStringLiteral(", ")));
    }

    const Skeleton::Symbol &symbol = matches.constFirst();
    if (!replaceBody)
        return replaceByBytes(text, symbol.startByte, symbol.endByte, replacement, splice);
    if (symbol.bodyStartByte < 0) {
        return QStringLiteral("у символа «%1» нет тела (объявление без реализации): "
                              "правь весь символ через replace")
            .arg(symbol.name);
    }

    const QVector<int> chars =
        charOffsetsForBytes(text, QVector<int>{symbol.bodyStartByte, symbol.bodyEndByte});
    if (chars.contains(-1))
        return QStringLiteral("границы тела не совпали с текстом файла — перечитай файл");
    const int bodyStart = chars.at(0);
    const int bodyEnd = chars.at(1);
    const int symbolStart = charOffsetsForBytes(text, QVector<int>{symbol.startByte}).constFirst();
    // Отступ объявления — образец для закрывающей скобки; отступ тела берётся
    // из него самого, если оно не пустое, иначе шаг от объявления: у файла
    // свой шаг (табы, два пробела, четыре).
    const QString declIndent = symbolStart >= 0 ? lineIndent(text, symbolStart) : QString();
    const bool braced = bodyStart < text.size() && text.at(bodyStart) == QLatin1Char('{');
    if (braced) {
        QString bodyIndent = sampleIndent(text, bodyStart + 1, bodyEnd);
        // Скобка стоит на строке объявления — найденный «отступ тела» на самом
        // деле отступ объявления; запись в одну строку разворачивается в блок.
        if (bodyIndent == declIndent)
            bodyIndent.clear();
        if (bodyIndent.isEmpty()) {
            bodyIndent =
                declIndent + (declIndent.contains(QLatin1Char('\t')) ? QStringLiteral("\t")
                                                                     : QStringLiteral("    "));
        }
        // Скобки остаются на месте: меняется только то, что между ними.
        splice->start = bodyStart + 1;
        splice->end = bodyEnd - 1;
        const QString inner = reindent(replacement, bodyIndent);
        splice->text = inner.isEmpty() ? QLatin1Char('\n') + declIndent
                                       : QLatin1Char('\n') + inner + QLatin1Char('\n') + declIndent;
        return QString();
    }
    // Python и подобные: тело — блок без скобок, отступ здесь часть синтаксиса.
    // Если перед началом блока на строке только отступ, заменяется строка
    // целиком вместе с ним — иначе отступ удвоился бы.
    const int lineStart =
        bodyStart > 0 ? text.lastIndexOf(QLatin1Char('\n'), bodyStart - 1) + 1 : 0;
    const QString linePrefix = text.mid(lineStart, bodyStart - lineStart);
    const bool atLineStart = linePrefix.trimmed().isEmpty();
    splice->start = atLineStart ? lineStart : bodyStart;
    splice->end = bodyEnd;
    splice->text = reindent(replacement.isEmpty() ? QStringLiteral("pass") : replacement,
                            atLineStart ? linePrefix : QString());
    return QString();
}

// Правка диапазоном строк: номера как в read_file, с 1. Заменяются строки
// целиком; новый текст встаёт с отступом первой заменённой строки, а перевод
// строки последней остаётся следующей строке файла.
QString linesSplice(const QString &text, const QJsonObject &edit, Splice *splice)
{
    const int lines = int(text.count(QLatin1Char('\n'))) + 1;
    const int first = edit.value(QStringLiteral("start_line")).toInt(0);
    const int last = qMax(first, edit.value(QStringLiteral("end_line")).toInt(first));
    if (first < 1 || first > lines)
        return QStringLiteral("start_line=%1 вне файла: строк %2").arg(first).arg(lines);
    if (last > lines)
        return QStringLiteral("end_line=%1 вне файла: строк %2").arg(last).arg(lines);
    splice->start = lineStartOffset(text, first - 1);
    splice->end = last >= lines ? text.size() : lineStartOffset(text, last);
    QString body =
        reindent(edit.value(QStringLiteral("replace")).toString(), lineIndent(text, splice->start));
    // Заменённые строки забирали с собой перевод строки: без него следующая
    // строка файла склеилась бы с последней вставленной.
    if (!body.isEmpty() && splice->end < text.size() && !body.endsWith(QLatin1Char('\n')))
        body += QLatin1Char('\n');
    splice->text = body;
    return QString();
}

// Адрес правки: символ из скелета — или номера строк из read_file.
bool isSymbolEdit(const QJsonObject &edit)
{
    return !edit.value(QStringLiteral("symbol")).toString().trimmed().isEmpty();
}

bool isLinesEdit(const QJsonObject &edit)
{
    return edit.contains(QStringLiteral("start_line")) || edit.contains(QStringLiteral("end_line"));
}

// Одна структурная правка → Splice. Пустой текст ошибки — правка разрешена.
QString structuralSplice(const QString &ext, const QString &text, const QJsonObject &edit,
                         Splice *splice)
{
    // Два адреса в одной правке — повод не выбирать за модель: она могла
    // написать find как контекст, а потом ждать, что правиться будет он.
    const int addresses = int(isSymbolEdit(edit)) + int(isLinesEdit(edit)) +
                          int(!edit.value(QStringLiteral("find")).toString().isEmpty());
    if (addresses > 1)
        return QStringLiteral("выбери один адрес правки: find, symbol или start_line/end_line");
    if (isSymbolEdit(edit))
        return symbolSplice(ext, text, edit, splice);
    if (isLinesEdit(edit))
        return linesSplice(text, edit, splice);
    return QStringLiteral("правка без адреса: нужен symbol, start_line/end_line или find");
}

// Применение структурных правок: границы считаются по исходному тексту, а
// замены идут от конца к началу — сдвиги не съезжают (так же, как правки
// сервера в applyServerEdits). Перекрытия — отказ целиком: половина правки хуже
// любой из двух половин.
QString applySplices(QString *text, QVector<Splice> splices)
{
    std::sort(splices.begin(), splices.end(),
              [](const Splice &left, const Splice &right) { return left.start > right.start; });
    int previousStart = text->size();
    for (const Splice &splice : splices) {
        if (splice.start < 0 || splice.end < splice.start || splice.end > text->size())
            return QStringLiteral("правка вне файла");
        if (splice.end > previousStart) {
            return QStringLiteral("адреса правок перекрываются: правь их по одному");
        }
        previousStart = splice.start;
        text->replace(splice.start, splice.end - splice.start, splice.text);
    }
    return QString();
}

// Диф правки для модели и для карточки: один блок «- было / + стало». Считается
// по общему префиксу и суффиксу (как changedLineRange): правка адресована,
// значит изменено одно место, а полный юникс-диф пересказывал бы весь файл.
} // namespace

QString changedDiff(const QString &before, const QString &after)
{
    const int limit = qMin(before.size(), after.size());
    int prefix = 0;
    while (prefix < limit && before.at(prefix) == after.at(prefix))
        ++prefix;
    int suffix = 0;
    while (suffix < limit - prefix &&
           before.at(before.size() - 1 - suffix) == after.at(after.size() - 1 - suffix)) {
        ++suffix;
    }
    auto lineStartOf = [](const QString &text, int offset) {
        return offset <= 0 ? 0 : text.lastIndexOf(QLatin1Char('\n'), offset - 1) + 1;
    };
    auto region = [&lineStartOf](const QString &text, int start, int end) {
        const int first = lineStartOf(text, start);
        int last = text.indexOf(QLatin1Char('\n'), qMin(end, text.size()));
        if (last < 0)
            last = text.size();
        return text.mid(first, last - first);
    };
    const QString removed = region(before, prefix, before.size() - suffix);
    const QString added = region(after, prefix, after.size() - suffix);
    if (removed.isEmpty() && added.isEmpty())
        return QString();
    const int line = int(after.left(lineStartOf(after, prefix)).count(QLatin1Char('\n'))) + 1;

    QStringList out;
    out.append(QStringLiteral("@@ строки %1").arg(line));
    auto appendBlock = [&out](QChar sign, const QString &block) {
        QStringList lines = block.split(QLatin1Char('\n'));
        while (!lines.isEmpty() && lines.last().trimmed().isEmpty())
            lines.removeLast();
        for (int i = 0; i < lines.size(); ++i) {
            if (i >= kDiffLines) {
                out.append(QStringLiteral("… ещё %1").arg(lines.size() - kDiffLines));
                return;
            }
            QString text = lines.at(i);
            if (text.size() > kDiffLineLimit)
                text = text.left(kDiffLineLimit) + QStringLiteral(" …");
            out.append(sign + QLatin1Char(' ') + text);
        }
    };
    appendBlock(QLatin1Char('-'), removed);
    appendBlock(QLatin1Char('+'), added);
    return out.join(QLatin1Char('\n'));
}

namespace {

Result failure(const QString &output)
{
    Result result;
    result.output = output;
    result.ok = false;
    return result;
}

// Каталоги сборки и зависимостей: там тысячи сгенерированных файлов, и маска
// «**/*.h» тянула бы их вместо кода. Список один на весь проект —
// ProjectPath::noisyNames(): своя копия здесь разошлась с палитрой и LSP;
// путь — относительный, иначе шумным стало бы имя любого предка корня.
bool inSkippedDir(const QString &path)
{
    const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        if (ProjectPath::isNoisyName(part))
            return true;
    }
    return false;
}

// Есть ли файл в каталоге проекта (прямо, без рекурсии).
bool hasFile(const QString &root, const QString &name)
{
    return QFileInfo::exists(root + QLatin1Char('/') + name);
}

// Каталог сборки с CTestTestfile.cmake — первый из типичных.
QString ctestDir(const QString &root)
{
    static const QStringList names = {
        QStringLiteral("build"), QStringLiteral("build/cmake"), QStringLiteral("out/build"),
        QStringLiteral("cmake-build-debug"), QStringLiteral("cmake-build-release")};
    if (hasFile(root, QStringLiteral("CTestTestfile.cmake")))
        return QStringLiteral(".");
    for (const QString &name : names) {
        if (hasFile(root, name + QStringLiteral("/CTestTestfile.cmake")))
            return name;
    }
    return QString();
}

// Смещение LSP-позиции (строка и колонка с нуля) в индекс QString. character
// в LSP считается в единицах UTF-16 — как и QString, поэтому это просто счёт
// до конца строки. -1 — позиция за пределами текста.
int offsetAtLspPosition(const QString &text, int line, int character)
{
    int offset = 0;
    for (int current = 0; current < line; ++current) {
        const int next = text.indexOf(QLatin1Char('\n'), offset);
        if (next < 0)
            return -1;
        offset = next + 1;
    }
    int remaining = qMax(0, character);
    while (remaining > 0 && offset < text.size() && text.at(offset) != QLatin1Char('\n')) {
        ++offset;
        --remaining;
    }
    // Колонка за концом строки — не позиция, а ошибка в ответе сервера.
    return remaining > 0 ? -1 : offset;
}

} // namespace

namespace {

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

} // namespace

// Ключ журнала чтения: путь так, как его видит модель, — относительно корня.
// Модель может передать и абсолютный путь, и «./src/a.cpp»: ключ один.
// Корень канонизируется вместе с путём: resolveInProject отдаёт уже
// развёрнутый путь, и ключ ссылки обязан совпасть с ключом того же файла,
// открытого напрямую.
QString journalKey(const QString &root, const QString &filePath)
{
    return QDir(ProjectPath::canonical(QDir(root).absolutePath())).relativeFilePath(filePath);
}

// Журнал диапазонов строкой, а не структурой: он едет в снимок Context через
// границу потоков и хранится в контроллере тем же QString, что отпечаток
// чтения. Разбор дешевле отдельного типа в заголовке контроллера.
namespace {
// Больше десятка диапазонов на файл не держим: журнал нужен, чтобы не
// повторять свежее чтение, а не чтобы помнить весь ход.
constexpr int kCoverRangesMax = 12;
} // namespace

bool coverContains(const QString &cover, const QString &stamp, int first, int last)
{
    const QStringList parts = cover.split(QLatin1Char('|'));
    if (parts.size() != 2 || parts.at(0) != stamp)
        return false;
    const QStringList ranges = parts.at(1).split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const QString &range : ranges) {
        const QStringList bounds = range.split(QLatin1Char('-'));
        if (bounds.size() != 2)
            continue;
        // Диапазон покрыт целиком: модель получила ровно этот текст, и
        // повторный ответ отличался бы только ценой.
        if (bounds.at(0).toInt() <= first && bounds.at(1).toInt() >= last)
            return true;
    }
    return false;
}

QString coverMerge(const QString &cover, const QString &stamp, int first, int last)
{
    QStringList ranges;
    const QStringList parts = cover.split(QLatin1Char('|'));
    // Отпечаток другой — файл менялся: старые диапазоны к новому тексту не
    // относятся, журнал начинается заново.
    if (parts.size() == 2 && parts.at(0) == stamp)
        ranges = parts.at(1).split(QLatin1Char(';'), Qt::SkipEmptyParts);
    const QString range = QStringLiteral("%1-%2").arg(first).arg(last);
    if (!ranges.contains(range)) {
        while (ranges.size() >= kCoverRangesMax)
            ranges.removeFirst();
        ranges.append(range);
    }
    return stamp + QLatin1Char('|') + ranges.join(QLatin1Char(';'));
}

int utf8Bytes(const QString &text)
{
    // toUtf8() здесь не годится: он копирует весь вывод на каждый замер, а
    // считать надо по ходу — шапка, строки, срез по бюджету.
    int bytes = 0;
    const QChar *data = text.constData();
    const int size = text.size();
    for (int i = 0; i < size; ++i) {
        const ushort unit = data[i].unicode();
        if (unit < 0x80) {
            bytes += 1;
        } else if (unit < 0x800) {
            bytes += 2;
        } else if (QChar::isHighSurrogate(unit) && i + 1 < size && data[i + 1].isLowSurrogate()) {
            bytes += 4;
            ++i; // суррогатная пара — одно четырёхбайтовое значение
        } else {
            bytes += 3;
        }
    }
    return bytes;
}

// Сколько текста уходит модели, а не в карточку: мегабайтный лог не должен
// превратить шаг агента в дорогой запрос. Граница — в байтах UTF-8: бюджет
// обещан в килобайтах, а QString::size() считает единицы UTF-16, поэтому
// 12 000 символов кириллицы (24 КБ) проходили как «влезает».
QString clipToBytes(const QString &text, int limit)
{
    // Пометка об обрезке — тоже вывод: при срезе ровно по бюджету она
    // добавлялась поверх него, и обещанные 12 КБ превращались в 12 КБ плюс
    // длина пометки. Поэтому срезаем по бюджете минус сама пометка.
    const QString mark = QStringLiteral("\n… ответ обрезан");
    const int keep = qMax(0, limit - utf8Bytes(mark));
    // Один проход вместо трёх (utf8Bytes + cutByBytes + поиск строки): заодно
    // узнаём, что текст влезает целиком, и границу среза по keep. Суррогатную
    // пару не разрываем — половина символа на конце это испорченный UTF-8,
    // который модель прочитает как «?».
    int bytes = 0;
    int keepCut = 0;
    bool overflow = false;
    const QChar *data = text.constData();
    const int size = text.size();
    for (int i = 0; i < size; ++i) {
        const ushort unit = data[i].unicode();
        int step = 3;
        int chars = 1;
        if (unit < 0x80) {
            step = 1;
        } else if (unit < 0x800) {
            step = 2;
        } else if (QChar::isHighSurrogate(unit) && i + 1 < size && data[i + 1].isLowSurrogate()) {
            step = 4;
            chars = 2;
        }
        if (bytes + step > limit) {
            overflow = true;
            break;
        }
        bytes += step;
        i += chars - 1;
        if (bytes <= keep)
            keepCut = i + 1;
    }
    if (!overflow)
        return text;
    int cut = keepCut;
    // Резать по границе строки: половина строки модели бесполезна, а вывод
    // инструментов и так построчный. Берём последний перевод строки в
    // отрезанной части, но не раньше половины бюджета — иначе одна длинная
    // первая строка (минифицированный файл) съела бы весь вывод.
    const int lineBreak = text.lastIndexOf(QLatin1Char('\n'), cut);
    if (lineBreak > cut / 2)
        cut = lineBreak;
    return text.left(cut) + mark;
}

QString resolveInProject(const QString &root, const QString &path, bool *ok)
{
    // Сверка идёт каноническими путями: ссылка `link -> /etc` внутри дерева
    // иначе выглядела бы обычным подкаталогом, и read_file link/passwd читался
    // бы, хотя это путь вне проекта.
    const QString cleanRoot = ProjectPath::canonical(QDir(root).absolutePath());
    QString relative = path.trimmed();
    if (relative.startsWith(QLatin1Char('/')))
        relative = QDir(cleanRoot).relativeFilePath(relative);
    const QString absolute =
        ProjectPath::canonical(QDir::cleanPath(QDir(cleanRoot).absoluteFilePath(relative)));
    // Границу считает ProjectPath, а не эта функция: правило одно на всех, и
    // своя копия склейки префикса уже разошлась с ним — у корня «/» префикс
    // получался «//», и все файловые инструменты отвечали «путь вне проекта».
    const bool inside = ProjectPath::insideCanonical(cleanRoot, absolute);
    if (ok)
        *ok = inside;
    return inside ? absolute : QString();
}

QString formatReferences(const QString &root, const QVariantList &locations)
{
    // Одно место — одна строка вывода. Повторные места на одной строке
    // схлопываются: сервер вправе вернуть две ссылки в одном выражении, а
    // вторая такая же строка контекста ничего не добавляет модели.
    struct Place
    {
        QString key;
        QString path;
        int line = 0; // с нуля, как у LSP
    };
    QVector<Place> places;
    QSet<QString> seen;
    for (const QVariant &value : locations) {
        const QVariantMap location = value.toMap();
        const QString path = location.value(QStringLiteral("path")).toString();
        const QVariant lineValue = location.value(QStringLiteral("line"));
        if (path.isEmpty() || !lineValue.isValid())
            continue;
        const int line = lineValue.toInt();
        if (line < 0)
            continue;
        const QString key = path + QLatin1Char(':') + QString::number(line);
        if (seen.contains(key))
            continue;
        seen.insert(key);
        places.append(Place{key, path, line});
    }
    if (places.isEmpty())
        return QStringLiteral("ссылок нет: сервер не знает других упоминаний символа");

    // Строки контекста — с диска и только нужные: каждый файл читается один
    // раз до самой дальней из запрошенных строк. Файл вне проекта (сервер
    // ушёл в системные заголовки) тоже читается: путь в выводе будет полный.
    QHash<QString, QString> context; // ключ места → текст строки
    QHash<QString, QVector<int>> wanted;
    for (const Place &place : places)
        wanted[place.path].append(place.line);
    for (auto it = wanted.constBegin(); it != wanted.constEnd(); ++it) {
        QFile file(it.key());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        QVector<int> lines = it.value();
        std::sort(lines.begin(), lines.end());
        int read = 0; // сколько строк уже прочитано
        QString text;
        for (const int line : lines) {
            while (read <= line && !file.atEnd()) {
                text = QString::fromUtf8(file.readLine());
                // BOM есть только в начале файла, но мешает он именно первой
                // строке — а она бывает в выводе чаще остальных.
                if (text.startsWith(QChar(0xFEFF)))
                    text.remove(0, 1);
                ++read;
            }
            if (read <= line)
                break; // строк больше нет: дальше читать нечего
            context.insert(it.key() + QLatin1Char(':') + QString::number(line), text.trimmed());
        }
    }

    QStringList out;
    int shown = 0;
    for (const Place &place : places) {
        if (shown >= kReferenceLimit)
            break;
        QString name = QDir(root).relativeFilePath(place.path);
        // Вне корня — полный путь: «../../usr/include/...» модели ничего не
        // говорит о том, куда смотреть.
        if (name.startsWith(QLatin1String("../")) || QDir::isAbsolutePath(name))
            name = place.path;
        QString line = context.value(place.key).left(kReferenceLineLimit);
        if (line.isEmpty()) {
            out.append(QStringLiteral("%1:%2").arg(name).arg(place.line + 1));
        } else {
            out.append(QStringLiteral("%1:%2: %3").arg(name).arg(place.line + 1).arg(line));
        }
        ++shown;
    }
    if (places.size() > shown) {
        out.append(QStringLiteral("… ещё %1 мест: показаны первые %2, остальное — search_text")
                       .arg(places.size() - shown)
                       .arg(kReferenceLimit));
    }
    return out.join(QLatin1Char('\n'));
}

QString formatWorkspaceSymbols(const QString &root, const QString &query,
                               const QVariantList &symbols)
{
    if (symbols.isEmpty()) {
        // Пустой ответ — не приговор: на холодном старте индекс сервера ещё
        // строится, и clangd честно отвечает пустым списком (проверено живьём).
        return QStringLiteral("объявлений «%1» сервер не нашёл (индекс мог ещё строиться): "
                              "повтори, либо file_skeleton по подозреваемому файлу, либо "
                              "search_text")
            .arg(query);
    }
    // Путь — от корня проекта, как у references; вне корня (системный заголовок)
    // — полный, иначе «../../usr/include/...» модели ничего не говорит.
    const auto place = [&root](const QString &path, int line) {
        QString name = QDir(root).relativeFilePath(path);
        if (name.startsWith(QLatin1String("../")) || QDir::isAbsolutePath(name))
            name = path;
        return line < 0 ? name : QStringLiteral("%1:%2").arg(name).arg(line + 1);
    };

    QStringList out{QStringLiteral("объявлений «%1»: %2").arg(query).arg(symbols.size())};
    int shown = 0;
    for (const QVariant &value : symbols) {
        if (shown >= kReferenceLimit)
            break;
        const QVariantMap symbol = value.toMap();
        const QString path = symbol.value(QStringLiteral("path")).toString();
        if (path.isEmpty())
            continue;
        // container::name — так символ узнаётся в C++ (ChatController::send),
        // если сам сервер положил владельца в containerName.
        QString name = symbol.value(QStringLiteral("name")).toString();
        const QString container = symbol.value(QStringLiteral("container")).toString();
        if (!container.isEmpty())
            name = container + QStringLiteral("::") + name;
        const QString kind = symbol.value(QStringLiteral("kindName")).toString();
        QString entry = kind.isEmpty() ? name : QStringLiteral("%1 (%2)").arg(name, kind);
        // Строки нет (WorkspaceSymbol без диапазона) — остаётся файл: это тоже
        // ответ, и модели хватит пути, чтобы прочитать объявление.
        const int line = symbol.value(QStringLiteral("line"), -1).toInt();
        entry += QStringLiteral(" — ") + place(path, line);
        out.append(QStringLiteral("- ") + entry);
        ++shown;
    }
    if (symbols.size() > shown) {
        out.append(QStringLiteral("… ещё %1: показаны первые %2")
                       .arg(symbols.size() - shown)
                       .arg(kReferenceLimit));
    }
    return out.join(QLatin1Char('\n'));
}

QString formatDocumentSymbols(const QString &path, const QVariantList &symbols)
{
    if (symbols.isEmpty()) {
        // Пустая карта — ответ сервера, а не сбой; но объявлений в файле нет
        // только тогда, когда их нет и в файле: совет тот же, что у скелета.
        return QStringLiteral("%1 — объявлений не найдено (карта от сервера пуста): "
                              "читай read_file по диапазону")
            .arg(path);
    }
    QStringList found;
    found.reserve(qMin(symbols.size(), kDocumentSymbolLimit));
    for (const QVariant &value : symbols) {
        if (found.size() >= kDocumentSymbolLimit)
            break;
        const QVariantMap symbol = value.toMap();
        QString name = symbol.value(QStringLiteral("name")).toString();
        if (name.isEmpty())
            continue;
        // container::name — так символ и зовётся у модели (ChatController::send).
        const QString container = symbol.value(QStringLiteral("container")).toString();
        if (!container.isEmpty())
            name = container + QStringLiteral("::") + name;
        const QString kind = symbol.value(QStringLiteral("kindName")).toString();
        const int line = symbol.value(QStringLiteral("line"), 0).toInt();
        // Отступ — по вложенности дерева: метод виден внутри класса, а не
        // рядом с ним; больше восьми уровней не бывает даже в шаблонах.
        const int depth = qBound(0, symbol.value(QStringLiteral("depth")).toInt(), 4);
        QString entry = QStringLiteral("%1|%2%3")
                            .arg(line + 1, 5)
                            .arg(QString(depth * 2, QLatin1Char(' ')), kind);
        entry += QLatin1Char(' ') + name;
        const QString detail = symbol.value(QStringLiteral("detail")).toString();
        if (!detail.isEmpty())
            entry += QStringLiteral(" — ") + detail;
        found.append(entry);
    }
    if (found.isEmpty())
        return QStringLiteral("%1 — объявлений не найдено (карта от сервера пуста)").arg(path);
    if (symbols.size() > found.size()) {
        found.append(
            QStringLiteral("… карта обрезана: первые %1 объявлений").arg(kDocumentSymbolLimit));
    }
    return QStringLiteral("%1 — карта файла (documentSymbol, объявлений %2):\n%3")
        .arg(path)
        .arg(symbols.size())
        .arg(found.join(QLatin1Char('\n')));
}

QString formatCallHierarchy(const QString &root, const QVariantMap &hierarchy)
{
    // Направление — в самом ответе сервера: шапка и подписи у «кто зовёт» и
    // «кого зовёт» разные, а разбор один и тот же.
    const bool outgoing =
        hierarchy.value(QStringLiteral("direction")).toString() == QLatin1String("outgoing");
    if (!hierarchy.value(QStringLiteral("available")).toBool()) {
        const QString message = hierarchy.value(QStringLiteral("message")).toString();
        return message.isEmpty() ? QStringLiteral("иерархии вызовов нет") : message;
    }
    // Путь — от корня проекта, как у references; вне корня (системный
    // заголовок) — полный, иначе «../../usr/include/...» ничего не говорит.
    const auto place = [&root](const QString &path, int line) {
        QString name = QDir(root).relativeFilePath(path);
        if (name.startsWith(QLatin1String("../")) || QDir::isAbsolutePath(name))
            name = path;
        return QStringLiteral("%1:%2").arg(name).arg(line + 1); // строки LSP — с нуля
    };

    const QVariantMap item = hierarchy.value(QStringLiteral("item")).toMap();
    const QString name = item.value(QStringLiteral("name")).toString();
    const QString kind = item.value(QStringLiteral("kindName")).toString();
    QString head = kind.isEmpty() ? name : QStringLiteral("%1 (%2)").arg(name, kind);
    if (!item.value(QStringLiteral("path")).toString().isEmpty()) {
        head += QStringLiteral(" — ") + place(item.value(QStringLiteral("path")).toString(),
                                              item.value(QStringLiteral("line")).toInt());
    }
    QStringList out{QStringLiteral("символ: ") + head};

    const QVariantList calls = hierarchy.value(QStringLiteral("calls")).toList();
    if (calls.isEmpty()) {
        out.append(outgoing ? QStringLiteral("исходящих вызовов нет: символ сам никого не зовёт")
                            : QStringLiteral("вызовов нет: символ нигде не зовут"));
        return out.join(QLatin1Char('\n'));
    }
    out.append(QStringLiteral("%1: %2")
                   .arg(outgoing ? QStringLiteral("исходящих вызовов") : QStringLiteral("вызовов"))
                   .arg(calls.size()));
    int shown = 0;
    for (const QVariant &value : calls) {
        if (shown >= kReferenceLimit)
            break;
        const QVariantMap call = value.toMap();
        const QVariantList ranges = call.value(QStringLiteral("fromRanges")).toList();
        // Место вызова берём из fromRanges: position самого вызывающего символа
        // указывает на его объявление, а модели нужна строка, где зовут.
        int line = call.value(QStringLiteral("line")).toInt();
        if (!ranges.isEmpty())
            line = ranges.first().toMap().value(QStringLiteral("line")).toInt();
        QString entry = call.value(QStringLiteral("name")).toString();
        if (!call.value(QStringLiteral("path")).toString().isEmpty())
            entry +=
                QStringLiteral(" — ") + place(call.value(QStringLiteral("path")).toString(), line);
        else if (ranges.isEmpty())
            entry += QStringLiteral(" — место вызова сервер не назвал");
        if (ranges.size() > 1) {
            entry += outgoing ? QStringLiteral(" (мест вызова: %1)").arg(ranges.size())
                              : QStringLiteral(" (зовёт %1 раз)").arg(ranges.size());
        }
        out.append(QStringLiteral("- ") + entry);
        ++shown;
    }
    if (calls.size() > shown) {
        out.append(QStringLiteral("… ещё %1: показаны первые %2")
                       .arg(calls.size() - shown)
                       .arg(kReferenceLimit));
    }
    return out.join(QLatin1Char('\n'));
}

QString formatDiagnostics(const QString &root, const QString &filterPath, const QVariantList &items)
{
    // Severity LSP: 1 — ошибка, 2 — предупреждение, 3 — информация, 4 — подсказка.
    // Человеческие слова, а не числа: агенту важно, что чинить, а не код.
    auto severityName = [](int severity) {
        switch (severity) {
        case 1: return QStringLiteral("ошибка");
        case 2: return QStringLiteral("предупреждение");
        case 3: return QStringLiteral("информация");
        default: return QStringLiteral("подсказка");
        }
    };

    struct Row
    {
        int severity = 3;
        QString path;
        int line = 0;
        QString text;
    };
    QVector<Row> rows;
    int errors = 0;
    int warnings = 0;
    for (const QVariant &value : items) {
        const QVariantMap item = value.toMap();
        // path — абсолютный (его хранит модель), из него и берётся отбор
        // по файлу; file — уже приглаженный путь от корня.
        const QString absolute = item.value(QStringLiteral("path")).toString();
        if (!filterPath.isEmpty() && absolute != filterPath)
            continue;
        // QVariant::toInt(bool *ok) второго аргумента-умолчания не знает —
        // значение по умолчанию берём сами (та же ошибка была бы молчаливым
        // «severity = 0» у кривого ответа сервера).
        const QVariant severityValue = item.value(QStringLiteral("severity"));
        const int severity = severityValue.isValid() ? severityValue.toInt() : 3;
        if (severity == 1)
            ++errors;
        else if (severity == 2)
            ++warnings;
        QString name = item.value(QStringLiteral("file")).toString();
        if (name.isEmpty())
            name = root.isEmpty() ? absolute : QDir(root).relativeFilePath(absolute);
        // simplified — метод QString, а не QVariant: переводы строк и лишние
        // пробелы в сообщении сломали бы построчный вывод.
        QString text = item.value(QStringLiteral("message")).toString().simplified();
        text = text.left(kDiagnosticMessageLimit);
        const QString source = item.value(QStringLiteral("source")).toString();
        if (!source.isEmpty())
            text += QStringLiteral(" (%1)").arg(source);
        rows.append(Row{severity, name, item.value(QStringLiteral("line")).toInt(), text});
    }

    // Сначала ошибки, потом предупреждения, потом мелочи; внутри — по файлу
    // и строке. Модель уже так сортирует, но фильтр по файлу не должен
    // зависеть от того, кто собрал срез.
    std::stable_sort(rows.begin(), rows.end(), [](const Row &left, const Row &right) {
        const int leftRank = left.severity == 1 ? 0 : left.severity == 2 ? 1 : 2;
        const int rightRank = right.severity == 1 ? 0 : right.severity == 2 ? 1 : 2;
        if (leftRank != rightRank)
            return leftRank < rightRank;
        if (left.path != right.path)
            return left.path < right.path;
        return left.line < right.line;
    });

    QStringList out;
    if (rows.isEmpty()) {
        // Пустой список — не ошибка инструмента, а ответ: сервер проверил и
        // ничего не нашёл. Голое «нет» модель читала бы как «не смотрел».
        out.append(
            filterPath.isEmpty()
                ? QStringLiteral("проблем нет: языковые серверы ничего не сообщали")
                : QStringLiteral("%1: проблем нет")
                      .arg(root.isEmpty() ? filterPath : QDir(root).relativeFilePath(filterPath)));
        return out.join(QLatin1Char('\n'));
    }
    out.append(QStringLiteral("ошибок %1, предупреждений %2%3")
                   .arg(errors)
                   .arg(warnings)
                   .arg(rows.size() > kDiagnosticLimit
                            ? QStringLiteral(", показаны первые %1 из %2")
                                  .arg(kDiagnosticLimit)
                                  .arg(rows.size())
                            : QString()));
    int shown = 0;
    for (const Row &row : rows) {
        if (shown >= kDiagnosticLimit)
            break;
        out.append(QStringLiteral("%1:%2: %3: %4")
                       .arg(row.path)
                       .arg(row.line + 1)
                       .arg(severityName(row.severity), row.text));
        ++shown;
    }
    return out.join(QLatin1Char('\n'));
}

bool looksLikeError(const QString &output)
{
    static const QStringList prefixes{QStringLiteral("инструменты недоступны"),
                                      QStringLiteral("путь вне проекта"),
                                      QStringLiteral("нет такого"),
                                      QStringLiteral("не открылся"),
                                      QStringLiteral("не найдено"),
                                      QStringLiteral("неизвестный инструмент"),
                                      QStringLiteral("фрагмент встречается"),
                                      QStringLiteral("запись запрещена"),
                                      QStringLiteral("не создался каталог"),
                                      QStringLiteral("не записался"),
                                      QStringLiteral("запись "),
                                      QStringLiteral("пустой "),
                                      QStringLiteral("пустая команда"),
                                      QStringLiteral("запуск команд запрещён"),
                                      QStringLiteral("команды с повышением прав")};
    for (const QString &prefix : prefixes) {
        if (output.startsWith(prefix))
            return true;
    }
    return false;
}

QString skeleton(const QString &path, const QString &text)
{
    static const QStringList known{
        QStringLiteral("h"),       QStringLiteral("hpp"), QStringLiteral("hxx"),
        QStringLiteral("hh"),      QStringLiteral("c"),   QStringLiteral("cc"),
        QStringLiteral("cpp"),     QStringLiteral("cxx"), QStringLiteral("mm"),
        QStringLiteral("qml"),     QStringLiteral("py"),  QStringLiteral("js"),
        QStringLiteral("mjs"),     QStringLiteral("ts"),  QStringLiteral("md"),
        QStringLiteral("markdown")};
    const QString ext = QFileInfo(path).suffix().toLower();
    const QStringList lines = text.split(QLatin1Char('\n'));
    if (!known.contains(ext)) {
        return QStringLiteral("%1 — скелет не поддерживается для .%2 (%3 строк): "
                              "читай read_file по диапазону или ищи search_text")
            .arg(path, ext.isEmpty() ? QStringLiteral("txt") : ext)
            .arg(lines.size());
    }

    // Сначала AST: многострочные сигнатуры и тела лямбд он режет по узлам,
    // а не по эвристике. Если грамматики нет или разбор не удался — ниже
    // остаётся прежний построчный проход.
    const Skeleton::Result ast =
        Skeleton::signatures(ext, text, kSkeletonMaxLines, kSkeletonLineLimit);
    if (ast.ok) {
        if (ast.lines.isEmpty()) {
            return QStringLiteral("%1 — определений не найдено (%2 строк): "
                                  "читай read_file по диапазону")
                .arg(path)
                .arg(lines.size());
        }
        QStringList astFound = ast.lines;
        if (ast.truncated)
            astFound.append(
                QStringLiteral("… скелет обрезан: первые %1 сигнатур").arg(kSkeletonMaxLines));
        return QStringLiteral("%1 — %2 строк, скелет:\n%3")
            .arg(path)
            .arg(lines.size())
            .arg(astFound.join(QLatin1Char('\n')));
    }

    QStringList found;
    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines.at(i);
        if (!isSkeletonLine(ext, line))
            continue;
        if (found.size() >= kSkeletonMaxLines) {
            found.append(
                QStringLiteral("… скелет обрезан: первые %1 сигнатур").arg(kSkeletonMaxLines));
            break;
        }
        found.append(
            QStringLiteral("%1|%2").arg(i + 1, 5).arg(line.trimmed().left(kSkeletonLineLimit)));
    }
    if (found.isEmpty()) {
        return QStringLiteral("%1 — определений не найдено (%2 строк): "
                              "читай read_file по диапазону")
            .arg(path)
            .arg(lines.size());
    }
    return QStringLiteral("%1 — %2 строк, скелет:\n%3")
        .arg(path)
        .arg(lines.size())
        .arg(found.join(QLatin1Char('\n')));
}

// Каталог из маски: «src/**/*.h» → «src», «**/*.h» → пусто.
QString globDirPart(const QString &pattern)
{
    QString mask = pattern.trimmed();
    while (mask.startsWith(QLatin1String("./")))
        mask = mask.mid(2);
    int cut = mask.size();
    for (int i = 0; i < mask.size(); ++i) {
        const QChar ch = mask.at(i);
        if (ch == QLatin1Char('*') || ch == QLatin1Char('?') || ch == QLatin1Char('[')) {
            cut = i;
            break;
        }
    }
    const QString head = mask.left(cut);
    const int slash = head.lastIndexOf(QLatin1Char('/'));
    return slash > 0 ? head.left(slash) : QString();
}

QStringList globFiles(const QString &root, const QString &pattern, int limit)
{
    QStringList files;
    if (root.isEmpty() || pattern.trimmed().isEmpty() || limit <= 0)
        return files;

    QString mask = pattern.trimmed();
    // Абсолютный путь и «..» — повод сразу ответить «пусто»: инструмент
    // работает только внутри проекта, как и остальные.
    if (mask.startsWith(QLatin1Char('/')) || mask.contains(QStringLiteral("..")))
        return files;
    while (mask.startsWith(QLatin1String("./")))
        mask = mask.mid(2);

    bool recursive = false;
    // Каталог и маска — по последнему слэшу. «**/» — на любую глубину, и стоять
    // он может как впереди («**/*.h»), так и после каталога («sub/**/*.h»):
    // раньше второй вид не разбирался, «**» уходил в имя каталога, и маска
    // молча возвращала пусто.
    QString dirPart;
    const int slash = mask.lastIndexOf(QLatin1Char('/'));
    if (slash >= 0) {
        dirPart = mask.left(slash);
        mask = mask.mid(slash + 1);
    }
    const QString recursiveMark = QStringLiteral("**");
    if (mask.isEmpty() || mask == recursiveMark) {
        if (mask == recursiveMark)
            recursive = true;
        mask = QStringLiteral("*");
    }

    QStringList kept;
    const QStringList dirParts = dirPart.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString &part : dirParts) {
        if (part == recursiveMark)
            recursive = true;
        else if (part != QStringLiteral("."))
            kept.append(part);
    }
    const QString dir =
        kept.isEmpty() ? root
                       : QDir::cleanPath(root + QLatin1Char('/') + kept.join(QLatin1Char('/')));
    // Граница проекта — по канону (ProjectPath), а не префиксом строки: корень с
    // хвостовым «/» иначе не совпадал бы, а «/проект2» считался бы «/проект».
    if (!ProjectPath::inside(root, dir))
        return files;

    QDirIterator it(dir, {mask}, QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks,
                    recursive ? QDirIterator::Subdirectories : QDirIterator::NoIteratorFlags);
    const QString rootPrefix = root.endsWith(QLatin1Char('/')) ? root : root + QLatin1Char('/');
    // Отбор — «первые по алфавиту», а не «первые попавшиеся»: QDirIterator
    // отдаёт файлы в порядке обхода каталогов, поэтому прежний срез по limit
    // ДО сортировки выбирал набор, зависящий от порядка обхода: на одном и том
    // же дереве обзор показывал разные файлы. Обход ограничен kGlobScanLimit.
    while (it.hasNext()) {
        const QString path = it.next();
        if (inSkippedDir(path.mid(rootPrefix.size())))
            continue;
        files.append(path);
        if (files.size() >= kGlobScanLimit)
            break;
    }
    files.sort();
    if (files.size() > limit)
        files = files.mid(0, limit);
    return files;
}

// Имя теста из фильтра: класс и функция через разделитель. Пусто — фильтра нет.
// Разделитель у каждого запускающего свой (Qt Test «::», gtest «.», ctest и go —
// регулярное выражение), поэтому склейка одна, а разделитель — аргумент.
QString testFilter(const QString &suite, const QString &function, const QString &separator)
{
    if (suite.isEmpty())
        return function;
    if (function.isEmpty())
        return suite;
    return suite + separator + function;
}

QString testCommand(const QString &root, const QString &suiteName, const QString &functionName)
{
    if (root.isEmpty())
        return QString();

    const QString suite = suiteName.trimmed();
    const QString function = functionName.trimmed();
    const bool filtered = !suite.isEmpty() || !function.isEmpty();

    // CMake/CTest — свой случай первым: проект может быть на C++ и не иметь
    // ни package.json, ни Cargo.toml, а промах по каталогу сборки стоит шага.
    const QString buildDir = ctestDir(root);
    if (!buildDir.isEmpty()) {
        QString command =
            QStringLiteral("ctest --test-dir %1 --output-on-failure").arg(shellQuote(buildDir));
        if (filtered) {
            // -R — регулярное выражение по имени теста, а разделитель класса и
            // функции у фреймворков разный («Класс::функция» у Qt Test,
            // «Класс.функция» у gtest): точка в регулярном выражении и значит
            // «любой символ», так что фильтр ложится на оба варианта без догадки.
            const QString regex = testFilter(suite, function, QStringLiteral(".*"));
            command += QStringLiteral(" -R %1").arg(shellQuote(regex));
        }
        return command;
    }
    // pytest: маркеры конфигурации или сам каталог tests/.
    if (hasFile(root, QStringLiteral("pytest.ini")) || hasFile(root, QStringLiteral("tox.ini")) ||
        hasFile(root, QStringLiteral("conftest.py")) ||
        QFileInfo(root + QStringLiteral("/tests")).isDir()) {
        // Имя файла теста — это node id: он точнее -k и не требует угадывать
        // класс. Иначе -k: подстрока имени теста, а класс с функцией сразу —
        // выражение «класс and функция» (той же грамматикой pytest).
        if (suite.contains(QLatin1Char('/')) || suite.endsWith(QLatin1String(".py"))) {
            const QString nodeId = testFilter(suite, function, QStringLiteral("::"));
            return QStringLiteral("python3 -m pytest -q %1").arg(shellQuote(nodeId));
        }
        if (!filtered)
            return QStringLiteral("python3 -m pytest -q");
        const QString expr = testFilter(suite, function, QStringLiteral(" and "));
        return QStringLiteral("python3 -m pytest -q -k %1").arg(shellQuote(expr));
    }
    if (hasFile(root, QStringLiteral("package.json"))) {
        QFile file(root + QStringLiteral("/package.json"));
        if (file.open(QIODevice::ReadOnly)) {
            const QByteArray text = file.readAll();
            // Ловим именно скрипт "test": иначе npm test молча напишет
            // «нет скрипта test» и шаг потерян.
            if (text.contains("\"test\"")) {
                // jest и vitest: позиционный аргумент — файл (или его часть),
                // -t — имя теста. Другого общего способа у npm нет.
                QString command = QStringLiteral("npm test --silent");
                if (!suite.isEmpty())
                    command += QStringLiteral(" -- %1").arg(shellQuote(suite));
                if (!function.isEmpty())
                    command += QStringLiteral(" -t %1").arg(shellQuote(function));
                return command;
            }
        }
    }
    if (hasFile(root, QStringLiteral("Cargo.toml"))) {
        if (!filtered)
            return QStringLiteral("cargo test --quiet");
        return QStringLiteral("cargo test --quiet %1")
            .arg(shellQuote(testFilter(suite, function, QStringLiteral("::"))));
    }
    if (hasFile(root, QStringLiteral("go.mod"))) {
        if (!filtered)
            return QStringLiteral("go test ./...");
        // -run — тоже регулярное выражение по имени теста.
        return QStringLiteral("go test ./... -run %1")
            .arg(shellQuote(testFilter(suite, function, QStringLiteral(".*"))));
    }
    // Makefile с целью test: правило ставится двоеточием в начале строки.
    // Фильтра по имени make не принимает — вызывающий об этом скажет сам.
    QFile makefile(root + QStringLiteral("/Makefile"));
    if (makefile.open(QIODevice::ReadOnly)) {
        const QStringList lines = QString::fromUtf8(makefile.readAll()).split(QLatin1Char('\n'));
        for (const QString &line : lines) {
            if (line.startsWith(QLatin1String("test:")))
                return QStringLiteral("make test");
        }
    }
    return QString();
}

Result applyServerEdits(const Context &context, const QVariantList &files)
{
    // Те же правила, что у edit_file/write_file: только в режиме «Спрашивать»
    // агент не пишет ничего. Режим с подтверждением сюда доходит уже
    // разрешённым: разрешение спрашивает контроллер перед вызовом.
    if (context.access == QLatin1String("ask"))
        return failure(
            QStringLiteral("запись запрещена: доступ «Спрашивать». Покажи правку текстом."));
    if (files.isEmpty())
        return failure(QStringLiteral("сервер не вернул правок"));

    // Сначала проверяем и собираем все файлы в памяти: ошибка на середине не
    // должна оставить половину проекта переименованной.
    struct Planned
    {
        QString filePath;
        QString key;
        FileText source;
        QString text;
        QVector<QPair<QPair<int, int>, QString>> edits; // ((начало, конец), текст)
    };
    QVector<Planned> plans;

    for (const QVariant &entry : files) {
        const QVariantMap file = entry.toMap();
        const QString listed = file.value(QStringLiteral("path")).toString();
        bool inside = false;
        const QString filePath = resolveInProject(context.root, listed, &inside);
        if (!inside)
            return failure(QStringLiteral("путь вне проекта: %1").arg(listed));

        QFile input(filePath);
        if (!input.open(QIODevice::ReadOnly)) {
            return failure(QStringLiteral("не прочитался %1: %2").arg(listed, input.errorString()));
        }
        const QByteArray raw = input.readAll();
        input.close();

        Planned plan;
        plan.filePath = filePath;
        plan.key = journalKey(context.root, filePath);
        plan.source = decode(raw);
        plan.text = plan.source.text;

        const QVariantList rawEdits = file.value(QStringLiteral("edits")).toList();
        for (const QVariant &rawEdit : rawEdits) {
            const QVariantMap edit = rawEdit.toMap();
            const int start =
                offsetAtLspPosition(plan.text, edit.value(QStringLiteral("line")).toInt(),
                                    edit.value(QStringLiteral("character")).toInt());
            const int endLine = edit.value(QStringLiteral("endLine")).toInt();
            const int endCharacter = edit.value(QStringLiteral("endCharacter")).toInt();
            int end = offsetAtLspPosition(plan.text, endLine, endCharacter);
            // Конец файла серверы кодируют по-разному: qmlls в
            // textDocument/formatting ставит конец файла строкой сразу за
            // последней (её номера в файле уже нет). Читаем такую позицию как
            // конец файла — иначе форматирование QML не применилось бы вовсе
            // («строка вне файла»). Выдумкой это не считается: позиция ровно на
            // одну строку за последней, а не любые числа.
            if (end < 0 && endCharacter == 0 && endLine == plan.text.count(QLatin1Char('\n')) + 1) {
                end = plan.text.size();
            }
            if (start < 0 || end < 0 || end < start) {
                return failure(QStringLiteral("%1: правка сервера вне файла (строка %2) — "
                                              "текст на диске не совпал с тем, что знает сервер")
                                   .arg(plan.key)
                                   .arg(edit.value(QStringLiteral("line")).toInt() + 1));
            }
            plan.edits.append(
                qMakePair(qMakePair(start, end), edit.value(QStringLiteral("newText")).toString()));
        }
        if (plan.edits.isEmpty())
            continue;

        // По возрастанию начала — так видно перекрытие, а применяем в обратном
        // порядке: правка не меняет координаты тех, что левее.
        std::sort(plan.edits.begin(), plan.edits.end(), [](const auto &left, const auto &right) {
            return left.first.first < right.first.first;
        });
        for (int i = 1; i < plan.edits.size(); ++i) {
            if (plan.edits.at(i).first.first < plan.edits.at(i - 1).first.second) {
                return failure(QStringLiteral("%1: правки сервера перекрываются — "
                                              "применить их одной записью нельзя")
                                   .arg(plan.key));
            }
        }
        for (int i = plan.edits.size() - 1; i >= 0; --i) {
            const auto &edit = plan.edits.at(i);
            plan.text.replace(edit.first.first, edit.first.second - edit.first.first, edit.second);
        }
        plans.append(plan);
    }

    if (plans.isEmpty())
        return failure(QStringLiteral("правки сервера ничего не меняют"));

    Result result;
    int totalEdits = 0;
    QStringList written;
    for (const Planned &plan : plans) {
        const QByteArray bytes = encode(plan.text, plan.source.bom, plan.source.crlf);
        if (bytes == encode(plan.source.text, plan.source.bom, plan.source.crlf))
            continue; // правка не изменила текст — писать незачем
        // Тот же QSaveFile, что у edit_file: при сбое на диске остаётся старый
        // файл, права существующего сохраняет сам.
        QSaveFile out(plan.filePath);
        if (!out.open(QIODevice::WriteOnly)) {
            return failure(QStringLiteral("не записался %1: %2").arg(plan.key, out.errorString()));
        }
        if (out.write(bytes) != bytes.size())
            return failure(QStringLiteral("запись %1 прервалась").arg(plan.key));
        if (!out.commit())
            return failure(QStringLiteral("не записался %1: %2").arg(plan.key, out.errorString()));
        totalEdits += int(plan.edits.size());
        written.append(QStringLiteral("%1 (%2)").arg(plan.key).arg(plan.edits.size()));
        // Своя запись — свежее чтение: отпечаток кладём в журнал, иначе
        // следующая правка без base_sha1 упёрлась бы в устаревший sha1.
        result.stamps.insert(plan.key, fingerprint(bytes));
        result.writtenPaths.append(plan.filePath);
    }

    if (written.isEmpty())
        return failure(QStringLiteral("правки сервера ничего не меняют"));
    result.output = QStringLiteral("правок %1 в файлах %2: %3")
                        .arg(totalEdits)
                        .arg(written.size())
                        .arg(written.join(QStringLiteral(", ")));
    // Один файл — тот же отпечаток, что у edit_file: по нему откат правки
    // сверяется с диском, а форматирование переписывает файл ещё раз уже
    // после правки агента (ChatController::finishFormat) и без него откат
    // всегда отказывал бы «файл изменён после правки».
    if (result.stamps.size() == 1) {
        result.stampPath = result.stamps.constBegin().key();
        result.stamp = result.stamps.constBegin().value();
    }
    return result;
}

Result run(const Context &context, const QString &name, const QJsonObject &arguments)
{
    const QString path = arguments.value(QStringLiteral("path")).toString();
    bool inside = false;

    if (name == QLatin1String("list_dir")) {
        const QString dirPath = resolveInProject(context.root, path, &inside);
        if (!inside)
            return failure(QStringLiteral("путь вне проекта: %1").arg(path));
        const QDir dir(dirPath);
        if (!dir.exists())
            return failure(QStringLiteral("нет такого каталога: %1").arg(path));
        QStringList lines;
        const QFileInfoList entries = dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot,
                                                        QDir::DirsFirst | QDir::Name);
        for (const QFileInfo &info : entries) {
            if (lines.size() >= 200) {
                lines.append(QStringLiteral("… список обрезан"));
                break;
            }
            lines.append(info.isDir() ? info.fileName() + QLatin1Char('/') : info.fileName());
        }
        Result result;
        result.output =
            lines.isEmpty() ? QStringLiteral("каталог пуст") : lines.join(QLatin1Char('\n'));
        return result;
    }

    if (name == QLatin1String("read_file")) {
        const QString filePath = resolveInProject(context.root, path, &inside);
        if (!inside)
            return failure(QStringLiteral("путь вне проекта: %1").arg(path));
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly))
            return failure(QStringLiteral("не открылся %1: %2").arg(path, file.errorString()));
        // Отпечаток считается по байтам на диске — тем же, что проверит edit_file.
        const QByteArray raw = file.readAll();
        const QString stamp = fingerprint(raw);
        const QStringList all = toLf(QString::fromUtf8(raw)).split(QLatin1Char('\n'));
        // Частичное чтение — правило: модель читает 500-строчный файл ради одной
        // функции в 15 строк, а платит за это весь контекст.
        // Ноль/пустое значение диапазоном не считаем: иначе `start_line: 0`
        // открывал бы дверь к полному чтению в обход правила.
        const int rangeFirst = arguments.value(QStringLiteral("start_line")).toInt(0);
        const int rangeLast = arguments.value(QStringLiteral("end_line")).toInt(0);
        const bool hasRange = rangeFirst > 0 || rangeLast > 0;
        // Без диапазона читаем только то, что влезает в бюджет вывода: число
        // строк само по себе не спасает — замер по проекту даёт медиану
        // 47 байт на строку и p90 74, а строки минифицированного файла бывают
        // в килобайты. Отказ лучше молчаливого обрезания.
        if (!hasRange && (all.size() > kReadWholeFileLimit || raw.size() > kToolClipLimit)) {
            return failure(QStringLiteral("файл %1 — %2 строк (%3 КБ): укажи "
                                          "start_line/end_line (или сначала file_skeleton)")
                               .arg(path)
                               .arg(all.size())
                               .arg(raw.size() / 1024));
        }
        int first = arguments.value(QStringLiteral("start_line")).toInt(1);
        int last = arguments.value(QStringLiteral("end_line")).toInt(0);
        first = qBound(1, first, qMax(1, all.size()));
        if (last <= 0 || last > all.size())
            last = all.size();
        if (first > last)
            return failure(QStringLiteral("пустой диапазон строк: %1-%2").arg(first).arg(last));
        // Сколько запрошено — помним до среза по kReadRangeLimit: подсказка
        // «продолжай с…» должна знать, что модель просила больше.
        const int askedLast = last;
        last = qMin(last, first + kReadRangeLimit - 1);

        // Журнал чтения ведёт контроллер: по нему правка без base_sha1 узнаёт,
        // что файл менялся после того, как модель его видела.
        const QString key = journalKey(context.root, filePath);
        Result result;
        result.stampPath = key;
        result.stamp = stamp;
        result.readFirst = first;
        result.readLast = last;
        // Тот же диапазон того же файла, уже отданный модели в этом ходе, —
        // шапка вместо текста: он уже в диалоге шага, а повтор стоил бы
        // столько же (≈3 тыс. токенов за 12 КБ). Право на дедуп даёт журнал
        // диапазонов: он живёт ровно столько, сколько живёт текст в диалоге, —
        // новый ход и сокращённый шаг его снимают (см. shrinkStepMessages).
        if (coverContains(context.readCovers.value(key), stamp, first, last)) {
            result.output = QStringLiteral("%1 (строки %2-%3 из %4, sha1=%5) — без изменений: "
                                           "этот текст уже в диалоге выше, второй раз не шлётся")
                                .arg(path)
                                .arg(first)
                                .arg(last)
                                .arg(all.size())
                                .arg(stamp);
            return result;
        }

        // Режет не число строк, а бюджет вывода: в 12 КБ влезает ≈250 строк
        // медианного файла и ≈160 плотного (замер по проекту). Раньше диапазон
        // резался clip() уже после шапки: модель видела «строки 1-400», а получала
        // ≈240 и не знала, где остановилась. Теперь шапка правдива, а хвост
        // говорит, с какой строки продолжать.
        // Резерв под шапку и подсказку в хвосте считается по факту: путь в
        // глубоком дереве сам стоит сотни байт, и прежние фиксированные 200
        // давали шапке вытеснить хвост — модель получала меньше строк, чем ей
        // обещали, и не знала, откуда продолжать.
        const int reserve = 200 + utf8Bytes(path);
        // Бюджет считается в байтах UTF-8 (utf8Bytes): кириллица занимает два
        // байта на символ, и по QString::size() в те же 12 КБ влезало вдвое
        // больше, чем обещано.
        const int budget = kToolClipLimit - reserve;
        QStringList numbered;
        int used = 0;
        int shownLast = first - 1;
        bool lineCut = false;
        for (int i = first; i <= last; ++i) {
            QString line = all.at(i - 1);
            // Строка минифицированного файла бывает длиннее всего бюджета:
            // режем её сами и честно помечаем, а не отдаём клипу весь вывод.
            int lineBytes = utf8Bytes(line);
            if (lineBytes > budget) {
                line = line.left(cutByBytes(line, budget)) + QStringLiteral(" …");
                lineBytes = utf8Bytes(line);
                lineCut = true;
            }
            // «%1|» — номер в пять знаков и разделитель, шесть ASCII-байт, плюс
            // перевод строки. Считать их по готовой строке значило бы прогонять
            // весь текст второй раз на каждую строку файла.
            const int totalBytes = lineBytes + 6 + 1;
            if (shownLast >= first && used + totalBytes > budget)
                break;
            numbered.append(QStringLiteral("%1|%2").arg(i, 5).arg(line));
            used += totalBytes;
            shownLast = i;
        }

        // Отпечаток в шапке: его же модель вернёт в edit_file.base_sha1, иначе
        // правка поверх устаревшего чтения затрёт чужие изменения.
        //
        // Сборка вывода — по строкам, а не clipToBytes по всему тексту: клип
        // резал посреди строки и съедал хвост с «продолжай с…», то есть ровно
        // то, по чему модель узнаёт, откуда читать дальше. Поэтому строки
        // отбрасываются с конца (шапка и хвост пересчитываются), пока ответ не
        // влезет в kToolClipLimit целиком: строка всегда целая, а указатель
        // следующего диапазона на месте.
        QString output;
        for (;;) {
            const QString head = QStringLiteral("%1 (строки %2-%3 из %4, sha1=%5)")
                                     .arg(path)
                                     .arg(first)
                                     .arg(shownLast < first ? first : shownLast)
                                     .arg(all.size())
                                     .arg(stamp);
            QString tail;
            if (shownLast < askedLast) {
                tail = QStringLiteral("\n… дальше не прочитано (лимит вывода %1 КБ): "
                                      "продолжай с start_line=%2")
                           .arg(kToolClipLimit / 1024)
                           .arg(qMax(first, shownLast) + 1);
            }
            if (lineCut)
                tail += QStringLiteral("\n… длинные строки обрезаны");
            output = head + QLatin1Char('\n') + numbered.join(QLatin1Char('\n')) + tail;
            if (utf8Bytes(output) <= kToolClipLimit || numbered.isEmpty())
                break;
            numbered.removeLast();
            --shownLast;
        }
        result.output = output;
        return result;
    }

    if (name == QLatin1String("file_skeleton")) {
        const QString filePath = resolveInProject(context.root, path, &inside);
        if (!inside)
            return failure(QStringLiteral("путь вне проекта: %1").arg(path));
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly))
            return failure(QStringLiteral("не открылся %1: %2").arg(path, file.errorString()));
        // Скелет — чтение файла целиком, и потолок у него тот же, что у чтения
        // по маске (kGlobHashLimit): минифицированная сборка в 40 МБ иначе
        // тянулась бы в память ради 150 сигнатур. Выше потолка — честный отказ
        // с советом читать диапазоном, а не скелет по первым килобайтам:
        // обрезанный скелет выглядел бы полной картой файла.
        const qint64 fileSize = file.size();
        if (fileSize > kGlobHashLimit) {
            return failure(QStringLiteral("файл %1 — %2 КБ: скелет не строится для файла больше "
                                          "%3 КБ, читай read_file по диапазону")
                               .arg(path)
                               .arg(fileSize / 1024)
                               .arg(kGlobHashLimit / 1024));
        }
        Result result;
        // decode снимает BOM и приводит переводы строк до разбора: иначе BOM
        // попадает в первую сигнатуру, а «\r» — в текст узла.
        // Скелет — тоже вывод инструмента: в крайнем случае 150 сигнатур по
        // kSkeletonLineLimit дали бы 24 КБ, поэтому бюджет общий, как у остальных.
        result.output = clipToBytes(skeleton(path, decode(file.readAll()).text), kToolClipLimit);
        return result;
    }

    if (name == QLatin1String("search_text")) {
        const QString query = arguments.value(QStringLiteral("query")).toString();
        if (query.isEmpty())
            return failure(QStringLiteral("пустой запрос"));
        const QString dirPath = resolveInProject(context.root, path, &inside);
        if (!inside)
            return failure(QStringLiteral("путь вне проекта: %1").arg(path));

        // Поиск целиком в индексе (ProjectIndex): список путей собирается один
        // раз, а текст проиндексированных файлов лежит в памяти вместе с
        // триграммами, поэтому повторный поиск не читает диск. Файл, изменённый
        // в обход инструментов, сверяется с диском по mtime/size — совпадение
        // всегда в актуальном тексте, а не в забытом кэше.
        const QDir rootDir(QDir(context.root).absolutePath());
        // path сужает поиск до подкаталога: отсекаем по префиксу относительного
        // пути, а не вторым обходом.
        const QString relativeDir = rootDir.relativeFilePath(dirPath);
        const ProjectIndex::Search found = ProjectIndex::search(
            context.root, query, relativeDir == QLatin1String(".") ? QString() : relativeDir,
            kSearchHits);
        QStringList hits;
        hits.reserve(found.matches.size() + 2);
        for (const ProjectIndex::Match &match : found.matches) {
            hits.append(
                QStringLiteral("%1:%2: %3").arg(match.file).arg(match.line).arg(match.text));
        }
        Result result;
        if (hits.isEmpty()) {
            result.output = QStringLiteral("не найдено: %1").arg(query);
            return result;
        }
        // Об обрезанных результатах модель должна знать: иначе «больше нет»
        // и «есть ещё» выглядят одинаково.
        if (found.more)
            hits.append(QStringLiteral("… совпадений больше: сузь запрос или path"));
        if (found.listTruncated)
            hits.append(QStringLiteral("… индекс обрезан (%1 файлов): см. TASKS.md")
                            .arg(ProjectIndex::kMaxFiles));
        result.output = clipToBytes(hits.join(QLatin1Char('\n')), kToolClipLimit);
        return result;
    }

    if (name == QLatin1String("edit_file")) {
        if (context.access == QLatin1String("ask")) {
            return failure(
                QStringLiteral("запись запрещена: доступ «Спрашивать». Покажи правку текстом."));
        }
        const QString filePath = resolveInProject(context.root, path, &inside);
        if (!inside)
            return failure(QStringLiteral("путь вне проекта: %1").arg(path));

        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly))
            return failure(QStringLiteral("не открылся %1: %2").arg(path, file.errorString()));
        const QByteArray raw = file.readAll();
        const QString key = journalKey(context.root, filePath);
        // Правка поверх устаревшего чтения затирает чужие изменения: если модель
        // передала отпечаток из read_file, он должен совпасть с диском.
        const QString base = arguments.value(QStringLiteral("base_sha1")).toString().trimmed();
        const QString current = fingerprint(raw);
        if (!base.isEmpty() && base.compare(current, Qt::CaseInsensitive) != 0) {
            return failure(QStringLiteral("%1 изменился после чтения: отпечаток чтения %2, "
                                          "на диске %3 — перечитай файл и повтори правку; "
                                          "файл не изменён")
                               .arg(path, base, current));
        }
        // Без base_sha1 остаётся журнал: команда, отработавшая после read_file,
        // меняет файл в обход модельного отпечатка.
        if (base.isEmpty()) {
            const QString refusal = staleRead(context, key, current);
            if (!refusal.isEmpty())
                return failure(refusal);
        }
        const FileText original = decode(raw);
        file.close();
        QString updated = original.text;

        // Пакет правок: [{find, replace, all}] — серия из десяти замен по одному
        // вызову — это десять шагов агента. Адрес у пакета один на всех: либо
        // текст (find), либо структура (symbol, start_line/end_line). Смешать
        // их значило бы считать вторую правку по координатам, съехавшим от
        // первой.
        const QJsonArray edits = arguments.value(QStringLiteral("edits")).toArray();
        const bool batch = !edits.isEmpty();
        QVector<QJsonObject> items;
        items.reserve(batch ? edits.size() : 1);
        if (batch) {
            for (const QJsonValue &value : edits)
                items.append(value.toObject());
        } else {
            items.append(arguments);
        }
        bool anySymbol = false;
        bool anyLines = false;
        bool anyFind = false;
        for (const QJsonObject &item : items) {
            if (isSymbolEdit(item))
                anySymbol = true;
            else if (isLinesEdit(item))
                anyLines = true;
            else
                anyFind = true;
        }
        if ((anySymbol || anyLines) && anyFind) {
            return failure(QStringLiteral("в одном пакете смешаны адреса правок (find и "
                                          "symbol/start_line): раздели их по вызовам; "
                                          "файл не изменён"));
        }
        // Отказ правки — один текст на оба пути: пакет говорит, которая из них
        // не прошла, одиночный вызов — что именно не так.
        auto editFailure = [&](int index, const QString &error) {
            return batch ? failure(QStringLiteral("правка %1 из %2 не применена: %3; "
                                                  "файл не изменён")
                                       .arg(index + 1)
                                       .arg(items.size())
                                       .arg(error))
                         : failure(QStringLiteral("%1: %2").arg(error, path));
        };

        int applied = 0;
        if (anySymbol || anyLines) {
            // Границы считаются по исходному тексту, а замены идут от конца к
            // началу: после первой правки и номера строк, и смещения съехали бы.
            const QString ext = QFileInfo(filePath).suffix().toLower();
            QVector<Splice> splices;
            splices.reserve(items.size());
            for (int i = 0; i < items.size(); ++i) {
                Splice splice;
                const QString error = structuralSplice(ext, original.text, items.at(i), &splice);
                if (!error.isEmpty())
                    return editFailure(i, error);
                splices.append(splice);
            }
            const QString error = applySplices(&updated, splices);
            if (!error.isEmpty())
                return failure(QStringLiteral("%1; файл не изменён").arg(error));
            applied = splices.size();
        } else {
            for (int i = 0; i < items.size(); ++i) {
                const QJsonObject edit = items.at(i);
                QString find = edit.value(QStringLiteral("find")).toString();
                QString replace = edit.value(QStringLiteral("replace")).toString();
                normalizeEol(&find);
                normalizeEol(&replace);
                const QString error = applyEdit(&updated, find, replace,
                                                edit.value(QStringLiteral("all")).toBool(false));
                if (!error.isEmpty()) {
                    // Ничего не пишем: половина пакета — это худший вид правки.
                    return editFailure(i, error);
                }
                ++applied;
            }
        }

        const QByteArray bytes = encode(updated, original.bom, original.crlf);
        // Снимок прежнего текста — до записи, а не после неё: падение
        // посреди записи оставило бы и файл недописанным, и откат невозможным.
        // Неудача снимка правку не отменяет — о ней сказано в выводе.
        QString snapError;
        const QString snapshotId =
            FileHistory::save(context.root, filePath, raw, false, &snapError);
        // Атомарная запись (QSaveFile), как в ProjectReplace и CodeDocument:
        // при сбое на диске остаётся старый файл, а не половина нового. Права
        // существующего файла QSaveFile сохраняет сам.
        QSaveFile out(filePath);
        if (!out.open(QIODevice::WriteOnly))
            return failure(QStringLiteral("не записался %1: %2").arg(path, out.errorString()));
        if (out.write(bytes) != bytes.size())
            return failure(QStringLiteral("запись %1 прервалась").arg(path));
        if (!out.commit())
            return failure(QStringLiteral("не записался %1: %2").arg(path, out.errorString()));
        Result result;
        result.output = QStringLiteral("правка %1: правок %2, строк %3 → %4")
                            .arg(path)
                            .arg(applied)
                            .arg(lineCount(original.text), lineCount(updated));
        // Диф в ответе: модель видит, что именно легло на диск, и заметит, если
        // попала не туда. Карточка вызова показывает то же без чтения файла.
        const QString diff = changedDiff(original.text, updated);
        if (!diff.isEmpty())
            result.output += QLatin1Char('\n') + diff;
        if (!snapError.isEmpty()) {
            result.output += QStringLiteral("\nснимок прежней версии не сделан: %1 — "
                                            "откатить эту правку будет нечем")
                                 .arg(snapError);
        }
        result.snapshotId = snapshotId;
        // Своя же правка — свежее чтение: следующая правка без base_sha1 не
        // должна упираться в устаревший журнал.
        result.stampPath = key;
        result.stamp = fingerprint(bytes);
        result.writtenPaths.append(filePath);
        // Диапазон для rangeFormatting: сервер выровняет только тронутое.
        const QPair<int, int> changed = changedLineRange(original.text, updated);
        result.changeStartLine = changed.first;
        result.changeEndLine = changed.second;
        return result;
    }

    if (name == QLatin1String("write_file")) {
        if (context.access == QLatin1String("ask")) {
            return failure(
                QStringLiteral("запись запрещена: доступ «Спрашивать». Покажи правку текстом."));
        }
        const QString filePath = resolveInProject(context.root, path, &inside);
        if (!inside)
            return failure(QStringLiteral("путь вне проекта: %1").arg(path));

        // Перезапись существующего файла — тот же риск, что у edit_file: без
        // отпечатка чтения она молча затирает чужие изменения. Новый файл
        // создавать безопасно, поэтому base_sha1 нужен только поверх старого.
        QByteArray raw;
        bool exists = true;
        {
            QFile existing(filePath);
            if (!existing.exists()) {
                exists = false;
            } else if (!existing.open(QIODevice::ReadOnly)) {
                return failure(
                    QStringLiteral("не открылся %1: %2").arg(path, existing.errorString()));
            } else {
                raw = existing.readAll();
            }
        }
        const QString base = arguments.value(QStringLiteral("base_sha1")).toString().trimmed();
        const bool overwrite = arguments.value(QStringLiteral("overwrite")).toBool(false);
        const QString key = journalKey(context.root, filePath);
        if (exists) {
            const QString disk = fingerprint(raw);
            if (base.isEmpty() && !overwrite) {
                return failure(QStringLiteral("запись %1 отклонена: файл уже существует "
                                              "(на диске %2) — передай base_sha1 из read_file, "
                                              "чтобы заменить прочитанное, или overwrite=true, "
                                              "если файл пишется заново целиком; файл не изменён")
                                   .arg(path, disk));
            }
            if (!base.isEmpty() && base.compare(disk, Qt::CaseInsensitive) != 0) {
                return failure(QStringLiteral("%1 изменился после чтения: отпечаток чтения %2, "
                                              "на диске %3 — перечитай файл и повтори запись; "
                                              "файл не изменён")
                                   .arg(path, base, disk));
            }
            // overwrite=true освобождает от base_sha1, но не от журнала: файл,
            // изменённый командой после чтения, всё равно требует перечитать.
            if (base.isEmpty()) {
                const QString refusal = staleRead(context, key, disk);
                if (!refusal.isEmpty())
                    return failure(refusal);
            }
        } else if (!base.isEmpty()) {
            return failure(QStringLiteral("запись %1 отклонена: файла нет, а base_sha1 передан — "
                                          "отпечаток относится к другому файлу; для нового файла "
                                          "base_sha1 не нужен")
                               .arg(path));
        }

        if (!QDir().mkpath(QFileInfo(filePath).absolutePath()))
            return failure(QStringLiteral("не создался каталог для %1").arg(path));
        // Поверх существующего файла сохраняем BOM и переводы строк: иначе
        // перезапись CRLF-файла переписывала бы его целиком в LF (шумный diff).
        const FileText original = decode(raw);
        QString text = arguments.value(QStringLiteral("content")).toString();
        normalizeEol(&text);
        const QByteArray content =
            exists ? encode(text, original.bom, original.crlf) : text.toUtf8();
        // Снимок — до записи, как у edit_file. Нового файла до правки не было:
        // снимок с absent говорит, что откат его удалит.
        QString snapError;
        const QString snapshotId =
            FileHistory::save(context.root, filePath, raw, !exists, &snapError);
        // Тот же QSaveFile, что у edit_file: новый файл появляется сразу
        // целым, а старый переживает сбой записи.
        QSaveFile out(filePath);
        if (!out.open(QIODevice::WriteOnly))
            return failure(QStringLiteral("не записался %1: %2").arg(path, out.errorString()));
        if (out.write(content) != content.size())
            return failure(QStringLiteral("запись %1 прервалась").arg(path));
        if (!out.commit())
            return failure(QStringLiteral("не записался %1: %2").arg(path, out.errorString()));
        Result result;
        result.output =
            QStringLiteral("записано: %1 (%2 байт, %3)")
                .arg(path)
                .arg(content.size())
                .arg(exists ? QStringLiteral("перезапись") : QStringLiteral("новый файл"));
        if (!snapError.isEmpty()) {
            result.output += QStringLiteral("\nснимок прежней версии не сделан: %1 — "
                                            "откатить эту запись будет нечем")
                                 .arg(snapError);
        }
        result.snapshotId = snapshotId;
        result.stampPath = key;
        result.stamp = fingerprint(content);
        result.writtenPaths.append(filePath);
        // Весь файл — это тоже диапазон; при новой записи он и есть правка.
        const QPair<int, int> changed = changedLineRange(exists ? original.text : QString(), text);
        result.changeStartLine = changed.first;
        result.changeEndLine = changed.second;
        return result;
    }

    if (name == QLatin1String("delete_file")) {
        if (context.access == QLatin1String("ask")) {
            return failure(
                QStringLiteral("удаление запрещено: доступ «Спрашивать». Покажи, что убрать."));
        }
        const QString filePath = resolveInProject(context.root, path, &inside);
        if (!inside)
            return failure(QStringLiteral("путь вне проекта: %1").arg(path));
        const QFileInfo info(filePath);
        if (!info.exists())
            return failure(QStringLiteral("нет такого файла: %1").arg(path));
        // Каталог — не файл: рекурсивное удаление дерева и его снимок — другая
        // задача (откат пришлось бы собирать из множества снимков), а для дерева
        // есть run_command rm -r при полном доступе.
        if (info.isDir())
            return failure(
                QStringLiteral("%1 — каталог: delete_file удаляет только файлы").arg(path));
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly))
            return failure(QStringLiteral("не открылся %1: %2").arg(path, file.errorString()));
        const QByteArray raw = file.readAll();
        file.close();
        // Та же сверка, что у правки: файл, изменённый после чтения командой,
        // удалять нельзя — модель видит не то, что лежит на диске.
        const QString key = journalKey(context.root, filePath);
        const QString refusal = staleRead(context, key, fingerprint(raw));
        if (!refusal.isEmpty())
            return failure(refusal);
        // Снимок здесь — условие, а не страховка (в отличие от правки): байты
        // удалённого файла больше негде взять, а без снимка такое удаление
        // необратимо. Отказ лучше молчаливой потери.
        QString snapError;
        const QString snapshotId =
            FileHistory::save(context.root, filePath, raw, false, &snapError);
        if (snapshotId.isEmpty()) {
            return failure(QStringLiteral("удаление %1 отменено: снимок для отката не сделан (%2)")
                               .arg(path, snapError));
        }
        if (!QFile::remove(filePath))
            return failure(QStringLiteral("%1 не удалился").arg(path));
        Result result;
        result.output =
            QStringLiteral("удалено: %1 (%2 байт) — «вернуть как было» восстановит файл")
                .arg(path)
                .arg(raw.size());
        result.snapshotId = snapshotId;
        result.stampPath = key;
        // Файла больше нет, и пустой отпечаток — именно это состояние диска:
        // по нему откат сверяет, что удалённый файл никто не создал заново.
        result.stamp = QString();
        result.writtenPaths.append(filePath);
        return result;
    }

    if (name == QLatin1String("move_file")) {
        if (context.access == QLatin1String("ask")) {
            return failure(
                QStringLiteral("перемещение запрещено: доступ «Спрашивать». Покажи, что куда."));
        }
        const QString sourcePath = resolveInProject(context.root, path, &inside);
        if (!inside)
            return failure(QStringLiteral("путь вне проекта: %1").arg(path));
        const QString destination =
            arguments.value(QStringLiteral("destination")).toString().trimmed();
        if (destination.isEmpty())
            return failure(QStringLiteral("move_file: не указан destination — новый путь"));
        bool destinationInside = false;
        const QString targetPath = resolveInProject(context.root, destination, &destinationInside);
        if (!destinationInside)
            return failure(QStringLiteral("путь вне проекта: %1").arg(destination));
        if (sourcePath == targetPath)
            return failure(
                QStringLiteral("move_file: path и destination — один и тот же файл: %1").arg(path));
        const QFileInfo info(sourcePath);
        if (!info.exists())
            return failure(QStringLiteral("нет такого файла: %1").arg(path));
        if (info.isDir())
            return failure(
                QStringLiteral("%1 — каталог: move_file перемещает только файлы").arg(path));
        // Замена по новому пути не делается: у снимка один файл, и откат такого
        // перемещения затёр бы чужой файл на старом месте.
        if (QFileInfo::exists(targetPath)) {
            return failure(QStringLiteral("move_file: %1 уже существует — перемещение с заменой "
                                          "не делается")
                               .arg(destination));
        }
        QFile file(sourcePath);
        if (!file.open(QIODevice::ReadOnly))
            return failure(QStringLiteral("не открылся %1: %2").arg(path, file.errorString()));
        const QByteArray raw = file.readAll();
        file.close();
        const QString key = journalKey(context.root, sourcePath);
        const QString refusal = staleRead(context, key, fingerprint(raw));
        if (!refusal.isEmpty())
            return failure(refusal);
        // Снимок — с новым путём в шапке: откат — обратный mv, и ему надо знать,
        // откуда забирать файл. Не сделался — перемещение отменяется: иначе
        // карточка обещала бы откат, которого нет.
        QString snapError;
        const QString snapshotId =
            FileHistory::saveMove(context.root, sourcePath, targetPath, raw, &snapError);
        if (snapshotId.isEmpty()) {
            return failure(
                QStringLiteral("перемещение %1 отменено: снимок для отката не сделан (%2)")
                    .arg(path, snapError));
        }
        if (!QDir().mkpath(QFileInfo(targetPath).absolutePath())) {
            return failure(QStringLiteral("не создался каталог для %1").arg(destination));
        }
        if (!QFile::rename(sourcePath, targetPath)) {
            // Разные файловые системы (rename через них не проходит): копия
            // с удалением даёт тот же результат, а недоделанную копию убираем.
            if (!QFile::copy(sourcePath, targetPath) || !QFile::remove(sourcePath)) {
                QFile::remove(targetPath);
                return failure(QStringLiteral("%1 не переместился в %2").arg(path, destination));
            }
        }
        const QString sha = fingerprint(raw);
        Result result;
        result.output = QStringLiteral("перемещено: %1 → %2 (%3 байт) — «вернуть как было» "
                                       "вернёт файл на старый путь")
                            .arg(path, destination)
                            .arg(raw.size());
        result.snapshotId = snapshotId;
        // Откат сверяет отпечаток по новому пути, а journal-ключ — старый:
        // карточка помнит undo.path, и это путь, который модель назвала как path.
        result.stampPath = key;
        result.stamp = sha;
        // Новый путь сразу в журнале чтения: правка перемещённого файла без
        // base_sha1 не должна спотыкаться о «изменился после чтения».
        result.stamps.insert(journalKey(context.root, targetPath), sha);
        result.writtenPaths.append(sourcePath);
        result.writtenPaths.append(targetPath);
        return result;
    }

    if (name == QLatin1String("read_files")) {
        // Чтение по маске: «src/**/*.h» вместо десяти read_file подряд. Строки
        // нумерованы как у read_file, но диапазон здесь не задаётся: цель —
        // быстро понять, где что лежит, а не читать файл целиком.
        const QString pattern = arguments.value(QStringLiteral("pattern")).toString();
        const int limit =
            qBound(1, arguments.value(QStringLiteral("limit")).toInt(kGlobFileLimit), 20);
        // Просим на один файл больше потолка: иначе «12 файлов» и «12 из 300»
        // выглядят для модели одинаково (у search_text для этого есть more).
        const QStringList matched = globFiles(context.root, pattern, limit + 1);
        if (matched.isEmpty()) {
            // Маска в ссылку, ведущую за пределы проекта: обход туда не пустил,
            // но ответить надо про границу, а не «ничего не нашлось».
            const QString head = globDirPart(pattern);
            if (!head.isEmpty()) {
                bool ok = false;
                resolveInProject(context.root, head, &ok);
                if (!ok)
                    return failure(QStringLiteral("путь вне проекта: %1").arg(head));
            }
            return failure(QStringLiteral("по маске %1 ничего не нашлось").arg(pattern));
        }
        const bool more = matched.size() > limit;
        const QStringList found = more ? matched.mid(0, limit) : matched;

        int perFile = arguments.value(QStringLiteral("lines")).toInt(kGlobLinesPerFile);
        perFile = qBound(5, perFile, kReadWholeFileLimit);

        QStringList chunks;
        // Отпечатки файлов обзора идут в журнал чтения: sha1 в шапке модели
        // видно, и edit_file обязан сверить с ним диск (см. Result::stamps).
        QHash<QString, QString> stamps;
        for (const QString &listed : found) {
            // Файл из маски тоже проходит сверку границы проекта: файл-ссылка
            // внутри дерева, ведущая наружу, иначе читался бы как обычный.
            bool inside = false;
            const QString filePath = resolveInProject(context.root, listed, &inside);
            if (!inside) {
                chunks.append(QStringLiteral("== %1: путь вне проекта").arg(listed));
                continue;
            }
            QFile file(filePath);
            if (!file.open(QIODevice::ReadOnly)) {
                chunks.append(QStringLiteral("== %1: не открылся").arg(filePath));
                continue;
            }
            // Отпечаток в шапке — по тем же байтам на диске, что и у read_file:
            // его модель вернёт в edit_file.base_sha1, и правка сверит его с
            // диском. Поэтому файл в пределах потолка читается целиком, а уже
            // потом режется по бюджету: sha1 по первым 12 КБ был бы
            // отпечатком другого файла и отверг бы верную правку.
            const bool hashed = file.size() <= kGlobHashLimit;
            const QByteArray raw = hashed ? file.readAll() : file.read(kToolClipLimit);
            QStringList lines = toLf(QString::fromUtf8(raw)).split(QLatin1Char('\n'));
            // Хвостовой перевод строки не считается строкой: иначе «(3 строк)»
            // у двустрочного файла, и модель ищет несуществующую строку.
            if (!lines.isEmpty() && lines.last().isEmpty())
                lines.removeLast();
            // Отпечаток считается один раз: он и в шапке, и в журнале чтения.
            const QString stamp = hashed ? fingerprint(raw) : QString();
            if (hashed)
                stamps.insert(journalKey(context.root, filePath), stamp);
            QString chunk =
                hashed ? QStringLiteral("== %1 (%2 строк, sha1=%3)")
                             .arg(filePath)
                             .arg(lines.size())
                             .arg(stamp)
                       : QStringLiteral("== %1 (%2 строк, sha1 нет: файл больше %3 КБ)")
                             .arg(filePath)
                             .arg(lines.size())
                             .arg(kGlobHashLimit / 1024);
            const int take = qMin(perFile, int(lines.size()));
            for (int i = 0; i < take; ++i) {
                QString line = lines.at(i);
                // Строка минифицированного файла бывает длиннее всего бюджета:
                // режем её сами, иначе один файл вытеснил бы остальные из обзора.
                // Граница — в байтах: у кириллицы символ дороже байта вдвое.
                if (utf8Bytes(line) > kToolClipLimit)
                    line = line.left(cutByBytes(line, kToolClipLimit)) + QStringLiteral(" …");
                chunk += QStringLiteral("\n%1|%2").arg(i + 1, 4).arg(line);
            }
            if (lines.size() > take)
                chunk += QStringLiteral("\n… дальше read_file с start_line=%1").arg(take + 1);
            chunks.append(chunk);
        }
        Result result;
        // sha1 в шапке — настоящий: его можно отдать в edit_file.base_sha1, и
        // правка сверит его с диском. Но текст обзора неполный (первые lines
        // строк), поэтому искать по нему «что заменить» нельзя — про это и
        // говорит хвост, а не про мнимый отпечаток, как раньше.
        QString tail = QStringLiteral("\n\n(sha1 в шапке годится для edit_file.base_sha1, "
                                      "но текст обзора неполный: для точечной правки — read_file "
                                      "с start_line)");
        // Об усечении по потолку модель должна знать: иначе «нет больше файлов»
        // и «обрезано по limit» для неё одно и то же.
        if (more) {
            tail.prepend(QStringLiteral("\n\n… файлов по маске больше %1: сузь маску или path")
                             .arg(limit));
        }
        result.output = clipToBytes(chunks.join(QStringLiteral("\n\n")) + tail, kToolClipLimit);
        // Журнал чтения: обзор показывает настоящие отпечатки, поэтому правка
        // без base_sha1 после обзора сверяется с ними, а не с пустым журналом
        // (раньше она молча писала поверх файла, изменённого командой).
        result.stamps = stamps;
        return result;
    }

    if (name == QLatin1String("test_command")) {
        // Только определение, без запуска: запуск — дело run_command, у него
        // свои таймауты и права. Модель получает готовую строку и может её
        // сузить (один тест, фильтр по имени): фильтр входит в саму строку,
        // поэтому полный прогон и узкий стоят одинаково.
        const QString suite = arguments.value(QStringLiteral("suite")).toString();
        const QString function = arguments.value(QStringLiteral("function")).toString();
        const QString command = testCommand(context.root, suite, function);
        if (command.isEmpty()) {
            return failure(QStringLiteral("не нашёл, как запускать тесты: нет CTest, pytest, "
                                          "npm test, cargo, go или make test — запусти "
                                          "run_command вручную"));
        }
        Result result;
        QString text = QStringLiteral("тесты проекта: %1"
                                      "\n(запуск — run_command с этой строкой)")
                           .arg(command);
        if (!suite.trimmed().isEmpty() || !function.trimmed().isEmpty()) {
            // Промах фильтра — не провал тестов, и знать об этом надо до
            // запуска: иначе «код 8, ничего не запускалось» читается как
            // красный прогон, и модель ищет поломку в коде.
            text += QStringLiteral("\n(фильтр ничего не нашёл — это промах имени, а не тестов: "
                                   "ctest даёт код 8 «No tests were found», pytest — код 5; "
                                   "сверь имя через -N или --collect-only)");
            // make test фильтра по имени не принимает: команда та же, что без
            // него, и молчать об этом нельзя — модель решит, что сузила.
            if (command == testCommand(context.root))
                text += QStringLiteral("\n(этот запускающий фильтр по имени не принимает: "
                                       "сузь вручную или правь цель)");
        }
        result.output = text;
        return result;
    }

    if (name == QLatin1String("git_diff")) {
        // Здесь только страховка: git_diff уходит своим путём ещё в runNextCall
        // (он выполняется как команда, с её таймаутом и обрезкой вывода).
        return failure(QStringLiteral("git_diff запускается отдельным путём (см. runNextCall)"));
    }

    if (name == QLatin1String("run_command")) {
        // Здесь только страховка: run_command уходит своим путём ещё в runNextCall.
        return failure(QStringLiteral("run_command запускается отдельным путём (см. runNextCall)"));
    }

    return failure(QStringLiteral("неизвестный инструмент: %1").arg(name));
}

} // namespace FileTools
