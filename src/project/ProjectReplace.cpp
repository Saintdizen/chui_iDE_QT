#include "project/ProjectReplace.h"

#include "ai/FileHistory.h"
#include "project/ProjectPath.h"

#include <QDir>
#include <QRegularExpression>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSet>
#include <QStringConverter>
#include <QStringDecoder>
#include <QStringEncoder>

namespace {

// Тот же потолок, что у контекста агента: файл больше 2 МБ — это данные,
// а не код, и переписывать его целиком ради одной строки незачем.
constexpr qsizetype kMaxFileSize = 2 * 1024 * 1024;
// Сколько символов строки показывает превью в панели.
constexpr int kPreviewLimit = 160;
// BOM UTF-8 — три байта. QStringDecoder его съедает (или оставляет как U+FEFF,
// зависит от флагов), поэтому отделяем сами: иначе после записи он бы удвоился
// или пропал, а это правка, которой никто не просил.
constexpr char kUtf8Bom[] = "\xEF\xBB\xBF";

// Отпечаток содержимого файла ровно в том виде, в каком он лежит на диске:
// по нему откат отличает свой результат от чужой правки, сделанной позже.
// Реализация одна — в истории правок: тем же отпечатком подписан снимок
// файла перед правкой агента.
using FileHistory::fingerprint;

// Файлы, которые трогать нельзя (открыты с несохранёнными правками), — в
// каноническом виде. protectedPaths приходят из другого компонента обычными
// строками, а сравнивать их надо с каноническим путём файла: вкладка,
// открытая по канону, иначе не защитила бы тот же файл, найденный через
// ссылку внутри дерева.
QSet<QString> canonicalSet(const QStringList &paths)
{
    QSet<QString> set;
    for (const QString &path : paths)
        set.insert(ProjectPath::canonical(path));
    return set;
}

bool isWordChar(QChar character)
{
    // Подчёркивание — часть имени, а не граница: find_all → get_all не должен
    // склеиваться с find_all_x. Буквы — любые, Unicode: слово здесь ищется в
    // тексте, а не в коде, и «кот» не должен находиться внутри «котик». Поэтому
    // это не WordChars::isWordChar: там граница — только [A-Za-z0-9_] (ею режут
    // префикс автодополнения и слово под кареткой в редакторе).
    return character.isLetterOrNumber() || character == QLatin1Char('_');
}

// Начала совпадений в тексте: ищем без учёта регистра средствами QString
// (кириллица в байтах не сравнивается — toLower у QByteArray трогает только
// ASCII), «целое слово» проверяется по соседним символам.
QVector<int> matchStarts(const QString &text, const QString &needle,
                         const ProjectReplace::Options &options)
{
    QVector<int> starts;
    if (needle.isEmpty() || text.isEmpty())
        return starts;

    const Qt::CaseSensitivity cs =
        options.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    int from = 0;
    while (from <= text.size() - needle.size()) {
        const int at = text.indexOf(needle, from, cs);
        if (at < 0)
            break;
        const int end = at + needle.size();
        const bool leftOk = !options.wholeWord || at == 0 || !isWordChar(text.at(at - 1));
        const bool rightOk = !options.wholeWord || end >= text.size()
                             || !isWordChar(text.at(end));
        if (leftOk && rightOk) {
            starts.append(at);
            from = end; // следующее совпадение — после заменённого куска
        } else {
            from = at + 1;
        }
    }
    return starts;
}

// Одно совпадение: где оно в тексте и чем его заменить. У литерала длина —
// длина needle, у регулярки — длина совпавшего куска, а текст замены уже
// с подставленными захватами.
struct Hit
{
    int start = 0;
    int length = 0;
    QString text;
};

// Скомпилированный шаблон — один на весь запрос: plan(), preview() и apply()
// пользуются одним и тем же, а сборка QRegularExpression из строки недаром.
// Тумблеры те же, что у литерала: «целое слово» оборачивает весь шаблон.
struct Pattern
{
    QRegularExpression regex;
    bool valid = true;
};

Pattern compilePattern(const QString &needle, const ProjectReplace::Options &options)
{
    Pattern out;
    if (!options.regex)
        return out;
    const QString source = options.wholeWord ? QStringLiteral("\\b(?:%1)\\b").arg(needle) : needle;
    out.regex = QRegularExpression(source, options.caseSensitive
                                               ? QRegularExpression::NoPatternOption
                                               : QRegularExpression::CaseInsensitiveOption);
    out.valid = out.regex.isValid();
    return out;
}

// Подстановка захватов в текст замены: \1…\9 — группы, \\ — буквальный слэш.
// Незнакомый слэш остаётся как написан: «\d» в замене — текст, а не группа.
QString expandReplacement(const QString &pattern, const QRegularExpressionMatch &match)
{
    QString out;
    out.reserve(pattern.size());
    for (int i = 0; i < pattern.size(); ++i) {
        const QChar ch = pattern.at(i);
        if (ch != QLatin1Char('\\') || i + 1 >= pattern.size()) {
            out += ch;
            continue;
        }
        const QChar next = pattern.at(i + 1);
        if (next.isDigit() && next.digitValue() <= match.lastCapturedIndex()) {
            out += match.captured(next.digitValue());
            ++i;
        } else if (next == QLatin1Char('\\')) {
            out += QLatin1Char('\\');
            ++i;
        } else {
            out += ch;
        }
    }
    return out;
}

// Совпадения в тексте — литералом или регуляркой, сразу с текстом замены.
// Дальше plan/apply не знают, чем искали: работают с Hit.
QVector<Hit> findHits(const QString &text, const QString &needle, const QString &replacement,
                      const ProjectReplace::Options &options, const Pattern &pattern)
{
    QVector<Hit> hits;
    if (needle.isEmpty() || text.isEmpty())
        return hits;

    if (options.regex) {
        if (!pattern.valid)
            return hits; // битый шаблон: панель скажет причину, здесь — ни одного совпадения
        auto matches = pattern.regex.globalMatch(text);
        while (matches.hasNext()) {
            const QRegularExpressionMatch match = matches.next();
            if (match.capturedLength() == 0)
                continue; // пустое совпадение заменять нечем
            hits.append(Hit{int(match.capturedStart()), int(match.capturedLength()),
                            expandReplacement(replacement, match)});
        }
        return hits;
    }

    const QVector<int> starts = matchStarts(text, needle, options);
    for (int start : starts)
        hits.append(Hit{start, int(needle.size()), replacement});
    return hits;
}

QString applyHits(const QString &text, const QVector<Hit> &hits)
{
    if (hits.isEmpty())
        return text;

    QString out;
    out.reserve(text.size() + hits.size() * 16);
    int copied = 0;
    for (const Hit &hit : hits) {
        if (hit.start < copied)
            continue; // пересекающиеся совпадения не дублируем
        out += text.mid(copied, hit.start - copied);
        out += hit.text;
        copied = hit.start + hit.length;
    }
    out += text.mid(copied);
    return out;
}

QString preview(const QString &line)
{
    QString text = line.trimmed();
    if (text.size() > kPreviewLimit)
        text = text.left(kPreviewLimit) + QStringLiteral("…");
    return text;
}

// Чтение файла как текста UTF-8. false — файл не тронут, причина в why.
// bom показывает, начинался ли файл с BOM: при записи его надо вернуть.
// raw (если передан) — байты как на диске, ДО снятия BOM: только так откат
// вернёт файл байт в байт.
bool readText(const QString &path, QString *text, bool *bom, QString *why,
              QByteArray *raw = nullptr)
{
    *bom = false;
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        *why = QStringLiteral("не файл");
        return false;
    }
    if (info.size() > kMaxFileSize) {
        *why = QStringLiteral("больше %1 КБ").arg(kMaxFileSize / 1024);
        return false;
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *why = QStringLiteral("не читается");
        return false;
    }
    QByteArray bytes = file.readAll();
    if (raw)
        *raw = bytes;

