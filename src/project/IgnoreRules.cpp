#include "project/IgnoreRules.h"

#include "project/ProjectPath.h"

#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFile>

namespace {

// Потолок обхода при сборке правил: .gitignore в каждом каталоге огромного
// дерева читать незачем, а обход идёт по всем каталогам проекта. Упёрлись —
// говорим в лог: остальные каталоги живут по жёсткому списку, как раньше.
constexpr int kMaxDirs = 20000;

// Шаблон gitignore → источник регулярного выражения (без ^ и $). Слэш в
// шаблоне разделяет части пути, поэтому «*» и «?» его не пересекают: иначе
// «doc/*.md» съел бы «doc/a/b.md».
QString globToRegex(const QString &glob)
{
    QString out;
    out.reserve(glob.size() * 2);
    const int n = glob.size();
    int i = 0;
    while (i < n) {
        const QChar c = glob.at(i);
        if (c == QLatin1Char('*')) {
            if (i + 1 < n && glob.at(i + 1) == QLatin1Char('*')) {
                if (i + 2 < n && glob.at(i + 2) == QLatin1Char('/')) {
                    // «**/» в начале или в середине — любая глубина, может и ноль.
                    out += QStringLiteral("(?:.*/)?");
                    i += 3;
                    continue;
                }
                if (out.endsWith(QLatin1Char('/'))) {
                    // «a/**» — всё внутри каталога на любой глубине.
                    out.chop(1);
                    out += QStringLiteral("/.*");
                    i += 2;
                    continue;
                }
                out += QStringLiteral(".*");
                i += 2;
                continue;
            }
            out += QStringLiteral("[^/]*");
            ++i;
            continue;
        }
        if (c == QLatin1Char('?')) {
            out += QStringLiteral("[^/]");
            ++i;
            continue;
        }
        if (c == QLatin1Char('[')) {
            const int end = glob.indexOf(QLatin1Char(']'), i + 1);
            if (end < 0) {
                // Незакрытая скобка — обычный символ, а не битое выражение.
                out += QStringLiteral("\\[");
                ++i;
                continue;
            }
            QString cls = glob.mid(i, end - i + 1);
            // В gitignore отрицание в классе — «!», в регулярке — «^».
            if (cls.startsWith(QLatin1String("[!")))
                cls = QStringLiteral("[^") + cls.mid(2);
            out += cls;
            i = end + 1;
            continue;
        }
        out += QRegularExpression::escape(QString(c));
        ++i;
    }
    return out;
}

} // namespace

bool IgnoreRules::parseLine(const QString &raw, Pattern *pattern, bool *anchored, QString *mask)
{
    QString line = raw;
    if (line.isEmpty())
        return false;

    // Экранированный ведущий «#» или «!» — это имя файла, а не комментарий.
    bool escaped = false;
    if (line.startsWith(QLatin1String("\\#")) || line.startsWith(QLatin1String("\\!"))) {
        line.remove(0, 1);
        escaped = true;
    }
    if (!escaped && line.startsWith(QLatin1Char('#')))
        return false;

    // Хвостовые пробелы git обрезает, если они не экранированы слэшем.
    while (line.endsWith(QLatin1Char(' ')) && !line.endsWith(QLatin1String("\\ ")))
        line.chop(1);
    if (line.isEmpty())
        return false;

    pattern->negated = false;
    if (!escaped && line.startsWith(QLatin1Char('!'))) {
        pattern->negated = true;
        line.remove(0, 1);
    }

    // Завершающий слэш — «только каталоги».
    pattern->dirOnly = false;
    if (line.endsWith(QLatin1Char('/'))) {
        pattern->dirOnly = true;
        line.chop(1);
    }
    // Ведущий слэш — от каталога своего .gitignore (как и любой слэш внутри).
    // Он же значит «только в корне»: у git это якорь без пути, то есть файл
    // рядом с самим .gitignore, а не с таким же именем где-то ниже.
    bool leadingSlash = false;
    if (line.startsWith(QLatin1Char('/'))) {
        leadingSlash = true;
        line.remove(0, 1);
    }
    if (line.isEmpty())
        return false;

    *anchored = leadingSlash || line.contains(QLatin1Char('/'));
    if (mask)
        *mask = line;

    // Без слэша шаблон сверяется с хвостом пути: в git это «имя на любом
    // уровне». Якорь на конец, а не на всё имя, чтобы та же регулярка годилась
    // и для проверки по одному имени (ignoresName), и для полного пути.
    const QString source =
        *anchored ? QStringLiteral("^") + globToRegex(line) + QStringLiteral("$")
                  : QStringLiteral("(?:^|/)") + globToRegex(line) + QStringLiteral("$");
    pattern->regex = QRegularExpression(source);
    return pattern->regex.isValid();
}

