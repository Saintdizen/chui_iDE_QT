#include "app/ProcessRunner.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>

namespace {
// Потолок вывода: панель читается глазами, а не архивируется. 512 КБ хватает
// на длинный traceback и на прогон тестов, но не даёт процессу съесть память
// при «print в цикле».
constexpr int kMaxOutput = 512 * 1024;
} // namespace

ProcessRunner::ProcessRunner(QObject *parent) : QObject(parent) {}

ProcessRunner::~ProcessRunner()
{
    // Процесс — ребёнок раннера, но при выходе его надо погасить: иначе он
    // продолжит писать в уже удалённый объект.
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_process->kill();
        m_process->waitForFinished(1000);
    }
}

void ProcessRunner::setProjectRoot(const QString &path)
{
    m_projectRoot = path;
}

bool ProcessRunner::running() const
{
    return m_process && m_process->state() != QProcess::NotRunning;
}

void ProcessRunner::stop()
{
    if (!m_process)
        return;
    if (m_process->state() != QProcess::NotRunning) {
        m_process->terminate();
        if (!m_process->waitForFinished(1500))
            m_process->kill();
    }
}

QString ProcessRunner::workingDirectoryFor(const QString &path) const
{
    if (m_projectRoot.isEmpty())
        return path.isEmpty() ? QDir::currentPath() : QFileInfo(path).absolutePath();

    if (path.isEmpty())
        return m_projectRoot;
    const QString absolute = QFileInfo(path).absoluteFilePath();
    if (absolute.startsWith(m_projectRoot + QLatin1Char('/')))
        return m_projectRoot;
    return QFileInfo(absolute).absolutePath();
}

QProcessEnvironment ProcessRunner::environment() const
{
    // Окружение — системное: и переменные человека (NODE_OPTIONS, PYTHONPATH),
    // и PATH, по которому программа себя находит.
    return QProcessEnvironment::systemEnvironment();
}

void ProcessRunner::resetRun() {}

void ProcessRunner::startProcess(const QString &program, const QStringList &arguments,
                                 const QString &kind, const QString &display,
                                 const QString &workingDir)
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
    m_kind = kind;
    m_commandLine = display;
    emit outputChanged();
    resetRun();
    emit summaryChanged();
    emit kindChanged();
    emit commandLineChanged();
    emit exitCodeChanged();

    auto *process = new QProcess(this);
    m_process = process;
    process->setProgram(program);
    process->setArguments(arguments);
    process->setWorkingDirectory(workingDir);
    // Один канал: панель показывает строки в том порядке, в каком их напечатал
    // инструмент, а не «сначала весь stdout, потом весь stderr».
    process->setProcessChannelMode(QProcess::MergedChannels);
    process->setProcessEnvironment(environment());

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
    qInfo("[INFO] %s run %s (cwd=%s)", logTag(), qPrintable(m_commandLine),
          qPrintable(workingDir));
}

void ProcessRunner::appendOutput(const QString &text)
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

void ProcessRunner::finishProcess(int exitCode, bool crashed)
{
    QProcess *process = m_process;
    m_process = nullptr;
    if (process)
        process->deleteLater();

    m_exitCode = exitCode;

    // Наследник мог перезапустить прогон другой программой (ruff из PATH
    // вместо модуля) — тогда конец относится уже к новому запуску, а не к
    // этому, и сигналы о конце посыпались бы дважды.
    if (summarize(exitCode, crashed))
        return;

    qInfo("[INFO] %s done %s: код %d (%s)", logTag(), qPrintable(m_kind), exitCode,
          qPrintable(m_summary));
    emit summaryChanged();
    emit exitCodeChanged();
    emit runningChanged();
    emit finished(exitCode);
}