    // NUL в тексте — почти наверняка двоичный файл: декодер пропустил бы его
    // молча, а замена испортила бы данные.
    if (bytes.contains('\0')) {
        *why = QStringLiteral("двоичный файл");
        return false;
    }

    if (bytes.startsWith(QByteArray(kUtf8Bom))) {
        *bom = true;
        bytes.remove(0, 3);
    }

    QStringDecoder decoder(QStringConverter::Utf8);
    const QString decoded = decoder.decode(bytes);
    // Проверка — обратным перекодированием, а не одним hasError(): декодер по
    // умолчанию молча заменяет битые последовательности на U+FFFD, и hasError
    // у отдельных версий Qt при этом остаётся false. Валидный UTF-8 всегда
    // возвращает те же байты, битый — нет.
    QStringEncoder encoder(QStringConverter::Utf8);
    if (decoder.hasError() || encoder.encode(decoded) != bytes) {
        // Перекодировать чужую кодировку в UTF-8 — значит испортить файл:
        // такой файл остаётся как был, а человек видит причину.
        *why = QStringLiteral("не UTF-8");
        return false;
    }
    *text = decoded;
    return true;
}

// Байты, которые уйдут на диск: BOM возвращается, если он был, а переводы
// строк не трогаются — text пришёл из файла уже как есть.
QByteArray encodeText(const QString &text, bool bom)
{
    QByteArray bytes;
    if (bom)
        bytes.append(QByteArray(kUtf8Bom));
    bytes.append(text.toUtf8());
    return bytes;
}

