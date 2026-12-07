#include "python/PythonRunner.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>

#include <functional>

namespace {
// Потолок вывода: панель читается глазами, а не архивируется. 512 КБ хватает
// на длинный traceback и на прогон тестов, но не даёт процессу съесть память
// при «print в цикле».
constexpr int kMaxOutput = 512 * 1024;

// Командная строка для панели и лога: кавычки только там, где без них не
// разобрать (путь с пробелом), — читается как в терминале.
QString displayCommand(const QString &program, const QStringList &arguments)
{
    QStringList parts{program};
    for (const QString &argument : arguments) {
        if (argument.isEmpty() || argument.contains(QLatin1Char(' ')) ||
            argument.contains(QLatin1Char('"'))) {
            QString quoted = argument;
            quoted.replace(QLatin1Char('"'), QStringLiteral("\\\""));
            parts.append(QLatin1Char('"') + quoted + QLatin1Char('"'));
        } else {
            parts.append(argument);
        }
    }
    return parts.join(QLatin1Char(' '));
}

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
            return text.contains(QLatin1String(" in "))
                   && (text.contains(QLatin1String("passed")) || text.contains(QLatin1String("failed"))
                       || text.contains(QLatin1String("error"))
                       || text.contains(QLatin1String("no tests ran")));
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

PythonRunner::PythonRunner(QObject *parent) : QObject(parent) {}

PythonRunner::~PythonRunner()
{
    // Процесс — ребёнок раннера, но при выходе его надо погасить: иначе
    // pytest продолжит писать в уже удалённый объект.
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_process->kill();
        m_process->waitForFinished(1000);
    }
}

void PythonRunner::setProjectRoot(const QString &path)
{
    m_projectRoot = path;
}

void PythonRunner::setInterpreter(const QString &path)
{
    m_interpreter = path;
}

void PythonRunner::setTestArguments(const QString &arguments)
{
    m_testArguments = arguments;
}

bool PythonRunner::running() const
{
    return m_process && m_process->state() != QProcess::NotRunning;
}

QString PythonRunner::workingDirectoryFor(const QString &path) const
{
    if (m_projectRoot.isEmpty())
        return path.isEmpty() ? QDir::currentPath() : QFileInfo(path).absolutePath();

    // Файл внутри проекта — запускаем из корня: так работают относительные
    // пути в коде и в аргументах pytest. Файл снаружи — из своего каталога.
    if (path.isEmpty())
        return m_projectRoot;
    const QString absolute = QFileInfo(path).absoluteFilePath();
    if (absolute.startsWith(m_projectRoot + QLatin1Char('/')))
        return m_projectRoot;
    return QFileInfo(absolute).absolutePath();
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
    start(m_interpreter, {QStringLiteral("-u"), QFileInfo(path).absoluteFilePath()},
          QStringLiteral("file"),
          displayCommand(m_interpreter, {QStringLiteral("-u"), QFileInfo(path).absoluteFilePath()}),
          workingDirectoryFor(path));
}

void PythonRunner::runTests(const QString &path)
{
    QStringList arguments{QStringLiteral("-m"), QStringLiteral("pytest")};
    arguments += QProcess::splitCommand(m_testArguments);
    arguments += targetPaths(path);
    start(m_interpreter, arguments, QStringLiteral("tests"),
          displayCommand(m_interpreter, arguments), workingDirectoryFor(QString()));
}

void PythonRunner::lint(const QString &path)
{
    m_ruffAsModule = true;
    m_ruffFallbackTried = false;
    m_ruffKind = QStringLiteral("lint");
    m_ruffTarget = QFileInfo(path).absoluteFilePath();
    QStringList arguments{QStringLiteral("-m"), QStringLiteral("ruff"), QStringLiteral("check"),
                          QStringLiteral("--output-format=concise")};
    arguments += targetPaths(path);
    start(m_interpreter, arguments, QStringLiteral("lint"),
          displayCommand(m_interpreter, arguments), workingDirectoryFor(QString()));
}

void PythonRunner::format(const QString &path)
{
    m_ruffAsModule = true;
    m_ruffFallbackTried = false;
    m_ruffKind = QStringLiteral("format");
    m_ruffTarget = QFileInfo(path).absoluteFilePath();
    QStringList arguments{QStringLiteral("-m"), QStringLiteral("ruff"), QStringLiteral("format")};
    arguments += targetPaths(path);
    start(m_interpreter, arguments, QStringLiteral("format"),
          displayCommand(m_interpreter, arguments), workingDirectoryFor(QString()));
}

