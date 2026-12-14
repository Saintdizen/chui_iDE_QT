// PythonRunner — запуск Python-инструментов проекта: файл, тесты, линт,
// формат. Один процесс за раз: панель «Вывод» показывает то, что запущено
// последним, а два одновременных прогона путали бы строки в ней.
//
// Всё общее с NodeRunner (процесс, вывод, «стоп», свойства панели) живёт в
// ProcessRunner; здесь — интерпретатор, аргументы и разбор итога прогона.
//
// Интерпретатор и аргументы берутся снаружи (ApplicationController), потому
// что выбор живёт в python.ini (PythonSettings), а не в этом классе: раннер
// остаётся исполнителем и годится тестам без файла настроек.
#pragma once

#include "app/ProcessRunner.h"

class PythonRunner : public ProcessRunner
{
    Q_OBJECT

public:
    explicit PythonRunner(QObject *parent = nullptr);

    void setInterpreter(const QString &path);
    QString interpreter() const { return m_interpreter; }
    // Дополнительные аргументы pytest одной строкой (по умолчанию «-q»).
    void setTestArguments(const QString &arguments);
    QString testArguments() const { return m_testArguments; }

    // Запуск активного файла: `python -u файл` из корня проекта (файл вне
    // проекта — из своего каталога: относительные пути в нём считаются от него).
    void runFile(const QString &path);
    // Тесты: `python -m pytest` по всему проекту или по одному файлу/каталогу.
    void runTests(const QString &path = QString());
    // ruff check / ruff format тем же интерпретатором; если модуля ruff в нём
    // нет — одноразовый откат на ruff из PATH.
    void lint(const QString &path = QString());
    void format(const QString &path = QString());

    // Разбор вывода pytest: строки FAILED/ERROR и итог прогона. Статическим
    // он нужен тестам — проверять парсер, а не гонять pytest.
    static QVariantList parsePytestOutput(const QString &text, QString *summary = nullptr);

signals:
    // ruff format мог переписать файл на диске — открытую вкладку надо
    // перечитать, иначе она покажет старое и сохранит его обратно.
    void filePossiblyChanged(const QString &path);

protected:
    QProcessEnvironment environment() const override;
    bool summarize(int exitCode, bool crashed) override;
    const char *logTag() const override { return "PYTHON"; }
    void resetRun() override;

private:
    QStringList targetPaths(const QString &path) const;
    void startRuffFallback();

    QString m_interpreter;
    QString m_testArguments = QStringLiteral("-q");
    // ruff запускали как `python -m ruff`: при «No module named ruff» пробуем
    // ruff из PATH — один раз, иначе получился бы цикл.
    bool m_ruffAsModule = false;
    bool m_ruffFallbackTried = false;
    QString m_ruffTarget;
};
