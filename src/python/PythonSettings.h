// PythonSettings — каким интерпретатором Python пользоваться. Лежит в
// отдельном ini рядом с ai.ini и lsp.ini (QStandardPaths::AppConfigLocation/
// python.ini); CHUI_PYTHON_INI подменяет путь — тесты и портативный запуск не
// трогают боевой файл.
//
// Без выбранного интерпретатора работаем «первым найденным»: сначала venv
// самого проекта, потом python3/python из PATH. Это же значение получает и
// pylsp (LspManager спрашивает pythonResolveInterpreter), иначе сервер
// разбирал бы импорты системным питоном и не видел пакетов проекта.
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

// Один кандидат в интерпретаторы. version здесь всегда пустая: узнать её —
// значит запустить процесс, а список показывается в листе настроек сразу.
// Версию и модули заполняет pythonCheckInterpreter ниже — в рабочем потоке.
struct PythonInterpreter
{
    QString path;    // абсолютный путь или имя в PATH
    QString version; // «3.12.3», если удалось спросить
    QString source;  // откуда взят: «.venv проекта», «PATH»
    bool exists = false;
};

// Настройки Python-инструментов.
struct PythonSettings
{
    // Пусто — «первый найденный» (pythonResolveInterpreter).
    QString interpreter;
    // Дополнительные аргументы pytest (по умолчанию «-q»): пишутся одной
    // строкой, как в командной строке, кавычки понимаются.
    QString testArguments = QStringLiteral("-q");

    static QString filePath();
    static PythonSettings load();
    bool save(QString *error = nullptr) const;
};

// Каталоги виртуальных окружений в проекте в порядке предпочтения: uv,
// poetry и venv кладут их по-разному, но эти четыре имени — почти весь охват.
QStringList pythonVenvDirectories(const QString &projectRoot);

// Путь к интерпретатору внутри каталога venv (bin/python или Scripts/python.exe).
// Пусто — в каталоге его нет.
QString pythonInVenv(const QString &venvDir);

// Есть ли по этому пути исполняемый файл (имя — ищется в PATH).
bool pythonInterpreterUsable(const QString &path);

// Версия интерпретатора по `-c "import sys; ..."`; кэшируется по пути и
// времени изменения файла. Пусто — запустить/спросить не удалось.
QString pythonVersion(const QString &interpreter);

// Есть ли модуль в интерпретаторе (`python -c "import <module>"`). Кэшируется:
// LspManager спрашивает про pylsp на каждую проверку подписи запуска.
// false и на «модуля нет», и на «интерпретатор не запустился» — оба случая
// означают одно: запускать им pylsp нельзя.
bool pythonHasModule(const QString &interpreter, const QString &module);

// Все кандидаты в порядке предпочтения: venv проекта, затем PATH.
// Дубликаты (симлинк venv → /usr/bin/python3) отсеиваются по canonическому пути.
// Процессов не запускает: список нужен сразу при открытии листа настроек.
QVector<PythonInterpreter> pythonInterpreters(const QString &projectRoot);

// Что удалось узнать про конкретный интерпретатор. Всё, кроме пути, — это
// запуск процесса (`python -c ...`), поэтому проверка одного кандидата
// занимает до нескольких секунд, а список в листе настроек показывается
// раньше неё (ApplicationController::checkPythonInterpreters считает это
// в фоне через QtConcurrent и будит pythonChecksChanged).
struct PythonInterpreterCheck
{
    QString path;
    QString version; // «3.12.3»; пусто — запустить/спросить не удалось
    bool pylsp = false;    // языковой сервер: `python -m pylsp`
    bool pyflakes = false; // линт, которым пользуется pylsp
    bool pytest = false;   // тесты (Ctrl+Shift+T)
};

// Проверить один интерпретатор: версия и три модуля. Блокирует на время
// процессов — звать из рабочего потока, а не из UI. Ответы кэшируются по файлу
// интерпретатора, поэтому повторное открытие настроек процессов не запускает.
PythonInterpreterCheck pythonCheckInterpreter(const QString &path);

// То же по списку, по порядку. Для тестов и для одного потока:
// параллельный вариант — QtConcurrent::mapped по pythonCheckInterpreter.
QVector<PythonInterpreterCheck> pythonCheckInterpreters(const QStringList &paths);

// Что запускать на самом деле: выбранное значение, иначе venv проекта, иначе
// python3/python из PATH, иначе «python3». Без запуска процессов — этим путём
// LspManager спрашивает интерпретатор на каждую подпись запуска pylsp.
QString pythonPreferredInterpreter(const PythonSettings &settings, const QString &projectRoot);

// То же для UI и раннера (оставлено отдельным именем: смысл «итоговый
// интерпретатор» важнее способа его поиска).
QString pythonResolveInterpreter(const PythonSettings &settings, const QString &projectRoot);
