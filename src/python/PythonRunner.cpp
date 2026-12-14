#include "python/PythonRunner.h"

#include "app/CommandText.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>

#include <functional>

namespace {
// Итог прогона одной строкой — для шапки панели. Для тестов это последняя
// строка pytest с «in», для ruff — «Found N errors» / «All checks passed».
QString summaryFor(const QString &kind, const QString &output, int exitCode)
{
    const QStringList lines = output.split(QLatin1Char('\n'));
    auto lastMatching = [&lines](const std::function<bool(const QString &)> &pred) {
        for (int i = lines.size() - 1; i >= 0; --i) {
            const QString line = lines.at(i).trimmed();
            if (!line.isEmpty() && pred(line))
                return line;
        }
        return QString();
    };

    if (kind == QLatin1String("tests")) {
        QString line = lastMatching([](const QString &text) {
            return text.contains(QLatin1String(" in ")) &&
                   (text.contains(QLatin1String("passed")) ||
                    text.contains(QLatin1String("failed")) ||
                    text.contains(QLatin1String("error")) ||
                    text.contains(QLatin1String("no tests ran")));
        });
        if (line.isEmpty())
            return QStringLiteral("код %1").arg(exitCode);
        static const QRegularExpression edges(QStringLiteral("^=+|=+$"));
        line.remove(edges);
        line.replace(QLatin1String("="), QString());
        return line.simplified();
    }
    if (kind == QLatin1String("lint")) {
        const QString line = lastMatching([](const QString &text) {
            return text.contains(QLatin1String("Found")) ||
                   text.contains(QLatin1String("All checks passed")) ||
                   text.contains(QLatin1String("error:"));
        });
        return line.isEmpty() ? QStringLiteral("код %1").arg(exitCode) : line;
    }
    if (kind == QLatin1String("format")) {
        const QString line = lastMatching([](const QString &text) {
            return text.contains(QLatin1String("reformatted")) ||
                   text.contains(QLatin1String("left unchanged")) ||
                   text.contains(QLatin1String("error:"));
        });
        return line.isEmpty() ? QStringLiteral("код %1").arg(exitCode) : line;
    }
    return QStringLiteral("код %1").arg(exitCode);
}

} // namespace

PythonRunner::PythonRunner(QObject *parent) : ProcessRunner(parent) {}

void PythonRunner::setInterpreter(const QString &path)
{
    m_interpreter = path;
}

void PythonRunner::setTestArguments(const QString &arguments)
{
    m_testArguments = arguments;
}

QProcessEnvironment PythonRunner::environment() const
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    // Без -u и без этой переменной stdout буферизуется и панель молчит до
    // конца прогона; кодировка — чтобы кириллица из traceback не потерялась.
    env.insert(QStringLiteral("PYTHONUNBUFFERED"), QStringLiteral("1"));
    env.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
    // Интерпретатор из venv проекта: его каталог идёт впереди PATH, иначе
    // дочерние процессы (pytest, ruff) взяли бы системные из PATH.
    const QFileInfo interpreterInfo(m_interpreter);
    if (interpreterInfo.isAbsolute()) {
        const QString dir = interpreterInfo.absolutePath();
        const QString path = env.value(QStringLiteral("PATH"));
        env.insert(QStringLiteral("PATH"), path.isEmpty() ? dir : dir + QLatin1Char(':') + path);
    }
    return env;
}

void PythonRunner::resetRun()
{
    // Разобранные падения прошлого прогона к новому не относятся.
    m_failures.clear();
    emit failuresChanged();
}

QStringList PythonRunner::targetPaths(const QString &path) const
{
    if (path.isEmpty())
        return {};
    const QString absolute = QFileInfo(path).absoluteFilePath();
    // Путь внутри проекта передаём относительным: так вывод pytest и ruff
    // выглядит одинаково независимо от того, где лежит дерево.
    if (!m_projectRoot.isEmpty() && absolute.startsWith(m_projectRoot + QLatin1Char('/')))
        return {QDir(m_projectRoot).relativeFilePath(absolute)};
    return {absolute};
}

void PythonRunner::runFile(const QString &path)
{
    if (path.isEmpty())
        return;
    // -u: без него stdout буферизуется и панель показывает вывод только
    // после завершения — при долгом скрипте это выглядит зависанием.
    startProcess(m_interpreter, {QStringLiteral("-u"), QFileInfo(path).absoluteFilePath()},
                 QStringLiteral("file"),
                 CommandText::join(m_interpreter,
                                   {QStringLiteral("-u"), QFileInfo(path).absoluteFilePath()}),
                 workingDirectoryFor(path));
}

void PythonRunner::runTests(const QString &path)
{
    QStringList arguments{QStringLiteral("-m"), QStringLiteral("pytest")};
    arguments += QProcess::splitCommand(m_testArguments);
    arguments += targetPaths(path);
    startProcess(m_interpreter, arguments, QStringLiteral("tests"),
                 CommandText::join(m_interpreter, arguments), workingDirectoryFor(QString()));
}

