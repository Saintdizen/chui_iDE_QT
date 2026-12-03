#include "ai/FileTools.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonValue>
#include <QStringList>

namespace FileTools {
namespace {

// Сколько текста уходит модели, а не в карточку: мегабайтный лог не должен
// превратить шаг агента в дорогой запрос.
QString clip(const QString &text, int limit)
{
    return text.size() > limit ? text.left(limit) + QStringLiteral("\n… ответ обрезан") : text;
}

// Отпечаток содержимого файла ровно в том виде, в каком он лежит на диске.
// read_file отдаёт его модели, edit_file сверяет: правка поверх устаревшего
// чтения молча затирала чужие изменения (см. TASKS.md).
QString fingerprint(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

// Текст файла в том виде, в каком его видит модель: CRLF и одиночный CR — как \n
// (эквивалент QIODevice::Text, но байты для отпечатка читаются без флагов).
QString toLf(const QString &text)
{
    QString normalized = text;
    normalized.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return normalized;
}

bool isNoisyDir(const QString &dirPath)
{
    static const QStringList skip{QStringLiteral("/.git"), QStringLiteral("/build"),
                                  QStringLiteral("/.cache")};
    for (const QString &part : skip) {
        if (dirPath.contains(part))
            return true;
    }
    return false;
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
    static const QStringList words{QStringLiteral("if "),      QStringLiteral("if("),
                                   QStringLiteral("for "),     QStringLiteral("for("),
                                   QStringLiteral("while "),   QStringLiteral("while("),
                                   QStringLiteral("switch "),  QStringLiteral("switch("),
                                   QStringLiteral("catch "),   QStringLiteral("catch("),
                                   QStringLiteral("else"),     QStringLiteral("do "),
                                   QStringLiteral("return "),  QStringLiteral("case "),
                                   QStringLiteral("throw "),   QStringLiteral("new "),
                                   QStringLiteral("delete "),  QStringLiteral("emit "),
                                   QStringLiteral("using namespace")};
    return startsWithOneOf(trimmed, words);
}

// Строка-сигнатура для скелета. Язык берётся по расширению: полноценный
// разбор требует tree-sitter (см. TASKS.md), а эвристики хватает, чтобы агент
// увидел структуру файла и прочитал только нужный диапазон.
bool isSkeletonLine(const QString &ext, const QString &line)
{
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith(QLatin1String("//"))
        || trimmed.startsWith(QLatin1String("*")) || trimmed.startsWith(QLatin1String("/*")))
        return false;

    const int indent = indentWidth(line);

    if (ext == QLatin1String("md") || ext == QLatin1String("markdown"))
        return trimmed.startsWith(QLatin1Char('#'));

    if (ext == QLatin1String("py"))
        return trimmed.startsWith(QLatin1String("def "))
               || trimmed.startsWith(QLatin1String("class "))
               || trimmed.startsWith(QLatin1String("async def "));

    if (ext == QLatin1String("qml")) {
        if (startsWithOneOf(trimmed, QStringList{QStringLiteral("property "),
                                                QStringLiteral("readonly "),
                                                QStringLiteral("function "),
                                                QStringLiteral("signal "),
                                                QStringLiteral("pragma "),
                                                QStringLiteral("enum ")}))
            return true;
        // Открытие компонента: `Item {`, `Rectangle {` — но не обработчик на глубине.
        return indent <= 8 && trimmed.endsWith(QLatin1Char('{')) && trimmed.at(0).isUpper();
    }

    if (ext == QLatin1String("js") || ext == QLatin1String("mjs") || ext == QLatin1String("ts")) {
        const bool declaration = indent <= 4
                                 && startsWithOneOf(trimmed, QStringList{
                                                                QStringLiteral("function "),
                                                                QStringLiteral("class "),
                                                                QStringLiteral("export "),
                                                                QStringLiteral("async function ")});
        return declaration || trimmed.contains(QLatin1String("=>"));
    }

    // C/C++ и заголовки: объявления типов, функций и свойств. В заголовке
    // члены класса живут на отступе 4, в .cpp тела функций начинаются сразу
    // с 4 — поэтому там смотрим только нулевой отступ, иначе в скелет полезут
    // локальные переменные вроде `QFile file(path);`.
    const bool header = ext == QLatin1String("h") || ext == QLatin1String("hpp")
                        || ext == QLatin1String("hxx") || ext == QLatin1String("hh");
    const int declarationIndent = header ? 4 : 0;
    if (isControlFlow(trimmed) || trimmed.startsWith(QLatin1Char('}'))
        || trimmed.startsWith(QLatin1Char('#'))
        || trimmed.startsWith(QLatin1String("template")))
        return false;
    if (startsWithOneOf(trimmed, QStringList{QStringLiteral("class "),
                                             QStringLiteral("struct "),
                                             QStringLiteral("enum "),
                                             QStringLiteral("union "),
                                             QStringLiteral("namespace "),
                                             QStringLiteral("typedef "),
                                             QStringLiteral("using "),
                                             QStringLiteral("Q_"),
                                             QStringLiteral("virtual "),
                                             QStringLiteral("explicit ")}))
        return true;
    // `void f(int x) {` / `void f(int x);` — только на «верхних» отступах,
    // иначе в скелет попадут вызовы из тел функций.
    // `void f(int x)` без фигурной скобки на той же строке — тоже объявление:
    // стиль проекта переносит `{` на следующую строку.
    const int paren = trimmed.indexOf(QLatin1Char('('));
    const bool hasReturnType = paren > 0 && trimmed.left(paren).contains(QLatin1Char(' '));
    return indent <= declarationIndent && hasReturnType
           && (trimmed.endsWith(QLatin1Char('{')) || trimmed.endsWith(QLatin1Char(';'))
               || trimmed.endsWith(QLatin1Char(')')));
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

QString lineCount(const QString &text)
{
    return QString::number(text.count(QLatin1Char('\n')) + 1);
}

Result failure(const QString &output)
{
    Result result;
    result.output = output;
    result.ok = false;
    return result;
}

} // namespace

QString resolveInProject(const QString &root, const QString &path, bool *ok)
{
    const QString cleanRoot = QDir(root).absolutePath();
    QString relative = path.trimmed();
    if (relative.startsWith(QLatin1Char('/')))
        relative = QDir(cleanRoot).relativeFilePath(relative);
    const QString absolute = QDir::cleanPath(QDir(cleanRoot).absoluteFilePath(relative));
    const bool inside = absolute == cleanRoot || absolute.startsWith(cleanRoot + QLatin1Char('/'));
    if (ok)
        *ok = inside;
    return inside ? absolute : QString();
}

bool looksLikeError(const QString &output)
{
    static const QStringList prefixes{
        QStringLiteral("инструменты недоступны"), QStringLiteral("путь вне проекта"),
        QStringLiteral("нет такого"),             QStringLiteral("не открылся"),
        QStringLiteral("не найдено"),             QStringLiteral("неизвестный инструмент"),
        QStringLiteral("фрагмент встречается"),
        QStringLiteral("запись запрещена"),       QStringLiteral("не создался каталог"),
        QStringLiteral("не записался"),           QStringLiteral("запись "),
        QStringLiteral("пустой "),                QStringLiteral("пустая команда"),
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
    static const QStringList known{QStringLiteral("h"),    QStringLiteral("hpp"),
                                   QStringLiteral("hxx"),  QStringLiteral("hh"),
                                   QStringLiteral("c"),    QStringLiteral("cc"),
                                   QStringLiteral("cpp"),  QStringLiteral("cxx"),
                                   QStringLiteral("mm"),   QStringLiteral("qml"),
                                   QStringLiteral("py"),   QStringLiteral("js"),
                                   QStringLiteral("mjs"),  QStringLiteral("ts"),
                                   QStringLiteral("md"),   QStringLiteral("markdown")};
    const QString ext = QFileInfo(path).suffix().toLower();
    const QStringList lines = text.split(QLatin1Char('\n'));
    if (!known.contains(ext)) {
        return QStringLiteral("%1 — скелет не поддерживается для .%2 (%3 строк): "
                              "читай read_file по диапазону или ищи search_text")
            .arg(path, ext.isEmpty() ? QStringLiteral("txt") : ext)
            .arg(lines.size());
    }

    QStringList found;
    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines.at(i);
        if (!isSkeletonLine(ext, line))
            continue;
        if (found.size() >= kSkeletonMaxLines) {
            found.append(QStringLiteral("… скелет обрезан: первые %1 сигнатур")
                             .arg(kSkeletonMaxLines));
            break;
        }
        found.append(QStringLiteral("%1|%2")
                         .arg(i + 1, 5)
                         .arg(line.trimmed().left(kSkeletonLineLimit)));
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
        result.output = lines.isEmpty() ? QStringLiteral("каталог пуст")
                                        : lines.join(QLatin1Char('\n'));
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
        if (!hasRange && all.size() > kReadWholeFileLimit) {
            return failure(QStringLiteral("файл %1 — %2 строк: укажи start_line/end_line "
                                          "(или сначала file_skeleton)")
                               .arg(path)
                               .arg(all.size()));
        }
        int first = arguments.value(QStringLiteral("start_line")).toInt(1);
        int last = arguments.value(QStringLiteral("end_line")).toInt(0);
        first = qBound(1, first, qMax(1, all.size()));
        if (last <= 0 || last > all.size())
            last = all.size();
        if (first > last)
            return failure(QStringLiteral("пустой диапазон строк: %1-%2").arg(first).arg(last));
        last = qMin(last, first + kReadRangeLimit - 1);
        QStringList numbered;
        for (int i = first; i <= last; ++i)
            numbered.append(QStringLiteral("%1|%2").arg(i, 5).arg(all.at(i - 1)));
        // Отпечаток в шапке: его же модель вернёт в edit_file.base_sha1, иначе
        // правка поверх устаревшего чтения затрёт чужие изменения.
        const QString head = QStringLiteral("%1 (строки %2-%3 из %4, sha1=%5)")
                                 .arg(path)
                                 .arg(first)
                                 .arg(last)
                                 .arg(all.size())
                                 .arg(stamp);
        Result result;
        result.output = clip(head + QLatin1Char('\n') + numbered.join(QLatin1Char('\n')),
                             kToolClipLimit);
        return result;
    }

    if (name == QLatin1String("file_skeleton")) {
        const QString filePath = resolveInProject(context.root, path, &inside);
        if (!inside)
            return failure(QStringLiteral("путь вне проекта: %1").arg(path));
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
            return failure(QStringLiteral("не открылся %1: %2").arg(path, file.errorString()));
        Result result;
        result.output = skeleton(path, QString::fromUtf8(file.readAll()));
        return result;
    }

    if (name == QLatin1String("search_text")) {
        const QString query = arguments.value(QStringLiteral("query")).toString();
        if (query.isEmpty())
            return failure(QStringLiteral("пустой запрос"));
        const QString dirPath = resolveInProject(context.root, path, &inside);
        if (!inside)
            return failure(QStringLiteral("путь вне проекта: %1").arg(path));
        static const QStringList filters{QStringLiteral("*.cpp"),  QStringLiteral("*.h"),
                                         QStringLiteral("*.c"),    QStringLiteral("*.qml"),
                                         QStringLiteral("*.md"),   QStringLiteral("*.txt"),
                                         QStringLiteral("*.json"), QStringLiteral("*.ini"),
                                         QStringLiteral("*.sh")};
        const QDir base(dirPath);
        QStringList hits;
        int scanned = 0;
        QDirIterator it(dirPath, filters, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext() && hits.size() < 60 && scanned < 3000) {
            const QString filePath = it.next();
            if (isNoisyDir(filePath))
                continue;
            QFile file(filePath);
            if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
                continue;
            ++scanned;
            const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
            for (int i = 0; i < lines.size() && hits.size() < 60; ++i) {
                if (!lines.at(i).contains(query, Qt::CaseInsensitive))
                    continue;
                hits.append(QStringLiteral("%1:%2: %3")
                                .arg(base.relativeFilePath(filePath))
                                .arg(i + 1)
                                .arg(lines.at(i).trimmed().left(160)));
            }
        }
        Result result;
        result.output = hits.isEmpty() ? QStringLiteral("не найдено: %1").arg(query)
                                       : clip(hits.join(QLatin1Char('\n')), kToolClipLimit);
        return result;
    }

    if (name == QLatin1String("edit_file")) {
        if (context.access != QLatin1String("full")) {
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
        const FileText original = decode(raw);
        file.close();
        QString updated = original.text;

        // Пакет правок: [{find, replace, all}]. Нужен, потому что серия из
        // десяти замен по одному вызову — десять шагов агента.
        const QJsonArray edits = arguments.value(QStringLiteral("edits")).toArray();
        int applied = 0;
        if (!edits.isEmpty()) {
            for (int i = 0; i < edits.size(); ++i) {
                const QJsonObject edit = edits.at(i).toObject();
                QString find = edit.value(QStringLiteral("find")).toString();
                QString replace = edit.value(QStringLiteral("replace")).toString();
                normalizeEol(&find);
                normalizeEol(&replace);
                const QString error = applyEdit(&updated, find, replace,
                                                edit.value(QStringLiteral("all")).toBool(false));
                if (!error.isEmpty()) {
                    // Ничего не пишем: половина пакета — это худший вид правки.
                    return failure(QStringLiteral("правка %1 из %2 не применена: %3; "
                                                  "файл не изменён")
                                       .arg(i + 1)
                                       .arg(edits.size())
                                       .arg(error));
                }
                ++applied;
            }
        } else {
            QString find = arguments.value(QStringLiteral("find")).toString();
            QString replace = arguments.value(QStringLiteral("replace")).toString();
            normalizeEol(&find);
            normalizeEol(&replace);
            const QString error = applyEdit(&updated, find, replace,
                                            arguments.value(QStringLiteral("all")).toBool(false));
            if (!error.isEmpty())
                return failure(QStringLiteral("%1: %2").arg(error, path));
            applied = 1;
        }

        const QByteArray bytes = encode(updated, original.bom, original.crlf);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return failure(QStringLiteral("не записался %1: %2").arg(path, file.errorString()));
        if (file.write(bytes) != bytes.size())
            return failure(QStringLiteral("запись %1 прервалась").arg(path));
        Result result;
        result.output = QStringLiteral("правка %1: правок %2, строк %3 → %4")
                            .arg(path)
                            .arg(applied)
                            .arg(lineCount(original.text), lineCount(updated));
        return result;
    }

    if (name == QLatin1String("write_file")) {
        if (context.access != QLatin1String("full")) {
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
                return failure(QStringLiteral("не открылся %1: %2")
                                   .arg(path, existing.errorString()));
            } else {
                raw = existing.readAll();
            }
        }
        const QString base = arguments.value(QStringLiteral("base_sha1")).toString().trimmed();
        const bool overwrite = arguments.value(QStringLiteral("overwrite")).toBool(false);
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
        QFile file(filePath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return failure(QStringLiteral("не записался %1: %2").arg(path, file.errorString()));
        if (file.write(content) != content.size())
            return failure(QStringLiteral("запись %1 прервалась").arg(path));
        Result result;
        result.output = QStringLiteral("записано: %1 (%2 байт, %3)")
                            .arg(path)
                            .arg(content.size())
                            .arg(exists ? QStringLiteral("перезапись") : QStringLiteral("новый файл"));
        return result;
    }

    if (name == QLatin1String("run_command")) {
        // Здесь только страховка: run_command уходит своим путём ещё в runNextCall.
        return failure(QStringLiteral("run_command запускается отдельным путём (см. runNextCall)"));
    }

    return failure(QStringLiteral("неизвестный инструмент: %1").arg(name));
}

} // namespace FileTools
