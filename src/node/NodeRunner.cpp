#include "node/NodeRunner.h"

#include "app/CommandText.h"

#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>

namespace {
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

    static const QRegularExpression errorLine(QStringLiteral("^[A-Za-z_]*(Error|Exception)\\b.*"));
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

NodeRunner::NodeRunner(QObject *parent) : ProcessRunner(parent) {}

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

QProcessEnvironment NodeRunner::environment() const
{
    // Окружение — системное: node сам находит свой PATH, а NODE_OPTIONS и
    // NODE_PATH, выставленные человеком, должны работать.
    return QProcessEnvironment::systemEnvironment();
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
    startProcess(program, arguments, QStringLiteral("file"), CommandText::join(program, arguments),
                 workingDirectoryFor(path));
}

bool NodeRunner::summarize(int exitCode, bool crashed)
{
    m_summary = summaryFor(m_output, exitCode, crashed);
    return false;
}