void PythonRunner::lint(const QString &path)
{
    m_ruffAsModule = true;
    m_ruffFallbackTried = false;
    m_ruffTarget = QFileInfo(path).absoluteFilePath();
    QStringList arguments{QStringLiteral("-m"), QStringLiteral("ruff"), QStringLiteral("check"),
                          QStringLiteral("--output-format=concise")};
    arguments += targetPaths(path);
    startProcess(m_interpreter, arguments, QStringLiteral("lint"),
                 CommandText::join(m_interpreter, arguments), workingDirectoryFor(QString()));
}

void PythonRunner::format(const QString &path)
{
    m_ruffAsModule = true;
    m_ruffFallbackTried = false;
    m_ruffTarget = QFileInfo(path).absoluteFilePath();
    QStringList arguments{QStringLiteral("-m"), QStringLiteral("ruff"), QStringLiteral("format")};
    arguments += targetPaths(path);
    startProcess(m_interpreter, arguments, QStringLiteral("format"),
                 CommandText::join(m_interpreter, arguments), workingDirectoryFor(QString()));
}

void PythonRunner::startRuffFallback()
{
    // ruff стоит отдельной программой чаще, чем модулем внутри venv проекта:
    // «No module named ruff» — не ошибка человека, а повод попробовать PATH.
    const QString program = QStandardPaths::findExecutable(QStringLiteral("ruff"));
    if (program.isEmpty()) {
        appendOutput(QStringLiteral("\nruff не найден ни в интерпретаторе, ни в PATH — "
                                    "поставьте его: python -m pip install ruff\n"));
        finishProcess(-1, false);
        return;
    }
    const bool lintRun = m_kind == QLatin1String("lint");
    QStringList arguments{lintRun ? QStringLiteral("check") : QStringLiteral("format")};
    if (lintRun)
        arguments.append(QStringLiteral("--output-format=concise"));
    if (!m_ruffTarget.isEmpty())
        arguments += targetPaths(m_ruffTarget);
    startProcess(program, arguments, m_kind, CommandText::join(program, arguments),
                 workingDirectoryFor(m_ruffTarget));
}

bool PythonRunner::summarize(int exitCode, bool crashed)
{
    // «No module named ruff» — повод позвать ruff из PATH, а не показывать
    // человеку трейсбек импорта. Один раз: иначе цикл.
    if (m_ruffAsModule && !m_ruffFallbackTried && !crashed &&
        m_output.contains(QLatin1String("No module named ruff"))) {
        m_ruffFallbackTried = true;
        m_ruffAsModule = false;
        startRuffFallback();
        return true;
    }

    if (m_kind == QLatin1String("tests")) {
        QString summary;
        QVariantList rows = parsePytestOutput(m_output, &summary);
        // Парсер напечатал пути так, как их видит pytest (относительно корня):
        // для открытия вкладки нужен абсолютный.
        for (QVariant &row : rows) {
            QVariantMap map = row.toMap();
            const QString file = map.value(QStringLiteral("file")).toString();
            const QString path =
                QFileInfo(file).isAbsolute() ? file : QDir(m_projectRoot).filePath(file);
            map.insert(QStringLiteral("path"), path);
            row = map;
        }
        m_failures = rows;
        m_summary = summary.isEmpty() ? summaryFor(m_kind, m_output, exitCode) : summary;
        emit failuresChanged();
    } else {
        m_summary = summaryFor(m_kind, m_output, exitCode);
    }

    if (m_kind == QLatin1String("format") && !m_ruffTarget.isEmpty() && !crashed && exitCode == 0)
        emit filePossiblyChanged(m_ruffTarget);

    return false;
}

QVariantList PythonRunner::parsePytestOutput(const QString &text, QString *summary)
{
    // Строки «short test summary info»: FAILED/ERROR, путь теста и причина.
    // Ожидаемый формат — `-q` без `--tb=long`; остальной вывод (точки,
    // заголовок, трейсбек) просто пропускаем.
    static const QRegularExpression failedLine(
        QStringLiteral("^(FAILED|ERROR)\\s+(\\S+?)(?:\\s+-\\s+(.*))?$"));
    static const QRegularExpression summaryLine(
        QStringLiteral("(passed|failed|error|no tests ran).*\\bin\\b.*s"));
    static const QRegularExpression equalsEdges(QStringLiteral("^=+|=+$"));

    QVariantList rows;
    QString lastSummary;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty())
            continue;

        if (summary && summary->isEmpty() && summaryLine.match(line).hasMatch()) {
            lastSummary = line;
            lastSummary.remove(equalsEdges);
            lastSummary = lastSummary.trimmed();
        }

        const QRegularExpressionMatch match = failedLine.match(line);
        if (!match.hasMatch())
            continue;
        const QString target = match.captured(2);
        const int separator = target.indexOf(QStringLiteral("::"));
        QVariantMap row;
        row.insert(QStringLiteral("status"), match.captured(1));
        row.insert(QStringLiteral("file"),
                   separator > 0 ? target.left(separator) : target);
        row.insert(QStringLiteral("test"),
                   separator > 0 ? target.mid(separator + 2) : QStringLiteral("(сбор)"));
        row.insert(QStringLiteral("message"), match.captured(3).trimmed());
        rows.append(row);
    }

    if (summary && !lastSummary.isEmpty())
        *summary = lastSummary;
    return rows;
}
