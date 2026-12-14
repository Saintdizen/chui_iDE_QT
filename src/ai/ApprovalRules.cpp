#include "ai/ApprovalRules.h"

#include "ai/AiSettings.h"
#include "ai/ToolSchema.h"
#include "app/SettingsFile.h"

#include <QFile>
#include <QRegularExpression>
#include <QSettings>
#include <QUrl>

namespace ApprovalRules {

namespace {

// Границы пути: «src» покрывает «src/a.cpp», но не «src2/a.cpp».
bool pathCovered(const QString &path, const QString &folder)
{
    const QString normalizedPath = normalizePath(path);
    const QString normalizedFolder = normalizePath(folder);
    if (normalizedPath.isEmpty() || normalizedFolder.isEmpty())
        return false;
    return normalizedPath == normalizedFolder
           || normalizedPath.startsWith(normalizedFolder + QLatin1Char('/'));
}

} // namespace

QStringList kinds()
{
    return {QStringLiteral("exact"), QStringLiteral("prefix"), QStringLiteral("regex"),
            QStringLiteral("host"),    QStringLiteral("path"),   QStringLiteral("tool")};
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
    const QString bare = url.contains(QStringLiteral("://")) ? QString()
                                                             : QStringLiteral("http://") + url;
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
    while (value.startsWith(QLatin1String("./")))
        value.remove(0, 2);
    while (value.contains(QLatin1String("//")))
        value.replace(QLatin1String("//"), QLatin1String("/"));
    while (value.endsWith(QLatin1Char('/')))
        value.chop(1);
    if (value == QLatin1String("."))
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
        const QRegularExpression re(value);
        if (!re.isValid())
            return QStringLiteral("регулярка не разбирается: %1")
                .arg(re.errorString());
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

bool matches(const Rule &rule, const QString &tool, const QJsonObject &arguments)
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

    const QString value = target(tool, arguments);
    if (value.isEmpty())
        return false;
    if (canonicalRule.kind == QLatin1String("exact"))
        return value == canonicalRule.value;
    if (canonicalRule.kind == QLatin1String("prefix"))
        return value == canonicalRule.value
               || value.startsWith(canonicalRule.value + QLatin1Char(' '));
    if (canonicalRule.kind == QLatin1String("regex")) {
        const QRegularExpression re(canonicalRule.value);
        const QRegularExpressionMatch match = re.match(value);
        // Регулярка — по всей строке целиком: «^ctest$» означает «только без
        // аргументов», а не «где-то есть ctest».
        return match.hasMatch() && match.capturedStart() == 0
               && match.capturedLength() == value.size();
    }
    if (canonicalRule.kind == QLatin1String("host"))
        return hostOf(value).compare(canonicalRule.value, Qt::CaseInsensitive) == 0;
    if (canonicalRule.kind == QLatin1String("path"))
        return pathCovered(value, canonicalRule.value);
    return false;
}

bool allows(const QVector<Rule> &rules, const QString &tool, const QJsonObject &arguments)
{
    for (const Rule &rule : rules) {
        if (matches(rule, tool, arguments))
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
