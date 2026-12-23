#include "ai/ApprovalRules.h"

#include "ai/AiSettings.h"
#include "ai/ToolSchema.h"
#include "app/SettingsFile.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSettings>
#include <QUrl>

namespace ApprovalRules {

namespace {

// Границы пути: «src» покрывает «src/a.cpp», но не «src2/a.cpp».
bool insideFolder(const QString &path, const QString &folder)
{
    return path == folder || path.startsWith(folder + QLatin1Char('/'));
}

// Метасимволы shell вне кавычек: цепочка команд, подстановка, перенаправление.
// Одинарные кавычки глушат всё, двойные — только пробелы и разделители;
// подстановка и обратная кавычка работают и внутри двойных.
bool hasShellMeta(const QString &command)
{
    // В cmd.exe обратная косая черта — разделитель пути, а не экранирование,
    // а %VAR% и ^ раскрываются даже внутри двойных кавычек; в PowerShell ещё
    // и !...!. На POSIX всё наоборот, поэтому правила расходятся по платформе.
#ifdef Q_OS_WIN
    constexpr bool windowsShell = true;
#else
    constexpr bool windowsShell = false;
#endif
    QChar quote;
    for (int i = 0; i < command.size(); ++i) {
        const QChar ch = command.at(i);
        const bool nextOpen = i + 1 < command.size() && command.at(i + 1) == QLatin1Char('(');
        if (!quote.isNull()) {
            if (!windowsShell && ch == QLatin1Char('\\') && quote == QLatin1Char('"')) {
                ++i;
                continue;
            }
            if (ch == quote) {
                quote = QChar();
                continue;
            }
            if (quote == QLatin1Char('"') &&
                (ch == QLatin1Char('`') || (ch == QLatin1Char('$') && nextOpen)))
                return true;
            if (windowsShell &&
                (ch == QLatin1Char('%') || ch == QLatin1Char('^') || ch == QLatin1Char('!')))
                return true;
            continue;
        }
        if (!windowsShell && ch == QLatin1Char('\\')) {
            ++i;
            continue;
        }
        if (ch == QLatin1Char('\'') || ch == QLatin1Char('"')) {
            quote = ch;
            continue;
        }
        if (ch == QLatin1Char(';') || ch == QLatin1Char('&') || ch == QLatin1Char('|') ||
            ch == QLatin1Char('<') || ch == QLatin1Char('>') || ch == QLatin1Char('\n') ||
            ch == QLatin1Char('\r') || ch == QLatin1Char('`'))
            return true;
        if (windowsShell &&
            (ch == QLatin1Char('%') || ch == QLatin1Char('^') || ch == QLatin1Char('!')))
            return true;
        if (ch == QLatin1Char('$') && nextOpen)
            return true;
    }
    return false;
}

// Путь на диске как есть: существующая часть — через реальные симлинки,
// несуществующий хвост — как написан. Пусто — раскрыть не удалось.
QString realPath(const QString &absolute)
{
    QString path = QDir::cleanPath(absolute);
    QString tail;
    while (!path.isEmpty() && !QFileInfo::exists(path) && !QFileInfo(path).isSymLink()) {
        const int slash = path.lastIndexOf(QLatin1Char('/'));
        if (slash <= 0)
            break;
        tail.prepend(QLatin1Char('/') + path.mid(slash + 1));
        path = path.left(slash);
    }
    const QString real = QFileInfo(path).canonicalFilePath();
    if (real.isEmpty())
        return QString();
    return QDir::cleanPath(real + tail);
}

QString inRoot(const QString &path, const QString &root)
{
    if (path.startsWith(QLatin1Char('/')))
        return path;
    return QDir(root).absoluteFilePath(path);
}

// Правило пути: «..» уже свёрнуты (normalizePath), а симлинк наружу из
// одобренной папки не выводит — сверяются пути на диске, не строки.
// root пуст (юнит без проекта) — сверка остаётся лексической.
bool pathCovered(const QString &path, const QString &folder, const QString &root)
{
    const QString normalizedPath = normalizePath(path);
    const QString normalizedFolder = normalizePath(folder);
    if (normalizedPath.isEmpty() || normalizedFolder.isEmpty())
        return false;
    if (!insideFolder(normalizedPath, normalizedFolder))
        return false;
    if (root.isEmpty())
        return true;
    const QString realFolder = realPath(inRoot(normalizedFolder, root));
    if (realFolder.isEmpty())
        return true;
    const QString realFile = realPath(inRoot(normalizedPath, root));
    if (realFile.isEmpty())
        return false;
    return insideFolder(realFile, realFolder);
}

} // namespace

namespace {

// Разобранная регулярка правила: совпадение спрашивается на каждом вызове
// инструмента, а правил-регулярок — единицы. thread_local — правила читаются
// и не из потока окна.
const QRegularExpression &compiledRule(const QString &pattern)
{
    thread_local QHash<QString, QRegularExpression> cache;
    const auto it = cache.constFind(pattern);
    if (it != cache.constEnd())
        return it.value();
    if (cache.size() >= 256)
        cache.clear();
    return *cache.insert(pattern, QRegularExpression(pattern));
}

} // namespace

QStringList kinds()
{
    return {QStringLiteral("exact"), QStringLiteral("prefix"), QStringLiteral("regex"),
            QStringLiteral("host"),  QStringLiteral("path"),   QStringLiteral("tool")};
}

QString kindTitle(const QString &kind)
{
    if (kind == QLatin1String("exact"))
        return QStringLiteral("точно");
    if (kind == QLatin1String("prefix"))
        return QStringLiteral("префикс");
    if (kind == QLatin1String("regex"))
        return QStringLiteral("регулярка");
    if (kind == QLatin1String("host"))
        return QStringLiteral("хост");
    if (kind == QLatin1String("path"))
        return QStringLiteral("файл или папка");
    if (kind == QLatin1String("tool"))
        return QStringLiteral("любой вызов");
    return kind;
}

QString target(const QString &tool, const QJsonObject &arguments)
{
    if (tool == QLatin1String("run_command"))
        return arguments.value(QStringLiteral("command")).toString().trimmed();
    if (tool == QLatin1String("web_fetch"))
        return arguments.value(QStringLiteral("url")).toString().trimmed();
    if (tool == QLatin1String("web_answer"))
        return arguments.value(QStringLiteral("query")).toString().trimmed();
    if (tool == QLatin1String("browser"))
        return arguments.value(QStringLiteral("action")).toString().trimmed();
    return arguments.value(QStringLiteral("path")).toString().trimmed();
}

QString hostOf(const QString &url)
{
    const QUrl parsed(url);
    if (parsed.isValid() && !parsed.host().isEmpty())
        return parsed.host();
    // Схему модель иногда опускает («example.com/page»): разбираем как адрес
    // без схемы, а не как пустоту.
    const QString bare =
        url.contains(QStringLiteral("://")) ? QString() : QStringLiteral("http://") + url;
    if (!bare.isEmpty()) {
        const QUrl fallback(bare);
        if (fallback.isValid())
            return fallback.host();
    }
    return QString();
}

QString normalizePath(const QString &path)
{
    QString value = path.trimmed();
    value.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (value.isEmpty())
        return QString();
    // «..» и «.» сворачиваются лексически: «src/../.env» — это «.env», а не
    // «внутри src» (P1.11). Симлинки — уже на диске, см. pathCovered.
    value = QDir::cleanPath(value);
    while (value.startsWith(QLatin1String("./")))
        value.remove(0, 2);
    while (value.endsWith(QLatin1Char('/')))
        value.chop(1);
    if (value == QLatin1String(".") || value.isEmpty())
        return QString();
    return value;
}

QString describe(const Rule &rule)
{
    QString label = rule.tool + QStringLiteral(" · ") + kindTitle(rule.kind);
    if (!rule.value.isEmpty())
        label += QStringLiteral(" «%1»").arg(rule.value);
    return label;
}

QString validate(const Rule &rule)
{
    if (!ToolSchema::approvalTools().contains(rule.tool))
        return QStringLiteral("инструмент «%1» не спрашивает подтверждения — правило "
                              "не с чем сверять")
            .arg(rule.tool);
    if (!kinds().contains(rule.kind))
        return QStringLiteral("неизвестный вид правила: %1").arg(rule.kind);
    if (rule.kind == QLatin1String("tool"))
        return QString();

    const QString value = rule.value.trimmed();
    if (value.isEmpty())
        return QStringLiteral("значение не может быть пустым");

    if (rule.kind == QLatin1String("regex")) {
        const QRegularExpression &re = compiledRule(value);
        if (!re.isValid())
            return QStringLiteral("регулярка не разбирается: %1").arg(re.errorString());
        return QString();
    }
    if (rule.kind == QLatin1String("host")) {
        if (value.contains(QLatin1Char('/')) || value.contains(QStringLiteral("://")))
            return QStringLiteral("укажите хост, а не адрес: example.com");
        return QString();
    }
    if (rule.kind == QLatin1String("path") && normalizePath(value).isEmpty())
        return QStringLiteral("путь пустой — для всех файлов выберите «любой вызов»");
    return QString();
}

Rule canonical(const Rule &rule)
{
    Rule result;
    result.tool = rule.tool.trimmed();
    result.kind = rule.kind.trimmed();
    result.value = rule.value.trimmed();
    if (result.kind == QLatin1String("tool"))
        result.value.clear();
    else if (result.kind == QLatin1String("path"))
        result.value = normalizePath(result.value);
    else if (result.kind == QLatin1String("host"))
        result.value = result.value.toLower();
    return result;
}

Rule fromCall(const QString &tool, const QJsonObject &arguments)
{
    Rule rule;
    rule.tool = tool;
    if (tool == QLatin1String("run_command")) {
        rule.kind = QStringLiteral("exact");
        rule.value = target(tool, arguments);
    } else if (tool == QLatin1String("web_fetch")) {
        rule.kind = QStringLiteral("host");
        rule.value = hostOf(target(tool, arguments));
    } else if (tool == QLatin1String("web_answer") || tool == QLatin1String("browser")) {
        rule.kind = QStringLiteral("tool");
    } else {
        rule.kind = QStringLiteral("path");
        rule.value = target(tool, arguments);
    }
    return canonical(rule);
}

// Сверка правила с уже посчитанной целью вызова: allows() достаёт её один
// раз на весь список правил, а не на каждое правило.
bool matchesTarget(const Rule &rule, const QString &tool, const QString &value, const QString &root)
{
    const Rule canonicalRule = canonical(rule);
    if (canonicalRule.tool != tool)
        return false;
    // Правило с опечаткой (неизвестный вид, кривая регулярка) не разрешает
    // ничего: «нет» — это вопрос, как и до правил.
    if (!validate(canonicalRule).isEmpty())
        return false;
    if (canonicalRule.kind == QLatin1String("tool"))
        return true;

    if (value.isEmpty())
        return false;
    // run_command уходит в «sh -c»: правило «ctest» одобрило бы «ctest; rm -rf»,
    // «ctest && curl …» или «ctest $(id)» — человек одобрял одну команду (P1.10).
    if (tool == QLatin1String("run_command") && hasShellMeta(value))
        return false;
    if (canonicalRule.kind == QLatin1String("exact"))
        return value == canonicalRule.value;
    if (canonicalRule.kind == QLatin1String("prefix"))
        return value == canonicalRule.value ||
               value.startsWith(canonicalRule.value + QLatin1Char(' '));
    if (canonicalRule.kind == QLatin1String("regex")) {
        const QRegularExpression &re = compiledRule(canonicalRule.value);
        const QRegularExpressionMatch match = re.match(value);
        // Регулярка — по всей строке целиком: «^ctest$» означает «только без
        // аргументов», а не «где-то есть ctest».
        return match.hasMatch() && match.capturedStart() == 0 &&
               match.capturedLength() == value.size();
    }
    if (canonicalRule.kind == QLatin1String("host"))
        return hostOf(value).compare(canonicalRule.value, Qt::CaseInsensitive) == 0;
    if (canonicalRule.kind == QLatin1String("path"))
        return pathCovered(value, canonicalRule.value, root);
    return false;
}

bool matches(const Rule &rule, const QString &tool, const QJsonObject &arguments,
             const QString &root)
{
    return matchesTarget(rule, tool, target(tool, arguments), root);
}

bool allows(const QVector<Rule> &rules, const QString &tool, const QJsonObject &arguments,
            const QString &root)
{
    if (rules.isEmpty())
        return false;
    // Цель вызова одна на весь список правил: разбор аргументов не повторяем
    // на каждом правиле.
    const QString value = target(tool, arguments);
    for (const Rule &rule : rules) {
        if (matchesTarget(rule, tool, value, root))
            return true;
    }
    return false;
}

bool same(const Rule &left, const Rule &right)
{
    const Rule a = canonical(left);
    const Rule b = canonical(right);
    return a.tool == b.tool && a.kind == b.kind && a.value == b.value;
}

QString filePath()
{
    return AiSettings::filePath();
}

QVector<Rule> loadAlways()
{
    QVector<Rule> rules;
    const QString path = filePath();
    if (!QFile::exists(path))
        return rules;

    QSettings ini(path, QSettings::IniFormat);
    ini.beginGroup(QStringLiteral("approvals"));
    const int count = ini.beginReadArray(QStringLiteral("rules"));
    for (int i = 0; i < count; ++i) {
        ini.setArrayIndex(i);
        Rule rule;
        rule.tool = ini.value(QStringLiteral("tool")).toString().trimmed();
        rule.kind = ini.value(QStringLiteral("kind")).toString().trimmed();
        rule.value = ini.value(QStringLiteral("value")).toString().trimmed();
        // Файл правили руками — негодная строка пропускается, а не ломает
        // остальные: правило с опечаткой и так не совпало бы ни с чем.
        if (!validate(rule).isEmpty())
            continue;
        rules.append(canonical(rule));
    }
    ini.endArray();
    ini.endGroup();
    return rules;
}

bool saveAlways(const QVector<Rule> &rules, QString *error)
{
    const QString path = filePath();
    if (!SettingsFile::prepareDirectory(path, error))
        return false;

    QSettings ini(path, QSettings::IniFormat);
    ini.beginGroup(QStringLiteral("approvals"));
    // Массив переписывается целиком: снятое правило не должно оставаться в
    // файле хвостом.
    ini.remove(QStringLiteral("rules"));
    if (!rules.isEmpty()) {
        ini.beginWriteArray(QStringLiteral("rules"), int(rules.size()));
        for (int i = 0; i < rules.size(); ++i) {
            const Rule rule = canonical(rules.at(i));
            ini.setArrayIndex(i);
            ini.setValue(QStringLiteral("tool"), rule.tool);
            ini.setValue(QStringLiteral("kind"), rule.kind);
            ini.setValue(QStringLiteral("value"), rule.value);
        }
        ini.endArray();
    }
    ini.endGroup();
    return SettingsFile::commit(ini, path, error);
}

} // namespace ApprovalRules