// Атомарная запись (QSaveFile): при сбое на диске останется старый файл,
// а не половина нового. Права существующего файла QSaveFile сохраняет сам.
bool writeText(const QString &path, const QString &text, bool bom, QString *why)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        *why = QStringLiteral("не записывается");
        return false;
    }
    const QByteArray payload = encodeText(text, bom);
    if (file.write(payload) != payload.size() || !file.commit()) {
        *why = QStringLiteral("ошибка записи");
        return false;
    }
    return true;
}

} // namespace

namespace ProjectReplace {

int countMatches(const QString &text, const QString &needle, const Options &options)
{
    return int(findHits(text, needle, QString(), options, compilePattern(needle, options)).size());
}

Plan plan(const QString &root, const QStringList &paths, const QString &needle,
          const QString &replacement, const Options &options, const QStringList &protectedPaths)
{
    Plan result;
    result.needle = needle;
    result.replacement = replacement;
    result.options = options;
    if (needle.isEmpty() || paths.isEmpty())
        return result;
    // Шаблон собирается один раз на весь план: у preview() и plan() он один.
    const Pattern pattern = compilePattern(needle, options);
    QString base = root;
    // Корень «/» не срезаем целиком: пустая строка выключила бы проверку
    // «внутри проекта» ниже, и замена по панели пошла бы куда угодно.
    while (base.size() > 1 && base.endsWith(QLatin1Char('/')))
        base.chop(1);

    // Корень канонизируется один раз: проверка «внутри проекта» идёт по
    // развёрнутым ссылкам — симлинк `link -> /etc`, лежащий в дереве, иначе
    // выглядел бы обычным подкаталогом, и замена по панели ушла бы наружу.
    const QString canonicalRoot = base.isEmpty() ? QString() : ProjectPath::canonical(base);
    const QSet<QString> protectedCanonical = canonicalSet(protectedPaths);

    QStringList seen;
    for (const QString &raw : paths) {
        const QString path = QDir::cleanPath(raw);
        if (path.isEmpty() || seen.contains(path))
            continue;
        seen.append(path);

        const QString prefix = base.endsWith(QLatin1Char('/')) ? base : base + QLatin1Char('/');
        const QString shown =
            (!base.isEmpty() && path.startsWith(prefix)) ? path.mid(prefix.size()) : path;
        // Замена — только внутри корня проекта: путь из QML не доверенный
        // источник, а писать за пределы проекта панель не имеет права.
        // Сверка каноническая, но сам путь в плане остаётся тем, что пришёл:
        // по нему ведётся запись, и так его показывает панель.
        const QString canonicalFile = ProjectPath::canonical(path);
        if (!canonicalRoot.isEmpty() &&
            !ProjectPath::insideCanonical(canonicalRoot, canonicalFile)) {
            result.skipped.append(QStringLiteral("%1: вне проекта").arg(shown));
            continue;
        }
        if (protectedCanonical.contains(canonicalFile)) {
            result.skipped.append(
                QStringLiteral("%1: открыт с несохранёнными правками").arg(shown));
            continue;
        }

        QString text;
        QString why;
        bool bom = false;
        if (!readText(path, &text, &bom, &why)) {
            result.skipped.append(QStringLiteral("%1: %2").arg(shown, why));
            continue;
        }

        const QVector<Hit> hits = findHits(text, needle, replacement, options, pattern);
        if (hits.isEmpty())
            continue; // совпадений уже нет: заменять нечего, это не пропуск

        FileChange change;
        change.path = path;
        change.file = shown;
        change.count = int(hits.size());

        // Превью — строка первой замены. Соседние замены в той же строке
        // показываем тоже: «до → после» должно читаться как настоящий диф.
        const int first = hits.first().start;
        change.line = int(text.left(first).count(QLatin1Char('\n'))) + 1;
        // Совпадение с нулевой позиции: lastIndexOf с from = -1 ищет С КОНЦА
        // строки, и «строка до замены» оказалась бы пустой.
        const int lineStart = first <= 0 ? 0 : text.lastIndexOf(QLatin1Char('\n'), first - 1) + 1;
        int lineEnd = text.indexOf(QLatin1Char('\n'), first);
        if (lineEnd < 0)
            lineEnd = text.size();
        const QString line = text.mid(lineStart, lineEnd - lineStart);

        change.before = preview(line);
        // Превью считается по самой строке: у регулярки совпадение может идти
        // через перевод строки, а в панели всё равно видна строка его начала.
        change.after =
            preview(applyHits(line, findHits(line, needle, replacement, options, pattern)));

        result.total += change.count;
        result.files.append(change);
    }
    return result;
}

Report apply(const Plan &plan)
{
    Report report;
    if (plan.isEmpty() || plan.needle.isEmpty())
        return report;

    const Pattern pattern = compilePattern(plan.needle, plan.options);
    for (const FileChange &change : plan.files) {
        QString text;
        QString why;
        bool bom = false;
        QByteArray raw;
        if (!readText(change.path, &text, &bom, &why, &raw)) {
            report.failed.append(QStringLiteral("%1: %2").arg(change.file, why));
            continue;
        }

        // Текст перечитывается заново: между показом плана и подтверждением
        // файл мог измениться (правка в редакторе, git checkout, сборка).
        const QVector<Hit> hits =
            findHits(text, plan.needle, plan.replacement, plan.options, pattern);
        if (hits.isEmpty()) {
            report.failed.append(
                QStringLiteral("%1: совпадений больше нет").arg(change.file));
            continue;
        }

        const QString updated = applyHits(text, hits);
        if (!writeText(change.path, updated, bom, &why)) {
            report.failed.append(QStringLiteral("%1: %2").arg(change.file, why));
            continue;
        }

        report.files += 1;
        report.replaced += int(hits.size());
        report.written.append(change.path);

        // Снимок «что было» — единственная возможность откатить замену:
        // undo-стека у приложения нет, а Ctrl+Z в редакторе снимает историю
        // самой вкладки, а не файлов, которые в ней не были открыты.
        Snapshot snapshot;
        snapshot.path = change.path;
        snapshot.file = change.file;
        snapshot.before = raw;
        snapshot.after = fingerprint(encodeText(updated, bom));
        report.snapshots.append(snapshot);
    }
    return report;
}

UndoReport undo(const QVector<Snapshot> &snapshots, const QStringList &protectedPaths)
{
    UndoReport report;
    // Сверка та же, что у plan: снимок мог быть записан по пути через ссылку,
    // а вкладка открыта по каноническому — это один и тот же файл.
    const QSet<QString> protectedCanonical = canonicalSet(protectedPaths);
    for (const Snapshot &snapshot : snapshots) {
        if (protectedCanonical.contains(ProjectPath::canonical(snapshot.path))) {
            report.skipped.append(
                QStringLiteral("%1: открыт с несохранёнными правками").arg(snapshot.file));
            continue;
        }

        QFile file(snapshot.path);
        if (!file.open(QIODevice::ReadOnly)) {
            report.skipped.append(QStringLiteral("%1: не читается").arg(snapshot.file));
            continue;
        }
        const QByteArray current = file.readAll();
        file.close();

        // Файл после замены правили (сохранили в редакторе, переключили ветку,
        // собрали) — откат затёр бы эту правку, поэтому такой файл остаётся как есть.
        if (fingerprint(current) != snapshot.after) {
            report.skipped.append(
                QStringLiteral("%1: изменился после замены").arg(snapshot.file));
            continue;
        }

        QSaveFile out(snapshot.path);
        if (!out.open(QIODevice::WriteOnly) || out.write(snapshot.before) != snapshot.before.size()
            || !out.commit()) {
            report.skipped.append(QStringLiteral("%1: не записался").arg(snapshot.file));
            continue;
        }
        report.files += 1;
        // Абсолютный путь: по нему контроллер перечитывает открытые вкладки.
        report.restored.append(snapshot.path);
    }
    return report;
}

} // namespace ProjectReplace
