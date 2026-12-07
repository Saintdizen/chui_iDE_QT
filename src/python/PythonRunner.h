// PythonRunner — запуск Python-инструментов проекта: файл, тесты, линт,
// формат. Один процесс за раз: панель «Вывод» показывает то, что запущено
// последним, а два одновременных прогона путали бы строки в ней.
//
// Интерпретатор и аргументы берутся снаружи (ApplicationController), потому
// что выбор живёт в python.ini (PythonSettings), а не в этом классе: раннер
// остаётся исполнителем и годится тестам без файла настроек.
#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>

class QProcess;

class PythonRunner : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString output READ output NOTIFY outputChanged)
    Q_PROPERTY(QString commandLine READ commandLine NOTIFY commandLineChanged)
    Q_PROPERTY(QString kind READ kind NOTIFY kindChanged)
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(int exitCode READ exitCode NOTIFY exitCodeChanged)
    Q_PROPERTY(QString summary READ summary NOTIFY summaryChanged)
    // Упавшие тесты: {file, path, test, status, message}. file — как напечатал
    // pytest (относительно корня), path — абсолютный (по нему открывается
    // вкладка), test — имя теста без файла.
    Q_PROPERTY(QVariantList failures READ failures NOTIFY failuresChanged)

public:
    explicit PythonRunner(QObject *parent = nullptr);
    ~PythonRunner() override;

    void setProjectRoot(const QString &path);
    QString projectRoot() const { return m_projectRoot; }
    void setInterpreter(const QString &path);
    QString interpreter() const { return m_interpreter; }
    // Дополнительные аргументы pytest одной строкой (по умолчанию «-q»).
    void setTestArguments(const QString &arguments);
    QString testArguments() const { return m_testArguments; }

    QString output() const { return m_output; }
    QString commandLine() const { return m_commandLine; }
    QString kind() const { return m_kind; }
    bool running() const;
    int exitCode() const { return m_exitCode; }
    QString summary() const { return m_summary; }
    QVariantList failures() const { return m_failures; }

    // Запуск активного файла: `python -u файл` из корня проекта (файл вне
    // проекта — из своего каталога: относительные пути в нём считаются от него).
    void runFile(const QString &path);
    // Тесты: `python -m pytest` по всему проекту или по одному файлу/каталогу.
    void runTests(const QString &path = QString());
    // ruff check / ruff format тем же интерпретатором; если модуля ruff в нём
    // нет — одноразовый откат на ruff из PATH.
    void lint(const QString &path = QString());
    void format(const QString &path = QString());
    void stop();

    // Разбор вывода pytest: строки FAILED/ERROR и итог прогона. Статическим
    // он нужен тестам — проверять парсер, а не гонять pytest.
    static QVariantList parsePytestOutput(const QString &text, QString *summary = nullptr);

signals:
    void outputChanged();
    void commandLineChanged();
    void kindChanged();
    void runningChanged();
    void exitCodeChanged();
    void summaryChanged();
    void failuresChanged();
    // Запустили: готовая командная строка — в панели и в логе.
    void started(const QString &command);
    // Закончили: код возврата (или -1, если процесс убит/не поднялся).
    void finished(int exitCode);
    // ruff format мог переписать файл на диске — открытую вкладку надо
    // перечитать, иначе она покажет старое и сохранит его обратно.
    void filePossiblyChanged(const QString &path);

private:
    void start(const QString &program, const QStringList &arguments, const QString &kind,
               const QString &display, const QString &workingDir);
    void appendOutput(const QString &text);
    void finishProcess(int exitCode, bool crashed);
    void clearRun();
    QString workingDirectoryFor(const QString &path) const;
    QStringList targetPaths(const QString &path) const;
    void startRuffFallback();

    QString m_projectRoot;
    QString m_interpreter;
    QString m_testArguments = QStringLiteral("-q");
    QProcess *m_process = nullptr;
    QString m_output;
    QString m_commandLine;
    QString m_kind;
    QString m_summary;
    QVariantList m_failures;
    int m_exitCode = 0;
    // Парсер pytest вживую: вывод приходит порциями, строка может разрезаться.
    QString m_partialLine;
    // ruff запускали как `python -m ruff`: при «No module named ruff» пробуем
    // ruff из PATH — один раз, иначе получился бы цикл.
    bool m_ruffAsModule = false;
    bool m_ruffFallbackTried = false;
    QString m_ruffTarget;
    QString m_ruffKind;
};
