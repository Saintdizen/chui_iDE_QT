// NodeRunner — запуск js-файла через node: один процесс за раз, вывод — в ту
// же нижнюю панель «Вывод», что у Python (RunPanel показывает активный
// раннер, поэтому набор свойств у обоих одинаковый — он и живёт в общем
// предке ProcessRunner).
//
// Программа (node) берётся из PATH; CHUI_NODE подменяет её целиком — та же
// ручка, что CHUI_LSP_<ЯЗЫК> у языковых серверов, и нужна тестам и второй
// сборке node. Настроек в ini-файле у node пока нет: выбирать между версиями
// node внутри одного проекта незачем, в отличие от интерпретатора Python с
// его venv.
#pragma once

#include "app/ProcessRunner.h"

class NodeRunner : public ProcessRunner
{
    Q_OBJECT

public:
    explicit NodeRunner(QObject *parent = nullptr);

    // Пусто — node ищет detectProgram() (CHUI_NODE, затем PATH).
    void setProgram(const QString &path);
    QString program() const;
    static QString detectProgram();

    // Запуск файла: `node файл` из корня проекта (файл вне проекта — из своего
    // каталога: относительные пути в нём считаются от него).
    void runFile(const QString &path);

protected:
    QProcessEnvironment environment() const override;
    bool summarize(int exitCode, bool crashed) override;
    const char *logTag() const override { return "NODE"; }

private:
    QString m_program;
};