QSharedPointer<const IgnoreRules> IgnoreRules::load(const QString &root)
{
    auto rules = QSharedPointer<IgnoreRules>::create();
    if (root.isEmpty())
        return rules;
    rules->m_root = QDir(root).absolutePath();

    // Обход — стеком, а не рекурсией: дерево бывает глубоким, а порядок здесь
    // не важен, потому что правила каталога нужны только его детям.
    QVector<QString> stack{rules->m_root};
    while (!stack.isEmpty()) {
        const QString dir = stack.takeLast();
        if (++rules->m_visited > kMaxDirs) {
            qInfo("[INFO] IGNORE truncated: dirs=%d patterns=%d", rules->m_visited,
                  rules->m_patterns);
            break;
        }

        // Правила каталога — первым делом: ими же отсеиваются его подкаталоги.
        QFile file(QDir(dir).filePath(QStringLiteral(".gitignore")));
        if (file.open(QIODevice::ReadOnly)) {
            QVector<Pattern> patterns;
            const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
            for (const QString &line : lines) {
                Pattern pattern;
                bool anchored = false;
                QString mask;
                if (!parseLine(line, &pattern, &anchored, &mask))
                    continue;
                patterns.append(pattern);
                ++rules->m_patterns;
                // Проводник знает только имя строки — шаблоны без слэша идут и
                // туда: их регулярка «(?:^|/)маска$» годится и для одного имени.
                if (!anchored) {
                    QVector<QRegularExpression> &target =
                        pattern.negated ? rules->m_nameExceptions : rules->m_namePatterns;
                    target.append(pattern.regex);
                }
                // Отсечка по имени для проводника (mayIgnoreName): последняя
                // часть маски, в том числе у масок со слэшем — «src/build»
                // ловит строку с именем build. Отрицания сюда не идут: они
                // только возвращают строку.
                if (!pattern.negated) {
                    const int cut = mask.lastIndexOf(QLatin1Char('/'));
                    const QString tail = cut < 0 ? mask : mask.mid(cut + 1);
                    if (!tail.isEmpty()) {
                        const QRegularExpression tailRegex(globToRegex(tail) + QStringLiteral("$"));
                        if (tailRegex.isValid())
                            rules->m_tailPatterns.append(tailRegex);
                    }
                }
            }
            if (!patterns.isEmpty())
                rules->m_dirs.insert(dir, patterns);
        }

        QDirIterator it(dir, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
        while (it.hasNext()) {
            const QString sub = it.next();
            // Жёсткий список — запасной путь: .git, build, node_modules и
            // прочее в правила не попадают, но обходить их незачем.
            if (ProjectPath::isNoisy(sub))
                continue;
            if (rules->ignores(sub, true))
                continue;
            stack.append(sub);
        }
    }

    if (!rules->m_dirs.isEmpty()) {
        qInfo("[INFO] IGNORE root=%s dirs=%d patterns=%d", qUtf8Printable(rules->m_root),
              rules->m_visited, rules->m_patterns);
    }
    return rules;
}

// Скомпилированная маска живёт дольше одного вызова: поиск спрашивает её
// на каждом файле, а масок — единицы. thread_local — поиск идёт и из
// фонового потока, общий QHash без блокировки для этого не годится.
const QRegularExpression &compiledGlob(const QString &source)
{
    thread_local QHash<QString, QRegularExpression> cache;
    const auto it = cache.constFind(source);
    if (it != cache.constEnd())
        return it.value();
    // Защита от роста: масок в одном поиске — единицы, а уникальных
    // шаблонов за сеанс может накопиться сколько угодно.
    if (cache.size() >= 512)
        cache.clear();
    return *cache.insert(source, QRegularExpression(source));
}

bool IgnoreRules::globMatches(const QString &glob, const QString &path)
{
    QString pattern = glob.trimmed();
    if (pattern.isEmpty() || path.isEmpty())
        return false;
    pattern.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (pattern.startsWith(QLatin1Char('/')))
        pattern.remove(0, 1);
    if (pattern.isEmpty())
        return false;
    // Слэш в маске — путь от корня проекта; без слэша — имя на любом уровне.
    const QString source =
        pattern.contains(QLatin1Char('/'))
            ? QStringLiteral("^") + globToRegex(pattern) + QStringLiteral("$")
            : QStringLiteral("(?:^|/)") + globToRegex(pattern) + QStringLiteral("$");
    return compiledGlob(source).match(path).hasMatch();
}

bool IgnoreRules::ignores(const QString &absolutePath, bool isDir) const
{
    if (m_dirs.isEmpty() || m_root.isEmpty() || absolutePath.isEmpty())
        return false;

    QString relative = absolutePath;
    if (QDir::isAbsolutePath(relative))
        relative = QDir(m_root).relativeFilePath(relative);
    relative.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (relative.isEmpty() || relative == QLatin1String(".") ||
        relative.startsWith(QLatin1String("../")) || relative == QLatin1String(".."))
        return false;

    const QStringList parts = relative.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    const int depth = parts.size();

    // Владелец правил — каталог от корня до родителя префикса: правила
    // вложенного .gitignore главнее корневых (так же у git). Пути владельцев
    // нарастают один раз на весь путь, а не собираются в двойном цикле.
    QVector<QString> owners;
    owners.reserve(depth + 1);
    owners.append(m_root);
    for (int i = 0; i < depth; ++i)
        owners.append(owners.at(i) + QLatin1Char('/') + parts.at(i));

    // tails.at(level) — часть пути parts[level..i]: так её видят правила
    // владельца. Хвосты считаются один раз на префикс: раньше на каждую пару
    // (уровень × правило) шло выделение QStringList и join.
    QVector<QString> tails(depth);
    for (int i = 0; i < depth; ++i) {
        // Проверяем каждый префикс пути: скрытый каталог закрывает всё внутри
        // себя, и последняя часть — то, про что спросили (файл или каталог).
        const bool prefixIsDir = (i + 1 < depth) || isDir;
        QString tail = parts.at(i);
        tails[i] = tail;
        for (int level = i - 1; level >= 0; --level) {
            tail = parts.at(level) + QLatin1Char('/') + tail;
            tails[level] = tail;
        }

        bool ignored = false;
        for (int level = 0; level <= i; ++level) {
            const auto entry = m_dirs.constFind(owners.at(level));
            if (entry == m_dirs.constEnd())
                continue;
            const QString &part = tails.at(level);
            for (const Pattern &pattern : *entry) {
                if (pattern.dirOnly && !prefixIsDir)
                    continue;
                if (pattern.regex.match(part).hasMatch())
                    ignored = !pattern.negated;
            }
        }
        if (ignored)
            return true;
    }
    return false;
}

bool IgnoreRules::mayIgnoreName(const QString &name) const
{
    if (name.isEmpty())
        return false;
    for (const QRegularExpression &pattern : m_tailPatterns) {
        if (pattern.match(name).hasMatch())
            return true;
    }
    return false;
}

bool IgnoreRules::ignoresName(const QString &name) const
{
    if (name.isEmpty() || m_namePatterns.isEmpty())
        return false;
    // Отрицание проверяется первым: «!keep.me» возвращает файл, даже если
    // какая-то маска его уже накрыла.
    for (const QRegularExpression &pattern : m_nameExceptions) {
        if (pattern.match(name).hasMatch())
            return false;
    }
    for (const QRegularExpression &pattern : m_namePatterns) {
        if (pattern.match(name).hasMatch())
            return true;
    }
    return false;
}
