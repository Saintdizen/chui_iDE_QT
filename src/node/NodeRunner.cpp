#include "node/NodeRunner.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>

namespace {
// Потолок вывода тот же, что у Python-раннера: панель читается глазами, а «лог
// в цикле» не должен съедать память.
constexpr int kMaxOutput = 512 * 1024;

// Командная строка для панели и лога: кавычки только там, где без них не
// разобрать (путь с пробелом), — читается как в терминале.
QString displayCommand(const QString &program, const QStringList &arguments)
{
    QStringList parts{program};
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

// Итог прогона одной строкой для шапки панели. У node нет отчёта, поэтому при
// ошибке ищем строку «Error: …»/«TypeError: …»: в конце вывода обычно висит
// версия node, а в начале — исходная строка кода. Не нашли — берём первую
// непустую строку: она и есть место падения.
QString summaryFor(const QString &output, int exitCode, bool crashed)
{
    if (crashed)
        return QStringLiteral("процесс убит");
    if (exitCode == 0)
        return QStringLiteral("код 0");

    static const QRegularExpression errorLine(
        QStringLiteral("^[A-Za-z_]*(Error|Exception)\\b.*"));
    const QStringList lines = output.split(QLatin1Char('\n'));
    for (int i = lines.size() - 1; i >= 0; --i) {
        const QString line = lines.at(i).trimmed();
        if (!line.isEmpty() && errorLine.match(line).hasMatch())
            return line;
    }
    for (const QString &line : lines) {
        if (!line.trimmed().isEmpty())
            return line.trimmed();
    }
    return QStringLiteral("код %1").arg(exitCode);
}

} // namespace

NodeRunner::NodeRunner(QObject *parent) : QObject(parent) {}

NodeRunner::~NodeRunner()
{
    // Процесс — ребёнок раннера, но при выходе его надо погасить: иначе сервер
    // продолжит писать в уже удалённый объект.
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_process->kill();
        m_process->waitForFinished(1000);
    }
}

void NodeRunner::setProjectRoot(const QString &path)
{
    m_projectRoot = path;
}

void NodeRunner::setProgram(const QString &path)
{
    m_program = path;
}

QString NodeRunner::detectProgram()
{
    const QString override = qEnvironmentVariable("CHUI_NODE").trimmed();
    if (!override.isEmpty())
        return override;
    // Имя ищется в PATH; на Windows это node.exe — findExecutable сам добавит
    // PATHEXT-варианты.
    return QStandardPaths::findExecutable(QStringLiteral("node"));
}

QString NodeRunner::program() const
{
    return m_program.isEmpty() ? detectProgram() : m_program;
}

bool NodeRunner::running() const
{
    return m_process && m_process->state() != QProcess::NotRunning;
}

QString NodeRunner::workingDirectoryFor(const QString &path) const
{
    if (m_projectRoot.isEmpty())
        return path.isEmpty() ? QDir::currentPath() : QFileInfo(path).absolutePath();

    // Файл внутри проекта — запускаем из корня: так работают относительные
    // пути в коде (чтение конфигов, require('./…')). Файл снаружи — из своего
    // каталога.
    if (path.isEmpty())
        return m_projectRoot;
    const QString absolute = QFileInfo(path).absoluteFilePath();
    if (absolute.startsWith(m_projectRoot + QLatin1Char('/')))
        return m_projectRoot;
    return QFileInfo(absolute).absolutePath();
}

void NodeRunner::runFile(const QString &path)
{
    if (path.isEmpty())
        return;
    const QString program = this->program();
    if (program.isEmpty()) {
        // Отдельная ветка, а не QProcess::start: без node панель должна
        // сказать об этом словами, а не показать «не удалось запустить node».
        m_process = nullptr;
        m_output.clear();
        m_commandLine.clear();
        m_kind = QStringLiteral("file");
        m_exitCode = -1;
        m_summary = QStringLiteral("node не найден");
        emit commandLineChanged();
        emit kindChanged();
        emit exitCodeChanged();
        appendOutput(QStringLiteral("node не найден ни в PATH, ни в CHUI_NODE — "
                                    "поставьте Node.js или укажите путь к нему в CHUI_NODE\n"));
        emit summaryChanged();
        emit runningChanged();
        emit finished(-1);
        return;
    }
    const QStringList arguments{QFileInfo(path).absoluteFilePath()};
    start(program, arguments, displayCommand(program, arguments), workingDirectoryFor(path));
}

void NodeRunner::stop()
{
    if (!m_process)
        return;
    if (m_process->state() != QProcess::NotRunning) {
        // Сначала вежливо (скрипт успевает дописать вывод), потом жёстко.
        m_process->terminate();
        if (!m_process->waitForFinished(1500))
            m_process->kill();
    }
}

void NodeRunner::start(const QString &program, const QStringList &arguments,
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
    m_summary.clear();
    m_exitCode = 0;
    m_kind = QStringLiteral("file");
    m_commandLine = display;
    emit outputChanged();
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
    // Окружение — системное: node сам находит свой PATH, а NODE_OPTIONS и
    // NODE_PATH, выставленные человеком, должны работать.
    process->setProcessEnvironment(QProcessEnvironment::systemEnvironment());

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
                // Хвост без перевода строки — иначе последняя строка вывода
                // (у ошибки node её может не быть) потерялась бы.
                appendOutput(QString::fromUtf8(process->readAllStandardOutput()));
                finishProcess(status == QProcess::CrashExit ? -1 : exitCode,
                              status == QProcess::CrashExit);
            });

    emit started(m_commandLine);
    // runningChanged — после start(): панель по нему показывает «Стоп».
    process->start();
    emit runningChanged();
    qInfo("[INFO] NODE run %s (cwd=%s)", qPrintable(m_commandLine), qPrintable(workingDir));
}

void NodeRunner::appendOutput(const QString &text)
{
    if (text.isEmpty())
        return;
    m_output += text;
    if (m_output.size() > kMaxOutput) {
        // Обрезаем с начала: интересен конец (там ошибка и итог), начало
        // длинного прогона всё равно ушло из виду.
        m_output = QStringLiteral("… вывод обрезан …\n") + m_output.right(kMaxOutput * 3 / 4);
    }
    emit outputChanged();
}

void NodeRunner::finishProcess(int exitCode, bool crashed)
{
    QProcess *process = m_process;
    m_process = nullptr;
    if (process)
        process->deleteLater();

    m_exitCode = exitCode;
    m_summary = summaryFor(m_output, exitCode, crashed);

    qInfo("[INFO] NODE done %s: код %d (%s)", qPrintable(m_kind), exitCode,
          qPrintable(m_summary));
    emit summaryChanged();
    emit exitCodeChanged();
    emit runningChanged();
    emit finished(exitCode);
}
