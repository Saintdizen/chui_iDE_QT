#pragma once

#include <QString>
#include <QStringList>

// Оболочка для run_command и готовая команда в одну строку — одно место на
// проект: раньше те же три функции лежали в ChatControllerPrivate.h и в
// FileTools.cpp, и правила кавычек в них уже разошлись.

// Оболочка, в которой идут команды инструментов.
inline QString shellProgram()
{
#ifdef Q_OS_WIN
    return QStringLiteral("cmd.exe");
#else
    return QStringLiteral("/bin/sh");
#endif
}

inline QStringList shellArguments(const QString &command)
{
#ifdef Q_OS_WIN
    return {QStringLiteral("/c"), command};
#else
    return {QStringLiteral("-c"), command};
#endif
}

// Путь или аргумент внутри готовой shell-команды.
//
// Простой путь в кавычки не берём: команду читает человек, и лишние кавычки в
// карточке только мешают. Перевод строки — спецсимвол наравне с `;`: без
// кавычек он разделяет команды, а фильтр теста (suite/function) приходит от
// модели и потом уходит в run_command как есть.
inline QString shellQuote(const QString &text)
{
#ifdef Q_OS_WIN
    static const QString special = QStringLiteral(" \t\r\n\"&|<>^()%");
#else
    static const QString special = QStringLiteral(" \t\r\n'\"$`\\&|;<>()*?[]#~");
#endif
    bool needsQuotes = text.isEmpty();
    for (const QChar ch : text) {
        if (special.contains(ch)) {
            needsQuotes = true;
            break;
        }
    }
    if (!needsQuotes)
        return text;
#ifdef Q_OS_WIN
    // cmd.exe: своих кавычек в пути не бывает, но пробелы — обычное дело.
    QString quoted = text;
    quoted.replace(QLatin1Char('"'), QLatin1String("\"\""));
    return QLatin1Char('"') + quoted + QLatin1Char('"');
#else
    // Одинарные кавычки: внутренняя кавычка — через '\''.
    QString quoted = text;
    quoted.replace(QLatin1String("'"), QLatin1String("'\\''"));
    return QLatin1Char('\'') + quoted + QLatin1Char('\'');
#endif
}
