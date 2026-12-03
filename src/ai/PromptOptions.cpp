#include "ai/PromptOptions.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>

namespace PromptOptions {
namespace {

// Разделители «строкой»: модель пишет «да | нет», «да/нет», «1) да; 2) нет».
// Запятая — только между пунктами, поэтому режем по ней тоже: вариант ответа
// с запятой внутри («да, но позже») лучше потерять как один пункт, чем
// показать кнопку с половиной фразы.
QStringList splitLine(const QString &line)
{
    static const QRegularExpression separators(QStringLiteral("\\s*[|;/]\\s*|\\s*,\\s*"));
    return line.split(separators, Qt::SkipEmptyParts);
}

// «1. да», «2) нет», «- да», «• нет» — нумерацию и маркеры модель добавляет
// по привычке, на кнопке они лишние.
QString stripMarker(const QString &option)
{
    static const QRegularExpression marker(
        QStringLiteral("^\\s*(?:\\d+\\s*[.)]|[-*•])\\s*"));
    QString clean = option;
    clean.remove(marker);
    return clean.trimmed();
}

void appendOption(QStringList *options, const QString &raw)
{
    const QString option = stripMarker(raw).left(kMaxLength).trimmed();
    if (option.isEmpty() || options->contains(option))
        return;
    options->append(option);
}

} // namespace

QStringList parse(const QJsonValue &value)
{
    QStringList options;
    if (value.isArray()) {
        const QJsonArray array = value.toArray();
        for (const QJsonValue &item : array) {
            if (options.size() >= kMaxCount)
                break;
            // Элемент-объект {"label": "…"} тоже встречается: берём label/text.
            if (item.isObject()) {
                const QJsonObject object = item.toObject();
                appendOption(&options, object.value(QStringLiteral("label"))
                                           .toString(object.value(QStringLiteral("text"))
                                                         .toString()));
                continue;
            }
            appendOption(&options, item.toString());
        }
        return options;
    }

    // Запасной путь: строка вместо массива. Пустая строка — просто вопрос
    // без кнопок, это допустимо.
    if (!value.isString())
        return options;
    const QString text = value.toString();
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        for (const QString &part : splitLine(line)) {
            if (options.size() >= kMaxCount)
                return options;
            appendOption(&options, part);
        }
    }
    return options;
}

} // namespace PromptOptions
