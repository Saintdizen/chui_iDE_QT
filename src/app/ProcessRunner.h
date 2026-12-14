// ProcessRunner — общий предок «прогонов» в панели «Вывод»: PythonRunner
// (файл, тесты, линт, формат) и NodeRunner (js-файл). Панель показывает
// активный раннер и не знает, кто из них кто, поэтому свойства и сигналы у них
// обязаны совпадать — а совпадали они дословно, двумя копиями одного кода.
//
// Здесь всё общее: один процесс за раз, склейка вывода с потолком, «стоп»
// (сначала вежливо, потом жёстко), рабочий каталог по пути файла, свойства
// output/commandLine/kind/running/exitCode/summary/failures и сигналы.
// Наследнику остаётся своё: программа и аргументы, окружение процесса и что
// сказать в итоге прогона.
#pragma once

#include <QObject>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QVariantList>

class QProcess;

class ProcessRunner : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString output READ output NOTIFY outputChanged)
    Q_PROPERTY(QString commandLine READ commandLine NOTIFY commandLineChanged)
    Q_PROPERTY(QString kind READ kind NOTIFY kindChanged)
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(int exitCode READ exitCode NOTIFY exitCodeChanged)
    Q_PROPERTY(QString summary READ summary NOTIFY summaryChanged)
    // Упавшие строки отчёта: {file, path, test, status, message}. У node отчёта
    // нет — список пуст, и для панели это значит «упавших строк нет».
    Q_PROPERTY(QVariantList failures READ failures NOTIFY failuresChanged)

public:
    explicit ProcessRunner(QObject *parent = nullptr);
    ~ProcessRunner() override;

    void setProjectRoot(const QString &path);
    QString projectRoot() const { return m_projectRoot; }

    QString output() const { return m_output; }
    QString commandLine() const { return m_commandLine; }
    QString kind() const { return m_kind; }
    bool running() const;
    int exitCode() const { return m_exitCode; }
    QString summary() const { return m_summary; }
    QVariantList failures() const { return m_failures; }

    // Сначала вежливо (pytest успевает напечатать итог, скрипт — дописать
    // вывод), потом жёстко: «стоп» в панели не должен ждать вечно.
    void stop();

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

protected:
    // Запуск: вытесняет прежний прогон, поднимает процесс и подключает к нему
    // вывод. kind — что это было («file», «tests», «lint», «format»).
    void startProcess(const QString &program, const QStringList &arguments, const QString &kind,
                      const QString &display, const QString &workingDir);
    // Завершение: забывает процесс, отдаёт итог в summarize() и рассылает
    // сигналы. Вызов только из finishProcess — снаружи процесс не завершают.
    void finishProcess(int exitCode, bool crashed);
    void appendOutput(const QString &text);
    // Рабочий каталог по пути файла: файл внутри проекта — запускаем из корня
    // (так работают относительные пути в коде), файл снаружи — из своего
    // каталога.
    QString workingDirectoryFor(const QString &path) const;

    // Окружение процесса: по умолчанию системное.
    virtual QProcessEnvironment environment() const;
    // Итог прогона по его выводу: наследник заполняет m_summary (и m_failures,
    // если у него есть отчёт). true — прогон перезапущен на другую программу
    // (ruff из PATH вместо модуля), и сигналы о конце уже не нужны.
    virtual bool summarize(int exitCode, bool crashed) = 0;
    // Метка в логе: «PYTHON», «NODE».
    virtual const char *logTag() const = 0;
    // Перед новым запуском: наследник чистит своё и говорит панели, если его
    // свойства сброшены.
    virtual void resetRun();

    QString m_projectRoot;
    QProcess *m_process = nullptr;
    QString m_output;
    QString m_commandLine;
    QString m_kind;
    QString m_summary;
    QVariantList m_failures;
    int m_exitCode = 0;
};
