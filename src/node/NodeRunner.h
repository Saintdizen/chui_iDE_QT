// NodeRunner — запуск js-файла через node: один процесс за раз, вывод — в ту
// же нижнюю панель «Вывод», что у Python (RunPanel показывает активный
// раннер, поэтому набор свойств у обоих одинаковый).
//
// Программа (node) берётся из PATH; CHUI_NODE подменяет её целиком — та же
// ручка, что CHUI_LSP_<ЯЗЫК> у языковых серверов, и нужна тестам и второй
// сборке node. Настроек в ini-файле у node пока нет: выбирать между версиями
// node внутри одного проекта незачем, в отличие от интерпретатора Python с
// его venv.
#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>

class QProcess;

class NodeRunner : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString output READ output NOTIFY outputChanged)
    Q_PROPERTY(QString commandLine READ commandLine NOTIFY commandLineChanged)
    Q_PROPERTY(QString kind READ kind NOTIFY kindChanged)
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(int exitCode READ exitCode NOTIFY exitCodeChanged)
    Q_PROPERTY(QString summary READ summary NOTIFY summaryChanged)
    // У node нет отчёта вроде pytest: панель спрашивает список у активного
    // раннера, и пустой список для неё означает «упавших строк нет».
    Q_PROPERTY(QVariantList failures READ failures NOTIFY failuresChanged)

public:
    explicit NodeRunner(QObject *parent = nullptr);
    ~NodeRunner() override;

    void setProjectRoot(const QString &path);
    QString projectRoot() const { return m_projectRoot; }
    // Пусто — node ищет detectProgram() (CHUI_NODE, затем PATH).
    void setProgram(const QString &path);
    QString program() const;
    static QString detectProgram();

    QString output() const { return m_output; }
    QString commandLine() const { return m_commandLine; }
    QString kind() const { return m_kind; }
    bool running() const;
    int exitCode() const { return m_exitCode; }
    QString summary() const { return m_summary; }
    QVariantList failures() const { return {}; }

    // Запуск файла: `node файл` из корня проекта (файл вне проекта — из своего
    // каталога: относительные пути в нём считаются от него).
    void runFile(const QString &path);
    void stop();

signals:
    void outputChanged();
    void commandLineChanged();
    void kindChanged();
    void runningChanged();
    void exitCodeChanged();
    void summaryChanged();
    void failuresChanged();
    void started(const QString &command);
    // Код возврата или -1, если процесс убит/не поднялся.
    void finished(int exitCode);

private:
    void start(const QString &program, const QStringList &arguments, const QString &display,
               const QString &workingDir);
    void appendOutput(const QString &text);
    void finishProcess(int exitCode, bool crashed);
    QString workingDirectoryFor(const QString &path) const;

    QString m_projectRoot;
    QString m_program;
    QProcess *m_process = nullptr;
    QString m_output;
    QString m_commandLine;
    QString m_kind;
    QString m_summary;
    int m_exitCode = 0;
};
