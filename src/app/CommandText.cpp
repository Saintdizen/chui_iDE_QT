#include "app/CommandText.h"

namespace CommandText {

QString join(const QStringList &arguments)
{
    QStringList parts;
    parts.reserve(arguments.size());
    for (const QString &argument : arguments) {
        if (argument.isEmpty() || argument.contains(QLatin1Char(' '))
            || argument.contains(QLatin1Char('"'))) {
            QString quoted = argument;
            quoted.replace(QLatin1Char('"'), QStringLiteral("\\\""));
            parts.append(QLatin1Char('"') + quoted + QLatin1Char('"'));
        } else {
            parts.append(argument);
        }
    }
    return parts.join(QLatin1Char(' '));
}

QString join(const QString &program, const QStringList &arguments)
{
    // Пустой список — это одна программа, без хвостового пробела: строка
    // уходит в шапку панели и в лог, где пробел на конце виден.
    if (arguments.isEmpty())
        return program;
    return program + QLatin1Char(' ') + join(arguments);
}

} // namespace CommandText