void PythonRunner::stop()
{
    if (!m_process)
        return;
    if (m_process->state() != QProcess::NotRunning) {
        // Сначала вежливо (pytest успевает напечатать итог), потом жёстко.
        m_process->terminate();
        if (!m_process->waitForFinished(1500))
            m_process->kill();
    }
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
    start(program, arguments, m_kind, displayCommand(program, arguments),
          workingDirectoryFor(m_ruffTarget));
}

void PythonRunner::start(const QString &program, const QStringList &arguments, const QString &kind,
                         const QString &display, const QString &workingDir)
{
    // Новый запуск вытесняет прежний: две команды в одной панели неразличимы.
    if (m_process) {
        QProcess *previous = m_process;
        m_process = nullptr;
        previous->kill();
        previous->deleteLater();
    }

    m_output.clear();
    m_failures.clear();
    m_summary.clear();
    m_partialLine.clear();
    m_exitCode = 0;
    m_kind = kind;
    m_commandLine = display;
    emit outputChanged();
    emit failuresChanged();
    emit summaryChanged();
    emit kindChanged();
    emit commandLineChanged();
    emit exitCodeChanged();

    auto *process = new QProcess(this);
    m_process = process;
    process->setProgram(program);
    process->setArguments(arguments);
    process->setWorkingDirectory(workingDir);
    process->setProcessChannelMode(QProcess::MergedChannels);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PYTHONUNBUFFERED"), QStringLiteral("1"));
    env.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
    const QFileInfo interpreterInfo(m_interpreter);
    if (interpreterInfo.isAbsolute()) {
        const QString dir = interpreterInfo.absolutePath();
        const QString path = env.value(QStringLiteral("PATH"));
        env.insert(QStringLiteral("PATH"), path.isEmpty() ? dir : dir + QLatin1Char(':') + path);
    }
    process->setProcessEnvironment(env);

    connect(process, &QProcess::readyReadStandardOutput, this,
            [this, process] { appendOutput(QString::fromUtf8(process->readAllStandardOutput())); });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || process != m_process)
            return;
        appendOutput(QStringLiteral("не удалось запустить %1: %2\n")
                         .arg(process->program(), process->errorString()));
        finishProcess(-1, true);
    });
    connect(process, &QProcess::finished, this,
            [this, process](int exitCode, QProcess::ExitStatus status) {
                if (process != m_process)
                    return;
                // Хвост без перевода строки — иначе последняя строка итога
                // (у pytest её может не быть) потерялась бы.
                appendOutput(QString::fromUtf8(process->readAllStandardOutput()));
                finishProcess(status == QProcess::CrashExit ? -1 : exitCode,
                              status == QProcess::CrashExit);
            });

    emit started(m_commandLine);
    // runningChanged — после start(): панель по нему показывает «Стоп».
    process->start();
    emit runningChanged();
    qInfo("[INFO] PYTHON run %s (cwd=%s)", qPrintable(m_commandLine), qPrintable(workingDir));
}

void PythonRunner::appendOutput(const QString &text)
{
    if (text.isEmpty())
        return;
    m_output += text;
    if (m_output.size() > kMaxOutput) {
        // Обрезаем с начала: интересен конец (там итог и traceback), начало
        // длинного прогона всё равно ушло из виду.
        m_output = QStringLiteral("… вывод обрезан …\n") + m_output.right(kMaxOutput * 3 / 4);
    }
    emit outputChanged();
}

void PythonRunner::finishProcess(int exitCode, bool crashed)
{
    QProcess *process = m_process;
    m_process = nullptr;
    if (process)
        process->deleteLater();

    m_exitCode = exitCode;

    // «No module named ruff» — повод позвать ruff из PATH, а не показывать
    // человеку трейсбек импорта. Один раз: иначе цикл.
    if (m_ruffAsModule && !m_ruffFallbackTried && !crashed &&
        m_output.contains(QLatin1String("No module named ruff"))) {
        m_ruffFallbackTried = true;
        m_ruffAsModule = false;
        startRuffFallback();
        return;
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

    qInfo("[INFO] PYTHON done %s: код %d (%s)", qPrintable(m_kind), exitCode,
          qPrintable(m_summary));
    emit summaryChanged();
    emit exitCodeChanged();
    emit runningChanged();
    emit finished(exitCode);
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
