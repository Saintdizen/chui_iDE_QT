// Приложение без окна: история поиска, значки файлов, Python и node раннеры,
// реестр команд, палитра файлов и недавние файлы.

#include "TestCommon.h"
#include "TestSupport.h"

using namespace test_support;

// Обе истории — поиск и замена — лежат в одном файле, поэтому тесты собирают
// структуру целиком: две строки списков читаются лучше, чем два вызова.
static FindHistory::Lists findLists(const QStringList &searches,
                                    const QStringList &replacements = {})
{
    FindHistory::Lists lists;
    lists.searches = searches;
    lists.replacements = replacements;
    return lists;
}

class TestFindHistory : public QObject
{
    Q_OBJECT

private slots:
    void rememberKeepsNewestFirst();
    void dropsEmptyAndTooLong();
    void capsEntries();
    void replacementsAreTheirOwnList();
    void replacementRuleDiffersFromSearch();
    void writesAndReadsFile();
    void readsOldVersion();
    void refusesForeignVersion();
};

void TestFindHistory::rememberKeepsNewestFirst()
{
    // Новый запрос — первым, а повтор поднимается наверх, а не остаётся на
    // старом месте: Up/Down после запроса начинают с него.
    const FindHistory::Lists kept = FindHistory::remember(
        findLists({QStringLiteral("alpha"), QStringLiteral("beta")}), QStringLiteral("beta"));
    QCOMPARE(kept.searches, (QStringList{QStringLiteral("beta"), QStringLiteral("alpha")}));
    // Замены запрос не трогает: два списка живут каждый своей жизнью.
    QCOMPARE(kept.replacements, QStringList{});

    // Пробелы по краям — часть запроса, а не мусор: «x » ищется иначе, чем «x»,
    // и история обязана помнить именно то, что искали.
    const FindHistory::Lists spaced =
        FindHistory::remember(findLists({QStringLiteral("x")}), QStringLiteral("x "));
    QCOMPARE(spaced.searches, (QStringList{QStringLiteral("x "), QStringLiteral("x")}));
}

void TestFindHistory::dropsEmptyAndTooLong()
{
    // Пустая строка и строка из одних пробелов в историю не идут: такие
    // приходят при закрытии пустого поля.
    QCOMPARE(FindHistory::remember(findLists({}), QString()).searches, QStringList{});
    QCOMPARE(FindHistory::remember(findLists({}), QStringLiteral("   ")).searches, QStringList{});

    // Вставленный кусок файла — не запрос: одна вставка вытеснила бы десяток
    // настоящих.
    const QString huge(FindHistory::kMaxLength + 1, QLatin1Char('x'));
    QCOMPARE(FindHistory::remember(findLists({}), huge).searches, QStringList{});
    QCOMPARE(FindHistory::remember(findLists({huge}), QStringLiteral("alpha")).searches,
             QStringList{QStringLiteral("alpha")});

    // Ровно по потолку — ещё запрос, а не вставка.
    const QString edge(FindHistory::kMaxLength, QLatin1Char('y'));
    QCOMPARE(FindHistory::remember(findLists({}), edge).searches, QStringList{edge});
}

void TestFindHistory::capsEntries()
{
    // Файл не растёт вместе с числом поисков: остаются последние, самые давние
    // вытесняются — по тому же порядку, что и в списке.
    QStringList old;
    for (int i = 0; i < FindHistory::kMaxEntries + 2; ++i)
        old.append(QStringLiteral("needle%1").arg(i));
    const FindHistory::Lists kept = FindHistory::remember(findLists(old), QStringLiteral("newest"));
    QCOMPARE(kept.searches.size(), int(FindHistory::kMaxEntries));
    QCOMPARE(kept.searches.first(), QStringLiteral("newest"));
    QCOMPARE(kept.searches.at(1), QStringLiteral("needle0"));
    QVERIFY(!kept.searches.contains(QStringLiteral("needle%1").arg(FindHistory::kMaxEntries + 1)));

    // Потолок держится и на чтении: файл могли дописать руками.
    FindHistory::Lists parsed;
    QVERIFY(FindHistory::fromJson(FindHistory::toJson(findLists(old)), &parsed));
    QCOMPARE(parsed.searches.size(), int(FindHistory::kMaxEntries));

    // И на заменах — тот же потолок, но свой.
    QStringList replacements;
    for (int i = 0; i < FindHistory::kMaxEntries + 2; ++i)
        replacements.append(QStringLiteral("repl%1").arg(i));
    FindHistory::Lists both;
    QVERIFY(FindHistory::fromJson(FindHistory::toJson(findLists({}, replacements)), &both));
    QCOMPARE(both.replacements.size(), int(FindHistory::kMaxEntries));
    QCOMPARE(both.replacements.first(), QStringLiteral("repl0"));
}

void TestFindHistory::replacementsAreTheirOwnList()
{
    // Замена встаёт первой, а повтор поднимается наверх — как у запроса.
    const FindHistory::Lists kept = FindHistory::rememberReplace(
        findLists({QStringLiteral("needle")}, {QStringLiteral("was"), QStringLiteral("twice")}),
        QStringLiteral("twice"));
    QCOMPARE(kept.replacements, (QStringList{QStringLiteral("twice"), QStringLiteral("was")}));
    // Запросы при этом не тронуты: списки независимы.
    QCOMPARE(kept.searches, QStringList{QStringLiteral("needle")});
}

void TestFindHistory::replacementRuleDiffersFromSearch()
{
    // Пустая замена не запоминается: подставлять в поле нечего, а место в
    // списке она бы заняла.
    QCOMPARE(
        FindHistory::rememberReplace(findLists({}, {QStringLiteral("a")}), QString()).replacements,
        QStringList{QStringLiteral("a")});

    // А строка из одних пробелов — законная правка («убрать лишние пробелы»),
    // хотя запросом она не считается: искать пробелы бессмысленно.
    const FindHistory::Lists spaced =
        FindHistory::rememberReplace(findLists({}), QStringLiteral(" "));
    QCOMPARE(spaced.replacements, QStringList{QStringLiteral(" ")});
    QCOMPARE(FindHistory::remember(findLists({}), QStringLiteral(" ")).searches, QStringList{});
}

void TestFindHistory::writesAndReadsFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("find.json"));
    qputenv("CHUI_FIND_JSON", path.toUtf8());

    QVERIFY(FindHistory::save(
        findLists({QStringLiteral("alpha"), QStringLiteral("beta")}, {QStringLiteral("gamma")})));
    FindHistory::Lists read;
    QVERIFY(FindHistory::load(&read));
    QCOMPARE(read.searches, (QStringList{QStringLiteral("alpha"), QStringLiteral("beta")}));
    QCOMPARE(read.replacements, QStringList{QStringLiteral("gamma")});

    // История перезаписывается целиком: это список недавних строк, а не журнал.
    QVERIFY(FindHistory::save(findLists({QStringLiteral("delta")}, {QStringLiteral("epsilon")})));
    QVERIFY(FindHistory::load(&read));
    QCOMPARE(read.searches, QStringList{QStringLiteral("delta")});
    QCOMPARE(read.replacements, QStringList{QStringLiteral("epsilon")});

    // «Забыть историю» — это пустой файл, а не удалённый: оба списка пусты, и
    // чтение не жалуется.
    QVERIFY(FindHistory::save(findLists({})));
    QVERIFY(FindHistory::load(&read));
    QCOMPARE(read.searches, QStringList{});
    QCOMPARE(read.replacements, QStringList{});

    // Файла нет — это не ошибка: панель откроется с пустым полем.
    QVERIFY(QFile::remove(path));
    QString error;
    QCOMPARE(FindHistory::load(&read, &error), false);
    QVERIFY(error.isEmpty());
    qunsetenv("CHUI_FIND_JSON");
}

void TestFindHistory::readsOldVersion()
{
    // Файл версии 1 (был один список) читается: это прошлое формата, а не
    // чужой формат — терять из-за него запросы незачем.
    FindHistory::Lists lists;
    QString error;
    QVERIFY(FindHistory::fromJson(QStringLiteral("{\"version\":1,\"entries\":[\"alpha\"]}"), &lists,
                                  &error));
    QCOMPARE(lists.searches, QStringList{QStringLiteral("alpha")});
    QCOMPARE(lists.replacements, QStringList{});
}

void TestFindHistory::refusesForeignVersion()
{
    FindHistory::Lists lists;
    QString error;
    QCOMPARE(
        FindHistory::fromJson(QStringLiteral("{\"version\":99,\"entries\":[]}"), &lists, &error),
        false);
    QVERIFY(error.contains(QStringLiteral("99")));
    QCOMPARE(FindHistory::fromJson(QStringLiteral("не json"), &lists, &error), false);
    QVERIFY(!error.isEmpty());
    // Список запросов обязателен: без него файл испорчен, а не пуст.
    QCOMPARE(FindHistory::fromJson(QStringLiteral("{\"version\":1}"), &lists, &error), false);
    // Список замен, наоборот, необязателен (его не было в версии 1), но если он
    // есть и это не массив — файл испорчен.
    QVERIFY(
        FindHistory::fromJson(QStringLiteral("{\"version\":2,\"entries\":[]}"), &lists, &error));
    QCOMPARE(FindHistory::fromJson(
                 QStringLiteral("{\"version\":2,\"entries\":[],\"replacements\":\"nope\"}"), &lists,
                 &error),
             false);
    // Строки не строкой пропускаются, а не отменяют всю историю.
    QVERIFY(FindHistory::fromJson(QStringLiteral("{\"version\":1,\"entries\":[\"a\",3]}"), &lists,
                                  &error));
    QCOMPARE(lists.searches, QStringList{QStringLiteral("a")});
}

// Иконка строки проводника: тип выбирается по имени файла, поэтому правила
// живут в FileIcon.qml и проверяются экземпляром того же компонента, который
// рисует делегат дерева, — а не снимком с экрана.
class TestFileIcons : public QObject
{
    Q_OBJECT

private slots:
    void folderAndItsOpenState();
    void iconsByExtension();
    void specialNamesBeatExtension();
    void unknownIsNeutral();
    void everyIconIsInResources();
};

// Экземпляр FileIcon из того же QML-модуля, что поднимает приложение:
// свойство iconFile — ровно то, что уходит в Image.source.
static QString iconFileForFileIcon(const QString &name, bool isDir = false, bool expanded = false)
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "FileIcon { }\n"),
                      QUrl());
    QScopedPointer<QObject> icon(component.create());
    if (!icon)
        return QStringLiteral("<компонент не собрался: %1>").arg(component.errorString());
    icon->setProperty("fileName", name);
    icon->setProperty("isDir", isDir);
    icon->setProperty("expanded", expanded);
    return icon->property("iconFile").toString();
}

void TestFileIcons::folderAndItsOpenState()
{
    QCOMPARE(iconFileForFileIcon(QStringLiteral("src"), true), QStringLiteral("folder.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("src"), true, true),
             QStringLiteral("folder-open.svg"));
    // Раскрытие у файла ничего не меняет: состояние — свойство строки-каталога.
    QCOMPARE(iconFileForFileIcon(QStringLiteral("main.cpp"), false, true),
             QStringLiteral("file-cpp.svg"));
}

void TestFileIcons::iconsByExtension()
{
    QCOMPARE(iconFileForFileIcon(QStringLiteral("Main.qml")), QStringLiteral("file-qml.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("CodeDocument.cpp")),
             QStringLiteral("file-cpp.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("CodeDocument.h")), QStringLiteral("file-h.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("tool.c")), QStringLiteral("file-c.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("README.md")), QStringLiteral("file-md.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("run.sh")), QStringLiteral("file-sh.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("icons.qrc")), QStringLiteral("file.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("logo.svg")), QStringLiteral("file-image.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("notes.txt")), QStringLiteral("file.svg"));
}

void TestFileIcons::specialNamesBeatExtension()
{
    // CMakeLists.txt и LICENSE.md — не текст и не документация: имя важнее
    // расширения, иначе сборка получала бы серый лист, а лицензия — синий.
    QCOMPARE(iconFileForFileIcon(QStringLiteral("CMakeLists.txt")),
             QStringLiteral("file-cmake.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("Makefile")), QStringLiteral("file-cmake.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("LICENSE.md")), QStringLiteral("file-license.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("COPYING")), QStringLiteral("file-license.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral(".gitignore")), QStringLiteral("file-git.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("README")), QStringLiteral("file-md.svg"));
    // Регистр не важен: QFileSystemModel отдаёт имя как на диске.
    QCOMPARE(iconFileForFileIcon(QStringLiteral("MAIN.QML")), QStringLiteral("file-qml.svg"));
}

void TestFileIcons::unknownIsNeutral()
{
    QCOMPARE(iconFileForFileIcon(QStringLiteral("data.bin")), QStringLiteral("file.svg"));
    QCOMPARE(iconFileForFileIcon(QStringLiteral("")), QStringLiteral("file.svg"));
}

// Каждое имя из карт обязано лежать в qrc:/icons: пропавший файл иначе
// выглядит просто серым листом, и опечатку видно только глазом.
void TestFileIcons::everyIconIsInResources()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "FileIcon { }\n"),
                      QUrl());
    QScopedPointer<QObject> icon(component.create());
    QVERIFY2(icon, qPrintable(component.errorString()));

    QStringList icons;
    const QVariantMap byName = icon->property("iconsByName").toMap();
    for (const QVariant &value : byName)
        icons << value.toString();
    const QVariantMap byExt = icon->property("iconsByExtension").toMap();
    for (const QVariant &value : byExt)
        icons << value.toString();
    // Значки, которые выбирает не карта, а сама функция (папки и общий лист).
    icons << QStringLiteral("folder.svg") << QStringLiteral("folder-open.svg")
          << QStringLiteral("file.svg");
    icons.removeDuplicates();

    QVERIFY(icons.size() > 15);
    for (const QString &name : icons)
        QVERIFY2(QFile::exists(QStringLiteral(":/icons/") + name),
                 qPrintable(QStringLiteral("нет в :/icons: %1").arg(name)));
}

// Значок инструмента в шапке карточки вызова: имя → файл значка живёт в
// ToolIcon.qml (как у FileIcon) и проверяется экземпляром того же компонента.
// Имена берём из схемы: новый инструмент без своего значка — красный тест.
class TestToolIcons : public QObject
{
    Q_OBJECT

private slots:
    void everyToolHasItsOwnIcon();
    void unknownIsGeneric();
};

// Экземпляр ToolIcon из того же QML-модуля, что поднимает приложение:
// свойство iconFile — ровно то, что уходит в Image.source.
static QString iconFileForTool(const QString &tool)
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "ToolIcon { }\n"),
                      QUrl());
    QScopedPointer<QObject> icon(component.create());
    if (!icon)
        return QStringLiteral("<не собрался: %1>").arg(component.errorString());
    icon->setProperty("tool", tool);
    return icon->property("iconFile").toString();
}

void TestToolIcons::everyToolHasItsOwnIcon()
{
    const QJsonArray tools = ToolSchema::definitions(QStringLiteral("full"));
    QVERIFY2(tools.size() > 15, "схема инструментов пуста — список имён не проверить");

    for (const QJsonValue &value : tools) {
        const QString name = value.toObject().value(QStringLiteral("function"))
                                 .toObject().value(QStringLiteral("name")).toString();
        QVERIFY2(!name.isEmpty(), "в схеме инструмент без имени");
        const QString file = iconFileForTool(name);
        QVERIFY2(file != QStringLiteral("tool-generic.svg"),
                 qPrintable(QStringLiteral("%1 остался без своего значка").arg(name)));
        QVERIFY2(QFile::exists(QStringLiteral(":/icons/") + file),
                 qPrintable(QStringLiteral("нет в :/icons: %1 (для %2)").arg(file, name)));
    }
}

void TestToolIcons::unknownIsGeneric()
{
    QCOMPARE(iconFileForTool(QStringLiteral("не_инструмент")),
             QStringLiteral("tool-generic.svg"));
    QVERIFY2(QFile::exists(QStringLiteral(":/icons/tool-generic.svg")),
             "нет в :/icons: tool-generic.svg");
}

// Python-инструменты: откуда берётся интерпретатор и что в выводе pytest
// считается упавшим тестом. Оба — без запуска pytest и без окна.
class TestPython : public QObject
{
    Q_OBJECT

private slots:
    void venvWinsOverPath();
    void moduleCheck();
    void listDoesNotRunProcesses();
    void checkReportsModules();
    void explicitInterpreterKeepsChoice();
    void settingsRoundTrip();
    void parsesPytestFailures();
    void emptyPytestOutput();
};

void TestPython::venvWinsOverPath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // venv-заглушка: важен сам файл в .venv/bin, а не работа интерпретатора.
    const QString binDir = dir.filePath(QStringLiteral(".venv/bin"));
    QVERIFY(QDir().mkpath(binDir));
    const QString fake = binDir + QStringLiteral("/python");
    QFile script(fake);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write("#!/bin/sh\n");
    script.close();
    QVERIFY(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

    // Окружение проекта важнее PATH: пакеты, которые видит проект, есть только
    // в его venv.
    QCOMPARE(pythonVenvDirectories(dir.path()),
             QStringList({dir.filePath(QStringLiteral(".venv"))}));
    QCOMPARE(pythonInVenv(dir.filePath(QStringLiteral(".venv"))), fake);

    const QVector<PythonInterpreter> candidates = pythonInterpreters(dir.path());
    QVERIFY(!candidates.isEmpty());
    QCOMPARE(candidates.first().path, fake);
    QCOMPARE(candidates.first().source, QStringLiteral(".venv проекта"));
    QVERIFY(candidates.first().exists);

    PythonSettings settings;
    QCOMPARE(pythonResolveInterpreter(settings, dir.path()), fake);
    QCOMPARE(pythonPreferredInterpreter(settings, dir.path()), fake);
}

void TestPython::moduleCheck()
{
    // pylsp запускается интерпретатором проекта только когда модуль в нём есть;
    // проверка — импорт, а не файл: консольного скрипта может не быть.
    const QString python = QStandardPaths::findExecutable(QStringLiteral("python3"));
    if (python.isEmpty())
        QSKIP("python3 нет в PATH");
    QVERIFY(pythonHasModule(python, QStringLiteral("sys")));
    QVERIFY(!pythonHasModule(python, QStringLiteral("chui_нет_такого_модуля")));
    // Несуществующий интерпретатор — тот же ответ, без запуска.
    QVERIFY(!pythonHasModule(QStringLiteral("/нет/такого/python"), QStringLiteral("sys")));
    QVERIFY(!pythonHasModule(QString(), QStringLiteral("sys")));
}

// Список кандидатов — без запуска процессов: версию и модули спрашивает
// проверка в фоновом потоке (pythonCheckInterpreter). Иначе открытие листа
// настроек ждало бы python, а на медленном интерпретаторе — секунды.
void TestPython::listDoesNotRunProcesses()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString binDir = dir.filePath(QStringLiteral(".venv/bin"));
    QVERIFY(QDir().mkpath(binDir));
    const QString fake = binDir + QStringLiteral("/python");
    QFile script(fake);
    QVERIFY(script.open(QIODevice::WriteOnly));
    // Заглушка отвечает версией на любой -c: если бы список её спрашивал,
    // версия появилась бы уже здесь.
    script.write("#!/bin/sh\necho 3.99.0\n");
    script.close();
    QVERIFY(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

    const QVector<PythonInterpreter> candidates = pythonInterpreters(dir.path());
    QVERIFY(!candidates.isEmpty());
    QCOMPARE(candidates.first().path, fake);
    QVERIFY2(candidates.first().version.isEmpty(), "список запустил процесс");

    // А проверка — спрашивает, и версия приходит уже оттуда.
    QCOMPARE(pythonCheckInterpreter(fake).version, QStringLiteral("3.99.0"));
}

// Проверка интерпретатора — обычная функция без QObject: её зовёт рабочий
// поток (QtConcurrent::mapped в ApplicationController), поэтому тест зовёт её
// прямо здесь. Что важно: три ответа про модули совпадают с прямым вопросом,
// а несуществующий путь даёт пустую проверку без запусков.
void TestPython::checkReportsModules()
{
    const QString python = QStandardPaths::findExecutable(QStringLiteral("python3"));
    if (python.isEmpty())
        QSKIP("python3 нет в PATH");

    const PythonInterpreterCheck check = pythonCheckInterpreter(python);
    QCOMPARE(check.path, python);
    QVERIFY2(!check.version.isEmpty(), "версия интерпретатора не спросилась");
    QVERIFY(check.version.contains(QLatin1Char('.')));
    QCOMPARE(check.pylsp, pythonHasModule(python, QStringLiteral("pylsp")));
    QCOMPARE(check.pyflakes, pythonHasModule(python, QStringLiteral("pyflakes")));
    QCOMPARE(check.pytest, pythonHasModule(python, QStringLiteral("pytest")));

    const PythonInterpreterCheck missing =
        pythonCheckInterpreter(QStringLiteral("/нет/такого/python"));
    QVERIFY(missing.version.isEmpty());
    QVERIFY(!missing.pylsp);
    QVERIFY(!missing.pyflakes);
    QVERIFY(!missing.pytest);

    // Список — по порядку и той же длины, что и вход.
    const QVector<PythonInterpreterCheck> many =
        pythonCheckInterpreters({python, QStringLiteral("/нет/такого/python")});
    QCOMPARE(many.size(), 2);
    QCOMPARE(many.first().path, python);
    QCOMPARE(many.first().version, check.version);
    QCOMPARE(many.last().path, QStringLiteral("/нет/такого/python"));
}

void TestPython::explicitInterpreterKeepsChoice()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    PythonSettings settings;
    // Даже если такого файла уже нет: молча подставить другой — значит
    // запускать не тот код.
    settings.interpreter = QStringLiteral("/нет/такого/python");
    QCOMPARE(pythonPreferredInterpreter(settings, dir.path()),
             QStringLiteral("/нет/такого/python"));
    // Пустой проект без выбора — хоть что-то из PATH, а не пустая строка.
    QVERIFY(!pythonPreferredInterpreter(PythonSettings(), dir.path()).isEmpty());
}

void TestPython::settingsRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Свой python.ini: тест не трогает настройки разработчика.
    const QByteArray ini = QFile::encodeName(dir.filePath(QStringLiteral("python.ini")));
    qputenv("CHUI_PYTHON_INI", ini);
    QCOMPARE(PythonSettings::filePath(), dir.filePath(QStringLiteral("python.ini")));

    PythonSettings defaults = PythonSettings::load();
    QVERIFY(defaults.interpreter.isEmpty());
    QCOMPARE(defaults.testArguments, QStringLiteral("-q"));

    PythonSettings settings;
    settings.interpreter = QStringLiteral("/usr/bin/python3.12");
    settings.testArguments = QStringLiteral("-q -x -k smoke");
    QString error;
    QVERIFY2(settings.save(&error), qPrintable(error));

    const PythonSettings loaded = PythonSettings::load();
    QCOMPARE(loaded.interpreter, settings.interpreter);
    QCOMPARE(loaded.testArguments, settings.testArguments);
    qunsetenv("CHUI_PYTHON_INI");
}

void TestPython::parsesPytestFailures()
{
    // Вывод pytest -q, как его видит панель: заголовок, точки, итог и строки
    // short test summary info.
    const QString output = QStringLiteral(
        "============================= test session starts ==============================\n"
        "collected 3 items\n\n"
        "tests/test_a.py .F.\n\n"
        "=================================== FAILURES ===================================\n"
        "E   assert 1 == 2\n\n"
        "=========================== short test summary info ============================\n"
        "FAILED tests/test_a.py::test_b - AssertionError: assert 1 == 2\n"
        "ERROR tests/test_c.py::TestD::test_e - RuntimeError: boom\n"
        "========================= 1 failed, 2 passed in 0.05s ==========================\n");
    QString summary;
    const QVariantList rows = PythonRunner::parsePytestOutput(output, &summary);
    QCOMPARE(rows.size(), 2);

    const QVariantMap failed = rows.at(0).toMap();
    QCOMPARE(failed.value(QStringLiteral("status")).toString(), QStringLiteral("FAILED"));
    QCOMPARE(failed.value(QStringLiteral("file")).toString(), QStringLiteral("tests/test_a.py"));
    QCOMPARE(failed.value(QStringLiteral("test")).toString(), QStringLiteral("test_b"));
    QCOMPARE(failed.value(QStringLiteral("message")).toString(),
             QStringLiteral("AssertionError: assert 1 == 2"));

    const QVariantMap errored = rows.at(1).toMap();
    QCOMPARE(errored.value(QStringLiteral("status")).toString(), QStringLiteral("ERROR"));
    QCOMPARE(errored.value(QStringLiteral("file")).toString(), QStringLiteral("tests/test_c.py"));
    // Класс остаётся в имени теста: по нему pytest отбирает -k.
    QCOMPARE(errored.value(QStringLiteral("test")).toString(), QStringLiteral("TestD::test_e"));
    QCOMPARE(errored.value(QStringLiteral("message")).toString(),
             QStringLiteral("RuntimeError: boom"));

    QCOMPARE(summary, QStringLiteral("1 failed, 2 passed in 0.05s"));
}

void TestPython::emptyPytestOutput()
{
    // Всё зелёное: строк FAILED нет, итог есть — панель показывает «3 passed»
    // и пустой список падений.
    QString summary;
    const QVariantList rows = PythonRunner::parsePytestOutput(
        QStringLiteral(
            "tests/test_a.py ...                                                      "
            " [100%]\n\n"
            "============================== 3 passed in 0.02s ===============================\n"),
        &summary);
    QVERIFY(rows.isEmpty());
    QCOMPARE(summary, QStringLiteral("3 passed in 0.02s"));
}

// NodeRunner — запуск .js через node в ту же панель «Вывод», что у Python.
// Процесс — настоящий (нет node — проверки пропускаются): панель показывает
// вывод, код возврата и итог одной строкой, а не только «запущено».
class TestNodeRunner : public QObject
{
    Q_OBJECT

private slots:
    void programOverride();
    void missingNodeSpeaksWords();
    void runsFile();
};

void TestNodeRunner::programOverride()
{
    const QByteArray saved = qgetenv("CHUI_NODE");
    qputenv("CHUI_NODE", QByteArrayLiteral("/opt/свой/node"));
    QCOMPARE(NodeRunner::detectProgram(), QStringLiteral("/opt/свой/node"));

    NodeRunner runner;
    QCOMPARE(runner.program(), QStringLiteral("/opt/свой/node"));
    // Своё значение в поле важнее окружения: это выбор человека, как
    // интерпретатор Python из настроек.
    runner.setProgram(QStringLiteral("/usr/local/bin/node"));
    QCOMPARE(runner.program(), QStringLiteral("/usr/local/bin/node"));
    runner.setProgram(QString());
    QCOMPARE(runner.program(), QStringLiteral("/opt/свой/node"));

    if (saved.isEmpty())
        qunsetenv("CHUI_NODE");
    else
        qputenv("CHUI_NODE", saved);
}

void TestNodeRunner::missingNodeSpeaksWords()
{
    // Без node панель говорит это словами и сразу закрывает прогон: иначе
    // человек видел бы «Стоп» у процесса, которого нет.
    const QByteArray savedNode = qgetenv("CHUI_NODE");
    const QByteArray savedPath = qgetenv("PATH");
    qunsetenv("CHUI_NODE");
    qputenv("PATH", QByteArrayLiteral("/nonexistent"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString script = dir.filePath(QStringLiteral("tool.js"));
    QFile file(script);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();

    NodeRunner runner;
    QSignalSpy finished(&runner, &NodeRunner::finished);
    runner.runFile(script);
    QCOMPARE(finished.count(), 1);
    QCOMPARE(runner.exitCode(), -1);
    QCOMPARE(runner.summary(), QStringLiteral("node не найден"));
    QVERIFY(runner.output().contains(QStringLiteral("CHUI_NODE")));
    QVERIFY(!runner.running());

    qputenv("PATH", savedPath);
    if (!savedNode.isEmpty())
        qputenv("CHUI_NODE", savedNode);
}

void TestNodeRunner::runsFile()
{
    if (NodeRunner::detectProgram().isEmpty())
        QSKIP("node нет в PATH");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString script = dir.filePath(QStringLiteral("tool.js"));
    QFile file(script);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("console.log('start');\nthrow new Error('boom');\n");
    file.close();

    NodeRunner runner;
    runner.setProjectRoot(dir.path());
    QSignalSpy started(&runner, &NodeRunner::started);
    QSignalSpy finished(&runner, &NodeRunner::finished);
    runner.runFile(script);
    QCOMPARE(started.count(), 1);
    QVERIFY(finished.wait(10000));

    QCOMPARE(runner.exitCode(), 1);
    QVERIFY2(runner.output().contains(QStringLiteral("start")), qPrintable(runner.output()));
    // Вывод stderr тоже в панели: каналы слиты, как у Python-раннера.
    QVERIFY2(runner.output().contains(QStringLiteral("Error: boom")), qPrintable(runner.output()));
    // Шапка панели — строка ошибки, а не только код: по ней видно, что упало.
    QCOMPARE(runner.summary(), QStringLiteral("Error: boom"));
    QVERIFY(runner.commandLine().endsWith(script));
    QVERIFY(!runner.running());
}

// Реестр команд — данные для гамбургер-меню и палитры Ctrl+Shift+P. Проверяется
// без окна: состав, разделы меню, поиск и сигнал выбора. Палитра проверяется
// отдельно — ей подсовывается этот же реестр.
class TestCommandRegistry : public QObject
{
    Q_OBJECT

private slots:
    void menuSectionsFollowCommands();
    void projectSectionHasOpenAndRecents();
    void filterNarrowsAndScores();
    void triggerEmitsId();
    void registerCommandAddsRow();
    void paletteFiltersAndChooses();
};

// Меню и палитра берут один список: разделы в порядке объявления, пункты с
// ключом действия, разделители — там, где их видели в меню раньше.
void TestCommandRegistry::menuSectionsFollowCommands()
{
    CommandRegistry registry;
    const QVariantList sections = registry.menuSections();

    QStringList titles;
    for (const QVariant &section : sections)
        titles.append(section.toMap().value(QStringLiteral("t")).toString());
    QCOMPARE(titles,
             QStringList({QStringLiteral("Файл"), QStringLiteral("Вид"), QStringLiteral("Правка"),
                          QStringLiteral("Python"), QStringLiteral("NodeJS"), QStringLiteral("AI"),
                          QStringLiteral("Проект"), QStringLiteral("Настройки")}));

    // «Файл»: одиннадцать команд и разделитель перед выходом. История сессии
    // (вернуть закрытую вкладку и недавние файлы), сравнение с диском, история
    // файла (Local History), перечитывание и вид записи стоят рядом с
    // сохранением: это тоже про файлы, а не про вид.
    const QVariantList file = sections.at(0).toMap().value(QStringLiteral("items")).toList();
    QCOMPARE(file.size(), 12);
    QCOMPARE(file.at(1).toMap().value(QStringLiteral("a")).toString(), QStringLiteral("save"));
    QCOMPARE(file.at(2).toMap().value(QStringLiteral("k")).toString(),
             QStringLiteral("Ctrl+Shift+S"));
    QCOMPARE(file.at(3).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("reopenClosed"));
    QCOMPARE(file.at(3).toMap().value(QStringLiteral("k")).toString(),
             QStringLiteral("Ctrl+Shift+U"));
    QCOMPARE(file.at(4).toMap().value(QStringLiteral("a")).toString(), QStringLiteral("recent"));
    QCOMPARE(file.at(5).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("compareDisk"));
    QCOMPARE(file.at(5).toMap().value(QStringLiteral("k")).toString(),
             QStringLiteral("Ctrl+Shift+D"));
    // История файла (Local History) — без сочетания: Ctrl+Shift+H занят
    // «заменить» в терминале.
    QCOMPARE(file.at(6).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("fileHistory"));
    QVERIFY(file.at(6).toMap().value(QStringLiteral("k")).toString().isEmpty());
    // «Перечитать с диска» и вид записи (CRLF/BOM) — без сочетаний: в статусбаре
    // они одним щелчком, а сочетания расходятся с Ctrl+S и Ctrl+Shift+D.
    QCOMPARE(file.at(7).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("revertDisk"));
    QCOMPARE(file.at(8).toMap().value(QStringLiteral("a")).toString(), QStringLiteral("eol"));
    QCOMPARE(file.at(9).toMap().value(QStringLiteral("a")).toString(), QStringLiteral("bom"));
    QVERIFY(file.at(10).toMap().value(QStringLiteral("sep")).toBool());
    QCOMPARE(file.at(11).toMap().value(QStringLiteral("a")).toString(), QStringLiteral("quit"));

    // Каждая строка несёт ключ действия: его выполняет runMenuAction в Main.qml.
    int rows = 0;
    for (const QVariant &section : sections) {
        const QVariantList items = section.toMap().value(QStringLiteral("items")).toList();
        for (const QVariant &item : items) {
            const QVariantMap row = item.toMap();
            if (row.value(QStringLiteral("sep")).toBool())
                continue;
            ++rows;
            QVERIFY(!row.value(QStringLiteral("a")).toString().isEmpty());
            QVERIFY(!row.value(QStringLiteral("t")).toString().isEmpty());
        }
    }
    // Палитра без запроса показывает все команды — их же, без разделителей.
    QCOMPARE(registry.count(), rows);

    // Палитра объявлена в меню («Вид») — сама себя она тоже показывает.
    registry.setQuery(QStringLiteral("палитра"));
    QCOMPARE(registry.count(), 1);
    QCOMPARE(registry.commandAt(0).value(QStringLiteral("shortcut")).toString(),
             QStringLiteral("Ctrl+Shift+P"));
}

// Раздел «Проект»: корень открывается из меню, история недавних приходит из
// контроллера и встаёт сразу под «Открыть проект…», проводник — ниже черты.
void TestCommandRegistry::projectSectionHasOpenAndRecents()
{
    CommandRegistry registry;

    auto projectItems = [&registry]() {
        const QVariantList sections = registry.menuSections();
        for (const QVariant &entry : sections) {
            const QVariantMap section = entry.toMap();
            if (section.value(QStringLiteral("t")).toString() == QStringLiteral("Проект"))
                return section.value(QStringLiteral("items")).toList();
        }
        return QVariantList{};
    };

    // История пуста — в разделе только сами команды: открыть проект, закрыть
    // проект, черта, обновить дерево, терминал в проекте, файловый менеджер и
    // копирование пути, черта, проводник.
    QVariantList items = projectItems();
    QCOMPARE(items.size(), 12);
    QCOMPARE(items.at(0).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("projectOpen"));
    QCOMPARE(items.at(1).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("projectClose"));
    QVERIFY(items.at(2).toMap().value(QStringLiteral("sep")).toBool());
    QCOMPARE(items.at(3).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("projectRefresh"));
    QCOMPARE(items.at(4).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("projectTerminal"));
    QCOMPARE(items.at(5).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("projectReveal"));
    QCOMPARE(items.at(6).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("projectCopyPath"));
    QVERIFY(items.at(7).toMap().value(QStringLiteral("sep")).toBool());
    QCOMPARE(items.at(8).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("treeNewFile"));

    // С историей строки встают между «Открыть проект…» и чертой: путь — цель
    // пункта, текущий проект отмечен галочкой.
    registry.setRecentProjects({QStringLiteral("/work/one"), QStringLiteral("/work/two")},
                               QStringLiteral("/work/two"));
    items = projectItems();
    QCOMPARE(items.size(), 15);
    QVERIFY(items.at(1).toMap().value(QStringLiteral("sep")).toBool());
    const QVariantMap firstRecent = items.at(2).toMap();
    QCOMPARE(firstRecent.value(QStringLiteral("t")).toString(), QStringLiteral("/work/one"));
    QCOMPARE(firstRecent.value(QStringLiteral("a")).toString(),
             QStringLiteral("projectRecent:/work/one"));
    QVERIFY(!firstRecent.value(QStringLiteral("checked")).toBool());
    QVERIFY(items.at(3).toMap().value(QStringLiteral("checked")).toBool());
    QCOMPARE(items.at(4).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("projectClose"));
    QVERIFY(items.at(5).toMap().value(QStringLiteral("sep")).toBool());
    QCOMPARE(items.at(6).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("projectRefresh"));
    QCOMPARE(items.at(11).toMap().value(QStringLiteral("a")).toString(),
             QStringLiteral("treeNewFile"));
}

void TestCommandRegistry::filterNarrowsAndScores()
{
    CommandRegistry registry;
    const int all = registry.count();
    QVERIFY(all > 20);

    // Пустой запрос и запрос из пробелов — весь список.
    registry.setQuery(QStringLiteral("   "));
    QCOMPARE(registry.count(), all);
    QCOMPARE(registry.query(), QStringLiteral("   "));

    // Регистр не важен; из двух совпадений первым идёт то, что начинается с
    // запроса, а второе — «Сохранить как…» (порядок объявления внутри ранга).
    registry.setQuery(QStringLiteral("СОХР"));
    QCOMPARE(registry.count(), 2);
    QCOMPARE(registry.commandAt(0).value(QStringLiteral("id")).toString(), QStringLiteral("save"));
    QCOMPARE(registry.commandAt(1).value(QStringLiteral("id")).toString(),
             QStringLiteral("saveAs"));

    // Слова запроса ищутся вразбивку: подряд их в заголовке нет.
    registry.setQuery(QStringLiteral("формат файл"));
    QCOMPARE(registry.count(), 1);
    QCOMPARE(registry.commandAt(0).value(QStringLiteral("id")).toString(),
             QStringLiteral("format"));

    // Совпадение по разделу — ниже совпадения по заголовку: «файл» приносит
    // команды с этим словом (первыми), а потом весь раздел «Файл».
    registry.setQuery(QStringLiteral("файл"));
    // Девять строк с «файл» в заголовке (в порядке объявления: новый, недавние,
    // история файла, символ в файле, формат, запуск, запуск через node,
    // «Показать в файловом менеджере», новый в проводнике), потом раздел «Файл»
    // целиком, кроме тех, что уже выше; перечитывание и вид записи — из него.
    QCOMPARE(registry.count(), 17);
    QCOMPARE(registry.commandAt(0).value(QStringLiteral("id")).toString(), QStringLiteral("new"));
    QCOMPARE(registry.commandAt(1).value(QStringLiteral("id")).toString(),
             QStringLiteral("recent"));
    QCOMPARE(registry.commandAt(2).value(QStringLiteral("id")).toString(),
             QStringLiteral("fileHistory"));
    QCOMPARE(registry.commandAt(3).value(QStringLiteral("id")).toString(),
             QStringLiteral("outline"));
    QCOMPARE(registry.commandAt(7).value(QStringLiteral("id")).toString(),
             QStringLiteral("projectReveal"));
    QCOMPARE(registry.commandAt(8).value(QStringLiteral("id")).toString(),
             QStringLiteral("treeNewFile"));
    QCOMPARE(registry.commandAt(9).value(QStringLiteral("id")).toString(), QStringLiteral("save"));

    // Запрос по разделу целиком: «вид» — весь раздел, 11 команд («показать в
    // дереве» стоит рядом с поиском по проекту, «ссылки» — рядом с проблемами).
    registry.setQuery(QStringLiteral("вид"));
    QCOMPARE(registry.count(), 11);

    // Ничего не нашлось — пустой список, а не весь.
    registry.setQuery(QStringLiteral("щщщ"));
    QCOMPARE(registry.count(), 0);
    QVERIFY(registry.commandAt(0).isEmpty());

    // Номер строки за пределами списка — пустая карта, а не соседняя строка.
    registry.setQuery(QString());
    QCOMPARE(registry.count(), all);
    QVERIFY(registry.commandAt(-1).isEmpty());
    QVERIFY(registry.commandAt(all).isEmpty());
}

void TestCommandRegistry::triggerEmitsId()
{
    CommandRegistry registry;
    QSignalSpy fired(&registry, &CommandRegistry::triggered);
    QVERIFY(fired.isValid());

    // Выбор отдаётся сигналом: действие выполняет тот, кто его знает
    // (Main.qml, runMenuAction), а не реестр.
    registry.setQuery(QStringLiteral("тесты"));
    QCOMPARE(registry.count(), 1);
    QCOMPARE(registry.trigger(0), QStringLiteral("runTests"));
    QCOMPARE(fired.count(), 1);
    QCOMPARE(fired.first().first().toString(), QStringLiteral("runTests"));
    // Строки нет — сигнала нет: палитра не выполнит чужую команду, если
    // список успел сузиться между показом и Enter.
    QCOMPARE(registry.trigger(-1), QString());
    QCOMPARE(registry.trigger(5), QString());
    QCOMPARE(fired.count(), 1);
}

void TestCommandRegistry::registerCommandAddsRow()
{
    CommandRegistry registry;
    const int before = registry.count();

    // Команда плагина — теми же данными, что у своих: попадает и в палитру,
    // и в меню (своим разделом в конце).
    QVariantMap command;
    command.insert(QStringLiteral("id"), QStringLiteral("pluginRun"));
    command.insert(QStringLiteral("title"), QStringLiteral("Моя команда"));
    command.insert(QStringLiteral("section"), QStringLiteral("Плагины"));
    command.insert(QStringLiteral("shortcut"), QStringLiteral("Ctrl+Alt+1"));
    QVERIFY(registry.registerCommand(command));
    QCOMPARE(registry.count(), before + 1);
    QCOMPARE(registry.commandAt(before).value(QStringLiteral("id")).toString(),
             QStringLiteral("pluginRun"));
    const QVariantList sections = registry.menuSections();
    QCOMPARE(sections.last().toMap().value(QStringLiteral("t")).toString(),
             QStringLiteral("Плагины"));

    // Повтор id и пустой заголовок отклоняются: ключ действия один, а строка
    // без текста — не строка.
    QVERIFY(!registry.registerCommand(command));
    QVariantMap broken;
    broken.insert(QStringLiteral("id"), QStringLiteral("noTitle"));
    QVERIFY(!registry.registerCommand(broken));
    QVERIFY(!registry.registerCommand(QVariantMap{}));
    QCOMPARE(registry.count(), before + 1);

    // Поиск видит и её, вместе с сочетанием клавиш.
    registry.setQuery(QStringLiteral("моя"));
    QCOMPARE(registry.count(), 1);
    QCOMPARE(registry.commandAt(0).value(QStringLiteral("shortcut")).toString(),
             QStringLiteral("Ctrl+Alt+1"));
}

// Палитра показывает строки реестра и возвращает выбор сигналом chosen:
// ни фильтра, ни выполнения команд в ней нет — их проверяют тесты реестра.
void TestCommandRegistry::paletteFiltersAndChooses()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 400; height: 300\n"
                                        "    visible: true\n"
                                        "    CommandPalette { id: palette }\n"
                                        "    property alias paletteAlias: palette\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> window(component.create());
    QVERIFY2(window, qPrintable(component.errorString()));

    QObject *palette = window->property("paletteAlias").value<QObject *>();
    QVERIFY(palette);
    CommandRegistry registry;
    palette->setProperty("registry", QVariant::fromValue(static_cast<QObject *>(&registry)));

    // Открытие начинается с целого списка: прошлый запрос не напоминает о себе.
    registry.setQuery(QStringLiteral("сохр"));
    QVERIFY(QMetaObject::invokeMethod(palette, "open"));
    QCOMPARE(registry.query(), QString());
    // 53 строки: к «Файлу» — история файла (Local History), к «Правке» — три
    // формы копирования пути и имени,
    // карта файла (Ctrl+Shift+O), просмотр определения (Alt+F12), переход к
    // реализации (Ctrl+F12), переход к типу (Ctrl+Alt+F12), подсветка
    // вхождений (Ctrl+Shift+F7) и три команды сворачивания (Ctrl+Shift+[,
    // Ctrl+Alt+[ и ]), к «Виду» — «Ссылки» (Shift+F12), к «Файлу» —
    // перечитать с диска, перевод строки и BOM, а к «Проекту» — четыре
    // команды проводника (плюс «Открыть проект…», «Обновить дерево» и
    // «Показать в файловом менеджере» — теперь их семь), к «AI» — правила
    // подтверждений (TASKS.md, P6). Ещё три в «Проекте»: закрыть проект,
    // терминал в корне и копирование пути проекта.
    QCOMPARE(registry.count(), 56);

    // Поле поиска — единственное с подсказкой в палитре.
    QObject *field = nullptr;
    for (QObject *child : palette->findChildren<QObject *>()) {
        if (child->property("placeholderText").isValid()) {
            field = child;
            break;
        }
    }
    QVERIFY2(field, "в палитре нет поля поиска");

    // Набор в поле — это запрос реестра: своего фильтра у палитры нет.
    field->setProperty("text", QStringLiteral("сохр"));
    QCOMPARE(registry.query(), QStringLiteral("сохр"));
    QCOMPARE(registry.count(), 2);

    // Стрелки не выходят за края списка, Enter отдаёт ключ действия наружу.
    QVERIFY(QMetaObject::invokeMethod(palette, "step", Q_ARG(QVariant, -1)));
    QCOMPARE(palette->property("current").toInt(), 0);
    QSignalSpy chosen(palette, SIGNAL(chosen(QString)));
    QVERIFY(chosen.isValid());
    QVERIFY(QMetaObject::invokeMethod(palette, "step", Q_ARG(QVariant, 1)));
    QCOMPARE(palette->property("current").toInt(), 1);
    QVERIFY(QMetaObject::invokeMethod(palette, "accept"));
    QCOMPARE(chosen.count(), 1);
    QCOMPARE(chosen.first().first().toString(), QStringLiteral("saveAs"));
    // Палитра закрыта: попап поверх окна после выбора не висит.
    QCOMPARE(palette->property("visible").toBool(), false);
}

// Палитра файлов с префиксами (`:`, `@`, `#`). Проверяется без окна и без
// языкового сервера: карту файла ей отдаёт applySymbols (в приложении — сервер
// или своя Skeleton), а дерево и поиск — настоящие модели.
class TestFilePalette : public QObject
{
    Q_OBJECT

private slots:
    void parsesPrefixes();
    void fileRowsAndActivation();
    void lineModeMovesToLine();
    void symbolsFilterLocallyAndServerWins();
    void textModeSearchesProject();
    void resetClearsState();
    void paletteViewChoosesRow();
};

void TestFilePalette::parsesPrefixes()
{
    FilePaletteModel palette;
    // Без запроса — файлы, и подсказка говорит, какие есть префиксы.
    QCOMPARE(palette.modeName(), QStringLiteral("files"));
    QVERIFY(palette.hint().contains(QStringLiteral("@")));
    QVERIFY(palette.note().contains(QStringLiteral("Ничего не найдено")));

    // Префикс — не только режим, но и отсечённый запрос.
    palette.setQuery(QStringLiteral(":42"));
    QCOMPARE(palette.modeName(), QStringLiteral("line"));
    palette.setQuery(QStringLiteral("@send"));
    QCOMPARE(palette.modeName(), QStringLiteral("symbol"));
    palette.setQuery(QStringLiteral("#таймаут"));
    QCOMPARE(palette.modeName(), QStringLiteral("text"));
    QCOMPARE(palette.query(), QStringLiteral("#таймаут"));

    // Пустой запрос возвращает режим файлов: префикса больше нет.
    palette.setQuery(QString());
    QCOMPARE(palette.modeName(), QStringLiteral("files"));

    // Файл с «префиксным» именем — не повод менять режим: символ должен быть
    // первым, а `a:b` в начале запроса его не даёт.
    palette.setQuery(QStringLiteral("a:b"));
    QCOMPARE(palette.modeName(), QStringLiteral("files"));
    // Подсказка у каждого режима своя — по ней видно, что делает префикс.
    palette.setQuery(QStringLiteral(":"));
    QVERIFY(palette.hint().contains(QStringLiteral("строки")));
    palette.setQuery(QStringLiteral("@"));
    QVERIFY(palette.hint().contains(QStringLiteral("Символ")));
    palette.setQuery(QStringLiteral("#"));
    QVERIFY(palette.hint().contains(QStringLiteral("проект")));
}

void TestFilePalette::fileRowsAndActivation()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/editor")));
    QVERIFY(!writeFile(dir, QStringLiteral("src/editor/CodeEditorItem.cpp"),
                       QByteArrayLiteral("// код\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("src/main.cpp"), QByteArrayLiteral("int main() {}\n"))
                 .isEmpty());

    FileTreeModel tree;
    tree.setRootPath(root);

    FilePaletteModel palette;
    palette.setTree(&tree);

    // Список файлов — у дерева (обход один на проект), палитра его не повторяет.
    palette.setQuery(QStringLiteral("editoritem"));
    QCOMPARE(palette.modeName(), QStringLiteral("files"));
    QCOMPARE(palette.count(), 1);
    QCOMPARE(palette.rows().value(0).toMap().value(QStringLiteral("name")).toString(),
             QStringLiteral("CodeEditorItem.cpp"));
    QVERIFY(palette.note().isEmpty());

    // Enter: путь уходит наружу, строки нет (только открыть).
    QSignalSpy activated(&palette, &FilePaletteModel::activated);
    QVERIFY(activated.isValid());
    palette.activate(0);
    QCOMPARE(activated.count(), 1);
    QCOMPARE(activated.first().at(0).toString(),
             root + QStringLiteral("/src/editor/CodeEditorItem.cpp"));
    QCOMPARE(activated.first().at(1).toInt(), 0);
    // Строки нет — сигнала нет: палитра не откроет чужой файл, если список
    // успел сузиться между показом и Enter.
    palette.activate(5);
    QCOMPARE(activated.count(), 1);

    palette.setQuery(QStringLiteral("нет-такого-файла"));
    QCOMPARE(palette.count(), 0);
    QVERIFY(palette.note().contains(QStringLiteral("Ничего не найдено")));
}

void TestFilePalette::lineModeMovesToLine()
{
    FilePaletteModel palette;
    // Активного файла нет — переходить некуда, и это сказано словами.
    palette.setQuery(QStringLiteral(":"));
    QCOMPARE(palette.count(), 0);
    QVERIFY(palette.note().contains(QStringLiteral("Активного файла нет")));

    palette.setActivePath(QStringLiteral("/tmp/project/src/main.cpp"));
    palette.setQuery(QStringLiteral(":"));
    QVERIFY(palette.note().contains(QStringLiteral("main.cpp")));

    // Число — одна строка списка: имя, файл и номер для перехода.
    palette.setQuery(QStringLiteral(":42"));
    QCOMPARE(palette.count(), 1);
    const QVariantMap row = palette.rows().value(0).toMap();
    QCOMPARE(row.value(QStringLiteral("name")).toString(), QStringLiteral("Строка 42"));
    QCOMPARE(row.value(QStringLiteral("dir")).toString(), QStringLiteral("main.cpp"));
    QCOMPARE(row.value(QStringLiteral("line")).toInt(), 42);
    QCOMPARE(row.value(QStringLiteral("path")).toString(),
             QStringLiteral("/tmp/project/src/main.cpp"));

    QSignalSpy activated(&palette, &FilePaletteModel::activated);
    palette.activate(0);
    QCOMPARE(activated.count(), 1);
    QCOMPARE(activated.first().at(1).toInt(), 42);

    // Не число — подсказка вместо строки, и Enter ничего не сделает.
    palette.setQuery(QStringLiteral(":abc"));
    QCOMPARE(palette.count(), 0);
    QVERIFY(palette.note().contains(QStringLiteral("число")));
    palette.setQuery(QStringLiteral(":0"));
    QCOMPARE(palette.count(), 0);
}

void TestFilePalette::symbolsFilterLocallyAndServerWins()
{
    FilePaletteModel palette;
    const QString path = QStringLiteral("/tmp/project/src/main.cpp");
    palette.setActivePath(path);

    // Вход в режим @ просит карту файла — один раз, а не на каждую букву.
    QSignalSpy needed(&palette, &FilePaletteModel::symbolsNeeded);
    QVERIFY(needed.isValid());
    palette.setQuery(QStringLiteral("@"));
    QCOMPARE(needed.count(), 1);
    QCOMPARE(needed.first().first().toString(), path);
    // Карты ещё нет — палитра говорит, что ждёт, а не «ничего не найдено».
    QCOMPARE(palette.count(), 0);
    QVERIFY(palette.busy());
    QVERIFY(palette.note().contains(QStringLiteral("Ждём")));

    // Своя карта (Skeleton): имена и строки с нуля, как их отдаёт разбор.
    QVariantList local;
    QVariantMap send;
    send.insert(QStringLiteral("name"), QStringLiteral("send"));
    send.insert(QStringLiteral("container"), QStringLiteral("ChatController"));
    send.insert(QStringLiteral("line"), 41);
    local.append(send);
    QVariantMap close;
    close.insert(QStringLiteral("name"), QStringLiteral("close"));
    close.insert(QStringLiteral("container"), QStringLiteral("ChatController"));
    close.insert(QStringLiteral("line"), 7);
    local.append(close);
    palette.applySymbols(local, false);

    QCOMPARE(palette.count(), 2);
    QVERIFY(!palette.busy());
    // Строки сервера и Skeleton считаются с нуля, а gotoLine — с единицы.
    QCOMPARE(palette.rows().value(0).toMap().value(QStringLiteral("line")).toInt(), 42);
    QCOMPARE(palette.rows().value(0).toMap().value(QStringLiteral("dir")).toString(),
             QStringLiteral("ChatController"));

    // Набор после @ фильтрует уже полученную карту — сервер не дёргается.
    palette.setQuery(QStringLiteral("@clo"));
    QCOMPARE(needed.count(), 1);
    QCOMPARE(palette.count(), 1);
    QCOMPARE(palette.rows().value(0).toMap().value(QStringLiteral("name")).toString(),
             QStringLiteral("close"));

    // Совпадение по контейнеру: «@Chat» находит оба символа.
    palette.setQuery(QStringLiteral("@chat"));
    QCOMPARE(palette.count(), 2);

    // Ответ сервера заменяет свою карту и приносит вид символа.
    QVariantList server;
    QVariantMap method;
    method.insert(QStringLiteral("name"), QStringLiteral("send"));
    method.insert(QStringLiteral("container"), QStringLiteral("ChatController"));
    method.insert(QStringLiteral("kindName"), QStringLiteral("метод"));
    method.insert(QStringLiteral("line"), 41);
    server.append(method);
    palette.setQuery(QStringLiteral("@send"));
    palette.applySymbols(server, true);
    QCOMPARE(palette.count(), 1);
    QCOMPARE(palette.rows().value(0).toMap().value(QStringLiteral("dir")).toString(),
             QStringLiteral("ChatController · метод"));

    // Своя карта, пришедшая после ответа сервера, уже не подменяет точную.
    palette.applySymbols(local, false);
    QCOMPARE(palette.count(), 1);
    QCOMPARE(palette.rows().value(0).toMap().value(QStringLiteral("dir")).toString(),
             QStringLiteral("ChatController · метод"));

    // Пустой ответ сервера не стирает уже собранную карту: индекс сервера
    // может быть ещё холодным, а символы в файле есть.
    palette.applySymbols(QVariantList{}, true);
    QCOMPARE(palette.count(), 1);
    QVERIFY(!palette.busy());

    // Смена активного файла сбрасывает карту: чужие символы не остаются.
    palette.setActivePath(QStringLiteral("/tmp/project/src/other.cpp"));
    QCOMPARE(needed.count(), 2);
    QCOMPARE(needed.last().first().toString(), QStringLiteral("/tmp/project/src/other.cpp"));
    QCOMPARE(palette.count(), 0);
    QVERIFY(palette.busy());

    // А здесь своей карты нет — пустой ответ сервера и есть «не нашёл».
    palette.applySymbols(QVariantList{}, true);
    QCOMPARE(palette.count(), 0);
    QVERIFY(!palette.busy());
    QVERIFY(palette.note().contains(QStringLiteral("не нашёл")));
}

void TestFilePalette::textModeSearchesProject()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int alpha;\nint beta;\n"))
                 .isEmpty());
    QVERIFY(
        !writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("// alpha here\n")).isEmpty());

    ProjectIndex::invalidate();
    ProjectSearchModel search;
    search.setRootPath(dir.path());

    FilePaletteModel palette;
    palette.setSearch(&search);

    // Пустой `#` — приглашение, а не поиск по всему проекту.
    palette.setQuery(QStringLiteral("#"));
    QCOMPARE(palette.count(), 0);
    QVERIFY(palette.note().contains(QStringLiteral("Наберите")));

    // Запрос уходит в модель с паузой: строки появляются, когда ответил индекс.
    palette.setQuery(QStringLiteral("#alpha"));
    QTRY_COMPARE_WITH_TIMEOUT(palette.count(), 2, 10000);
    QCOMPARE(palette.modeName(), QStringLiteral("text"));
    // Порядок строк даёт индекс (он не алфавитный), поэтому ищем свою: подпись
    // строки — «файл:строка», ею же различаются одинаковые тексты.
    int row = -1;
    for (int i = 0; i < palette.count(); ++i) {
        if (palette.rows().value(i).toMap().value(QStringLiteral("dir")).toString() ==
            QStringLiteral("a.cpp:1")) {
            row = i;
            break;
        }
    }
    QVERIFY2(row >= 0, "среди строк поиска нет a.cpp:1");
    const QVariantMap hit = palette.rows().value(row).toMap();
    QCOMPARE(hit.value(QStringLiteral("name")).toString(), QStringLiteral("int alpha;"));
    QCOMPARE(hit.value(QStringLiteral("line")).toInt(), 1);
    QCOMPARE(hit.value(QStringLiteral("path")).toString(),
             QFileInfo(dir.filePath(QStringLiteral("a.cpp"))).absoluteFilePath());

    // Enter ведёт на строку совпадения: номер из индекса уже с единицы.
    QSignalSpy activated(&palette, &FilePaletteModel::activated);
    palette.activate(row);
    QCOMPARE(activated.count(), 1);
    QCOMPARE(activated.first().at(1).toInt(), 1);
    QCOMPARE(activated.first().at(0).toString(),
             QFileInfo(dir.filePath(QStringLiteral("a.cpp"))).absoluteFilePath());

    // Ничего не нашлось — своя подпись, а не пустой список без слов.
    // Ждём именно итог поиска: сразу после набора список уже пуст (строки
    // прошлого запроса сброшены), но ответа ещё нет — «Ищем…», а не «не нашли».
    palette.setQuery(QStringLiteral("#щщщ"));
    QVERIFY(palette.note().contains(QStringLiteral("Ищем")));
    QTRY_VERIFY_WITH_TIMEOUT(palette.note().contains(QStringLiteral("Ничего не найдено")), 10000);
    QCOMPARE(palette.count(), 0);
    ProjectIndex::invalidate();
}

void TestFilePalette::resetClearsState()
{
    FilePaletteModel palette;
    palette.setActivePath(QStringLiteral("/tmp/project/src/main.cpp"));
    palette.setQuery(QStringLiteral("@send"));

    QVariantList local;
    QVariantMap send;
    send.insert(QStringLiteral("name"), QStringLiteral("send"));
    send.insert(QStringLiteral("line"), 41);
    local.append(send);
    palette.applySymbols(local, false);
    QCOMPARE(palette.count(), 1);

    // Открытие палитры начинается с целого списка: прежний запрос и карта
    // прежнего файла не напоминают о себе.
    QSignalSpy needed(&palette, &FilePaletteModel::symbolsNeeded);
    palette.reset();
    QCOMPARE(palette.query(), QString());
    QCOMPARE(palette.modeName(), QStringLiteral("files"));
    QVERIFY(palette.note().contains(QStringLiteral("Ничего не найдено")));

    // Карта сброшена: вход в @ спросит файл заново.
    palette.setQuery(QStringLiteral("@"));
    QCOMPARE(needed.count(), 1);
    QCOMPARE(palette.count(), 0);
}

// Попап палитры: строки берёт у модели, а выбор отдаёт сигналом chosen — файл
// открывает Main.qml. Проверяется связка «поле → список → activate → chosen»,
// которую иначе видно только глазами.
void TestFilePalette::paletteViewChoosesRow()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("src/editor")));
    QVERIFY(!writeFile(dir, QStringLiteral("src/editor/CodeEditorItem.cpp"),
                       QByteArrayLiteral("// код\n"))
                 .isEmpty());

    FileTreeModel tree;
    tree.setRootPath(dir.path());
    FilePaletteModel model;
    model.setTree(&tree);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 400; height: 300\n"
                                        "    visible: true\n"
                                        "    FilePalette { id: palette }\n"
                                        "    property alias paletteAlias: palette\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> window(component.create());
    QVERIFY2(window, qPrintable(component.errorString()));

    QObject *palette = window->property("paletteAlias").value<QObject *>();
    QVERIFY(palette);
    palette->setProperty("model", QVariant::fromValue(static_cast<QObject *>(&model)));

    QSignalSpy chosen(palette, SIGNAL(chosen(QString, int)));
    QVERIFY(chosen.isValid());
    // Открытие — пустой запрос: прошлый поиск не напоминает о себе.
    QVERIFY(QMetaObject::invokeMethod(palette, "open"));
    QCOMPARE(palette->property("visible").toBool(), true);
    QCOMPARE(model.query(), QString());

    // Поле запроса — единственное с подсказкой модели (в режиме файлов она
    // рассказывает про префиксы).
    QObject *field = nullptr;
    for (QObject *child : palette->findChildren<QObject *>()) {
        if (child->property("placeholderText").isValid()) {
            field = child;
            break;
        }
    }
    QVERIFY2(field, "в палитре нет поля запроса");
    QCOMPARE(field->property("placeholderText").toString(), model.hint());

    // Набор в поле — запрос модели, Enter — выбор строки.
    field->setProperty("text", QStringLiteral("editoritem"));
    QCOMPARE(model.count(), 1);
    QVERIFY(QMetaObject::invokeMethod(palette, "accept"));
    QCOMPARE(chosen.count(), 1);
    QCOMPARE(chosen.first().at(0).toString(),
             QFileInfo(dir.filePath(QStringLiteral("src/editor/CodeEditorItem.cpp")))
                 .absoluteFilePath());
    QCOMPARE(chosen.first().at(1).toInt(), 0);
    // Палитра закрыта: попап поверх окна после выбора не висит.
    QCOMPARE(palette->property("visible").toBool(), false);
}

// История сессии: «недавние» (MRU без удаления) и «закрытые» (стек с местом
// каретки). Проверяется без окна: строки, потолки, повторы и подписи — то, что
// иначе видно только щелчками по меню.
class TestRecentFiles : public QObject
{
    Q_OBJECT

private slots:
    void recentMovesToFrontWithoutRepeats();
    void recentFilterAndNotes();
    void closedStackKeepsPlace();
    void openingForgetsClosed();
    void forgetDropsPathEverywhere();
    void documentRemembersCaret();
    void popupChoosesRecentFile();
};

void TestRecentFiles::recentMovesToFrontWithoutRepeats()
{
    RecentFilesModel recent;
    // Пустая история говорит словами, а не пустым списком без объяснений.
    QCOMPARE(recent.count(), 0);
    QVERIFY(recent.note().contains(QStringLiteral("Недавних файлов нет")));

    recent.noteOpened(QStringLiteral("/tmp/project/a.cpp"));
    recent.noteOpened(QStringLiteral("/tmp/project/b.cpp"));
    QCOMPARE(recent.count(), 2);
    // Свежий — сверху: к нему и возвращаются чаще.
    QCOMPARE(recent.rowAt(0).value(QStringLiteral("name")).toString(), QStringLiteral("b.cpp"));

    // Повторное открытие не плодит строку, а поднимает существующую.
    recent.noteOpened(QStringLiteral("/tmp/project/a.cpp"));
    QCOMPARE(recent.count(), 2);
    QCOMPARE(recent.rowAt(0).value(QStringLiteral("name")).toString(), QStringLiteral("a.cpp"));

    // Вкладка без файла: пути нет — запоминать нечего, строка не появляется.
    recent.noteOpened(QString());
    QCOMPARE(recent.count(), 2);

    // Потолок: список без конца бесполезен, а память растёт.
    for (int i = 0; i < RecentFilesModel::kMaxRecent + 5; ++i)
        recent.noteOpened(QStringLiteral("/tmp/project/file%1.cpp").arg(i));
    QCOMPARE(recent.count(), RecentFilesModel::kMaxRecent);
    // Старейший вытеснен, свежий — наверху.
    QCOMPARE(recent.rowAt(0).value(QStringLiteral("name")).toString(),
             QStringLiteral("file%1.cpp").arg(RecentFilesModel::kMaxRecent + 4));
}

void TestRecentFiles::recentFilterAndNotes()
{
    RecentFilesModel recent;
    recent.noteOpened(QStringLiteral("/tmp/project/src/app/FilePaletteModel.cpp"));
    recent.noteOpened(QStringLiteral("/tmp/project/tests/chui_tests.cpp"));

    // Фильтр — по пути целиком: «src/app» находит папку, а не имя файла.
    recent.setQuery(QStringLiteral("src/app"));
    QCOMPARE(recent.count(), 1);
    QVERIFY(recent.hint().contains(QStringLiteral("недавним")));
    QVERIFY(recent.note().isEmpty());

    // Регистр не важен — как в палитрах.
    recent.setQuery(QStringLiteral("CHUI_TESTS"));
    QCOMPARE(recent.count(), 1);

    recent.setQuery(QStringLiteral("щщщ"));
    QCOMPARE(recent.count(), 0);
    QVERIFY(recent.note().contains(QStringLiteral("Ничего не найдено")));

    // Открытие попапа начинается с целого списка.
    recent.reset();
    QCOMPARE(recent.query(), QString());
    QCOMPARE(recent.count(), 2);
    QVERIFY(recent.hint().contains(QStringLiteral("Недавние")));
}

void TestRecentFiles::closedStackKeepsPlace()
{
    RecentFilesModel recent;
    // Закрывать было нечего — пустая карта, а не мнимая вкладка.
    QCOMPARE(recent.closedCount(), 0);
    QVERIFY(recent.takeClosed().isEmpty());

    recent.noteOpened(QStringLiteral("/tmp/project/a.cpp"));
    recent.noteOpened(QStringLiteral("/tmp/project/b.cpp"));
    recent.noteClosed(QStringLiteral("/tmp/project/a.cpp"), 40, 7);

    QCOMPARE(recent.closedCount(), 1);
    QVariantMap entry = recent.takeClosed();
    QCOMPARE(entry.value(QStringLiteral("path")).toString(), QStringLiteral("/tmp/project/a.cpp"));
    // Место каретки — строка и столбец: оно и восстанавливается.
    QCOMPARE(entry.value(QStringLiteral("line")).toInt(), 40);
    QCOMPARE(entry.value(QStringLiteral("column")).toInt(), 7);
    // Верхушку сняли — стек пуст, второй раз то же не вернётся.
    QCOMPARE(recent.closedCount(), 0);
    QVERIFY(recent.takeClosed().isEmpty());

    // Вкладка без файла не запоминается: возвращать нечего.
    recent.noteClosed(QString(), 10, 1);
    QCOMPARE(recent.closedCount(), 0);

    // Стек: последняя закрытая возвращается первой.
    recent.noteClosed(QStringLiteral("/tmp/project/a.cpp"), 3, 1);
    recent.noteClosed(QStringLiteral("/tmp/project/b.cpp"), 9, 2);
    QCOMPARE(recent.takeClosed().value(QStringLiteral("path")).toString(),
             QStringLiteral("/tmp/project/b.cpp"));

    // Дважды один путь в стеке не нужен: закрыли, открыли, закрыли — важно
    // последнее место.
    recent.noteClosed(QStringLiteral("/tmp/project/a.cpp"), 11, 4);
    recent.noteClosed(QStringLiteral("/tmp/project/a.cpp"), 12, 5);
    QCOMPARE(recent.closedCount(), 1);
    QCOMPARE(recent.takeClosed().value(QStringLiteral("line")).toInt(), 12);

    // Потолок стека: старые закрытия никто уже не вернёт.
    for (int i = 0; i < RecentFilesModel::kMaxClosed + 3; ++i)
        recent.noteClosed(QStringLiteral("/tmp/project/f%1.cpp").arg(i), 1, 1);
    QCOMPARE(recent.closedCount(), RecentFilesModel::kMaxClosed);
    QCOMPARE(recent.takeClosed().value(QStringLiteral("path")).toString(),
             QStringLiteral("/tmp/project/f%1.cpp").arg(RecentFilesModel::kMaxClosed + 2));
}

void TestRecentFiles::openingForgetsClosed()
{
    RecentFilesModel recent;
    const QString path = QStringLiteral("/tmp/project/a.cpp");
    recent.noteOpened(path);
    recent.noteClosed(path, 20, 3);
    QCOMPARE(recent.closedCount(), 1);

    // Файл открыли сами — закрытым он больше не числится, иначе «вернуть»
    // просто переключило бы на уже открытую вкладку.
    recent.noteOpened(path);
    QCOMPARE(recent.closedCount(), 0);
    // Место при этом не теряется: в списке недавних видно, где файл закрыли.
    QCOMPARE(recent.count(), 1);
    QCOMPARE(recent.rowAt(0).value(QStringLiteral("line")).toInt(), 20);
    QVERIFY(recent.rowAt(0)
                .value(QStringLiteral("dir"))
                .toString()
                .contains(QStringLiteral("строка 20")));

    QSignalSpy activated(&recent, &RecentFilesModel::activated);
    QVERIFY(activated.isValid());
    recent.activate(0);
    QCOMPARE(activated.count(), 1);
    QCOMPARE(activated.first().at(0).toString(), path);
    QCOMPARE(activated.first().at(1).toInt(), 20);
    // Строки нет — сигнала нет: попап не откроет чужой файл.
    recent.activate(5);
    QCOMPARE(activated.count(), 1);
}

void TestRecentFiles::forgetDropsPathEverywhere()
{
    RecentFilesModel recent;
    recent.noteOpened(QStringLiteral("/tmp/project/a.cpp"));
    recent.noteOpened(QStringLiteral("/tmp/project/b.cpp"));
    recent.noteClosed(QStringLiteral("/tmp/project/a.cpp"), 5, 1);

    // Файл удалили или он не открылся: строка и стек ведут в никуда.
    recent.forget(QStringLiteral("/tmp/project/a.cpp"));
    QCOMPARE(recent.count(), 1);
    QCOMPARE(recent.rowAt(0).value(QStringLiteral("name")).toString(), QStringLiteral("b.cpp"));
    QCOMPARE(recent.closedCount(), 0);
    // Чужой и пустой путь ничего не ломают.
    recent.forget(QStringLiteral("/tmp/project/zzz.cpp"));
    recent.forget(QString());
    QCOMPARE(recent.count(), 1);
}

void TestRecentFiles::documentRemembersCaret()
{
    CodeDocument document;
    document.setFileContent(QString(), QStringLiteral("int a;\nint b;\n"));
    // Вкладку ещё не показывали — места нет, и придумывать его не надо.
    QCOMPARE(document.caretLine(), 0);
    QCOMPARE(document.caretColumn(), 0);

    document.noteCaret(2, 4);
    QCOMPARE(document.caretLine(), 2);
    QCOMPARE(document.caretColumn(), 4);
    // «Место каретки» — состояние вида: файл от него не становится изменённым.
    QVERIFY(!document.isModified());

    // Отрицательное — то же «не знаем».
    document.noteCaret(-3, -1);
    QCOMPARE(document.caretLine(), 0);
    QCOMPARE(document.caretColumn(), 0);

    // Перечитывание и правка текста места не сбрасывают: оно про вкладку, а не
    // про содержимое.
    document.noteCaret(7, 2);
    document.setContents(QStringLiteral("int c;\n"));
    QCOMPARE(document.caretLine(), 7);
}

// Попап у недавних тот же, что у палитры файлов: проверяется связка
// «поле → список → activate → chosen» и собственный objectName — иначе два
// попапа спорили бы в смоук-проверке вёрстки.
void TestRecentFiles::popupChoosesRecentFile()
{
    RecentFilesModel model;
    model.noteOpened(QStringLiteral("/tmp/project/src/app/RecentFilesModel.cpp"));
    model.noteOpened(QStringLiteral("/tmp/project/src/main.cpp"));
    model.noteClosed(QStringLiteral("/tmp/project/src/main.cpp"), 30, 7);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(
        QByteArrayLiteral("import QtQuick\n"
                          "import ChuiIde\n"
                          "Window {\n"
                          "    width: 400; height: 300\n"
                          "    visible: true\n"
                          "    FilePalette { id: palette; namePrefix: \"recentPalette\" }\n"
                          "    property alias paletteAlias: palette\n"
                          "}\n"),
        QUrl());
    QScopedPointer<QObject> window(component.create());
    QVERIFY2(window, qPrintable(component.errorString()));

    QObject *palette = window->property("paletteAlias").value<QObject *>();
    QVERIFY(palette);
    palette->setProperty("model", QVariant::fromValue(static_cast<QObject *>(&model)));
    // Свой префикс имени: два попапа на одном objectName неразличимы.
    QCOMPARE(palette->property("objectName").toString(), QStringLiteral("recentPalette"));

    QSignalSpy chosen(palette, SIGNAL(chosen(QString, int)));
    QVERIFY(chosen.isValid());
    // Открытие — пустой запрос и целый список.
    model.setQuery(QStringLiteral("main"));
    QVERIFY(QMetaObject::invokeMethod(palette, "open"));
    QCOMPARE(model.query(), QString());
    QCOMPARE(model.count(), 2);

    QObject *field = nullptr;
    for (QObject *child : palette->findChildren<QObject *>()) {
        if (child->property("placeholderText").isValid()) {
            field = child;
            break;
        }
    }
    QVERIFY2(field, "в попапе нет поля запроса");
    QCOMPARE(field->property("placeholderText").toString(), model.hint());

    // Набор в поле — запрос модели, Enter — выбор строки с местом каретки.
    field->setProperty("text", QStringLiteral("main.cpp"));
    QCOMPARE(model.count(), 1);
    QVERIFY(QMetaObject::invokeMethod(palette, "accept"));
    QCOMPARE(chosen.count(), 1);
    QCOMPARE(chosen.first().at(0).toString(), QStringLiteral("/tmp/project/src/main.cpp"));
    QCOMPARE(chosen.first().at(1).toInt(), 30);
    QCOMPARE(palette->property("visible").toBool(), false);
}

// Файл настроек узла: восемь узлов (editor.ini, lsp.ini, python.ini, ai.ini,
// terminal.ini, tree.json, find.json, session.json) держат одно правило — путь
// в каталоге конфигурации, а переменная окружения перебивает его целиком.
// На этом стоит вся изоляция тестов от боевых настроек.
class TestSettingsFile : public QObject
{
    Q_OBJECT

private slots:
    void environmentOverridesPath();
    void emptyEnvironmentFallsBackToConfigDir();
    void prepareDirectoryCreatesParents();
    void prepareDirectoryReportsFailure();
    void commitWritesIni();
    void commitReportsRefusal();
};

void TestSettingsFile::environmentOverridesPath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString own = dir.filePath(QStringLiteral("own.ini"));

    // Имя переменной своё, не из рабочих: CHUI_EDITOR_INI уже занят main().
    // Значение берётся как есть — имя файла из аргумента не приклеивается.
    qputenv("CHUI_SETTINGSFILE_INI", QFile::encodeName(own));
    QCOMPARE(SettingsFile::path("CHUI_SETTINGSFILE_INI", QStringLiteral("editor.ini")), own);
    qunsetenv("CHUI_SETTINGSFILE_INI");
}

void TestSettingsFile::emptyEnvironmentFallsBackToConfigDir()
{
    // Пустая переменная — то же, что незаданная: иначе «CHUI_EDITOR_INI=» в
    // окружении увёл бы настройки в файл с именем каталог плюс «/».
    qputenv("CHUI_SETTINGSFILE_INI", QByteArray());
    const QString path = SettingsFile::path("CHUI_SETTINGSFILE_INI", QStringLiteral("editor.ini"));
    qunsetenv("CHUI_SETTINGSFILE_INI");

    QCOMPARE(QFileInfo(path).fileName(), QStringLiteral("editor.ini"));
    QCOMPARE(QFileInfo(path).absolutePath(),
             QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation));
}

void TestSettingsFile::prepareDirectoryCreatesParents()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).filePath(QStringLiteral("a/b/settings.ini"));

    // Вложенных каталогов ещё нет — создаются вместе с родителями.
    QString error;
    QVERIFY(SettingsFile::prepareDirectory(path, &error));
    QVERIFY(error.isEmpty());
    QVERIFY(QDir(QFileInfo(path).absolutePath()).exists());

    // Готовый каталог — не ошибка: сохранение второй раз идёт тем же путём.
    QVERIFY(SettingsFile::prepareDirectory(path, &error));
    QVERIFY(error.isEmpty());
}

void TestSettingsFile::prepareDirectoryReportsFailure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // На месте каталога лежит файл — mkpath откажет при любых правах.
    const QString blocker = writeFile(dir, QStringLiteral("файл"), QByteArrayLiteral("x"));
    QVERIFY(!blocker.isEmpty());

    const QString path = blocker + QStringLiteral("/внутри/settings.ini");
    QString error;
    QVERIFY(!SettingsFile::prepareDirectory(path, &error));
    QVERIFY2(error.contains(QStringLiteral("каталог")), qPrintable(error));

    // nullptr вместо строки — тот же отказ, без падения: ai.ini пишется молча.
    QVERIFY(!SettingsFile::prepareDirectory(path, nullptr));
}

void TestSettingsFile::commitWritesIni()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("editor.ini"));

    {
        QSettings ini(path, QSettings::IniFormat);
        ini.beginGroup(QStringLiteral("editor"));
        ini.setValue(QStringLiteral("fontSize"), 14);
        ini.endGroup();

        QString error;
        QVERIFY(SettingsFile::commit(ini, path, &error));
        QVERIFY(error.isEmpty());
    }

    // Запись видна на диске сразу после commit(), без второго sync().
    QSettings reread(path, QSettings::IniFormat);
    QCOMPARE(reread.value(QStringLiteral("editor/fontSize")).toInt(), 14);
}

void TestSettingsFile::commitReportsRefusal()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    // Вместо файла — каталог: запись откажет при любых правах, в том числе у
    // root (права на чужой файл проверять тестом было бы нельзя).
    const QString path = dir.path();
    QSettings ini(path, QSettings::IniFormat);
    ini.setValue(QStringLiteral("key"), QStringLiteral("value"));

    QString error;
    QVERIFY(!SettingsFile::commit(ini, path, &error));
    QVERIFY(error.contains(path));
}

// Раскладка окна (layout.ini): какие панели спрятаны флажками в шапке.
// Проверяется без окна — здесь только файл и три bool.
class TestLayoutState : public QObject
{
    Q_OBJECT

private slots:
    void missingFileMeansAllPanelsVisible();
    void roundTripKeepsHiddenPanels();
    void brokenFileReadsAsAllVisible();
};

// Первый запуск: файла ещё нет — проводник, редактор и чат на месте.
void TestLayoutState::missingFileMeansAllPanelsVisible()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("layout.ini"));
    qputenv("CHUI_LAYOUT_INI", path.toUtf8());
    QVERIFY(!QFile::exists(path));

    const LayoutState::Panels panels = LayoutState::load();
    QVERIFY(panels.explorer);
    QVERIFY(panels.editor);
    QVERIFY(panels.chat);

    qunsetenv("CHUI_LAYOUT_INI");
}

// Спрятанный проводник и чат остаются спрятанными после перезапуска:
// ровно это обещают флажки в шапке.
void TestLayoutState::roundTripKeepsHiddenPanels()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("layout.ini"));
    qputenv("CHUI_LAYOUT_INI", path.toUtf8());

    LayoutState::Panels hidden;
    hidden.explorer = false;
    hidden.editor = true;
    hidden.chat = false;
    QString error;
    QVERIFY2(LayoutState::save(hidden, &error), qPrintable(error));
    QVERIFY(QFile::exists(path));

    const LayoutState::Panels read = LayoutState::load();
    QCOMPARE(read.explorer, false);
    QCOMPARE(read.editor, true);
    QCOMPARE(read.chat, false);

    // Обратная запись «всё видно» снимает спрятанное: ключи не залипают.
    LayoutState::Panels shown;
    QVERIFY(LayoutState::save(shown));
    const LayoutState::Panels again = LayoutState::load();
    QVERIFY(again.explorer);
    QVERIFY(again.editor);
    QVERIFY(again.chat);

    qunsetenv("CHUI_LAYOUT_INI");
}

// Битый файл — «всё на месте», а не «всё спрятано»: пустое окно вместо
// рабочей области человек не поймёт, а перепутанный ключ — поправит.
void TestLayoutState::brokenFileReadsAsAllVisible()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("layout.ini"));
    qputenv("CHUI_LAYOUT_INI", path.toUtf8());

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("[panels]\nexplorer=может быть\neditor\nchat=???\n");
    file.close();

    const LayoutState::Panels panels = LayoutState::load();
    QVERIFY(panels.explorer);
    QVERIFY(panels.editor);
    QVERIFY(panels.chat);

    qunsetenv("CHUI_LAYOUT_INI");
}

// Недавние проекты: строки подменю «Проект». Правило MRU и файл
// recent-projects.json проверяются без окна — контроллер только держит список
// в памяти и зовёт touch.
class TestRecentProjects : public QObject
{
    Q_OBJECT

private slots:
    void touchMovesToFrontWithoutRepeats();
    void touchCapsEntries();
    void touchIgnoresEmptyRoot();
    void writesAndReadsFile();
    void loadDropsMissingFolders();
    void brokenAndForeignFileIsEmptyList();
};

void TestRecentProjects::touchMovesToFrontWithoutRepeats()
{
    const QStringList before{QStringLiteral("/work/beta"), QStringLiteral("/work/alpha")};
    // Повтор не делает из одного проекта двух: хвостовой «/» и лишняя «/»
    // в пути разбираются до сравнения.
    QCOMPARE(RecentProjects::touch(before, QStringLiteral("/work/beta/")),
             (QStringList{QStringLiteral("/work/beta"), QStringLiteral("/work/alpha")}));
    // Новый путь встаёт первым, прежние сдвигаются, порядок их не меняется.
    QCOMPARE(RecentProjects::touch(before, QStringLiteral("/work/gamma")),
             (QStringList{QStringLiteral("/work/gamma"), QStringLiteral("/work/beta"),
                          QStringLiteral("/work/alpha")}));
}

void TestRecentProjects::touchCapsEntries()
{
    QStringList paths;
    for (int i = 0; i < RecentProjects::kMaxEntries + 3; ++i)
        paths.append(QStringLiteral("/work/p%1").arg(i));

    const QStringList capped = RecentProjects::touch(paths, QStringLiteral("/work/fresh"));
    QCOMPARE(capped.size(), RecentProjects::kMaxEntries);
    QCOMPARE(capped.first(), QStringLiteral("/work/fresh"));
    // Отрезан хвост, а не середина: в списке самые свежие из прежних.
    QCOMPARE(capped.last(), QStringLiteral("/work/p8"));
}

void TestRecentProjects::touchIgnoresEmptyRoot()
{
    const QStringList paths{QStringLiteral("/work/one")};
    QCOMPARE(RecentProjects::touch(paths, QString()), paths);
}

void TestRecentProjects::writesAndReadsFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    qputenv("CHUI_RECENT_PROJECTS_JSON",
            dir.filePath(QStringLiteral("recent-projects.json")).toUtf8());

    // Файла ещё нет — истории нет, а не ошибка чтения.
    QVERIFY(RecentProjects::load().isEmpty());

    const QString first = dir.filePath(QStringLiteral("one"));
    const QString second = dir.filePath(QStringLiteral("two"));
    QVERIFY(QDir().mkpath(first));
    QVERIFY(QDir().mkpath(second));

    const QStringList written = RecentProjects::touch({second}, first);
    QVERIFY(RecentProjects::save(written));
    QCOMPARE(RecentProjects::load(), written);

    // История перезаписывается целиком: это список недавних, а не журнал.
    QVERIFY(RecentProjects::save({first}));
    QCOMPARE(RecentProjects::load(), QStringList{first});

    qunsetenv("CHUI_RECENT_PROJECTS_JSON");
}

void TestRecentProjects::loadDropsMissingFolders()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    qputenv("CHUI_RECENT_PROJECTS_JSON",
            dir.filePath(QStringLiteral("recent-projects.json")).toUtf8());

    const QString alive = dir.filePath(QStringLiteral("alive"));
    QVERIFY(QDir().mkpath(alive));
    const QString gone = dir.filePath(QStringLiteral("gone"));

    // Запись об удалённой папке в файле остаётся, а в списке её нет: в меню
    // это была бы строка, которая всё равно откажет «папки нет».
    QVERIFY(RecentProjects::save(QStringList{gone, alive}));
    QCOMPARE(RecentProjects::load(), QStringList{alive});

    qunsetenv("CHUI_RECENT_PROJECTS_JSON");
}

void TestRecentProjects::brokenAndForeignFileIsEmptyList()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("recent-projects.json"));
    qputenv("CHUI_RECENT_PROJECTS_JSON", path.toUtf8());

    auto writeFile = [&path](const QByteArray &bytes) {
        QFile out(path);
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write(bytes);
        out.close();
    };

    writeFile("{не json");
    QString error;
    QVERIFY(RecentProjects::load(&error).isEmpty());
    QVERIFY(!error.isEmpty());

    // Чужая версия формата — не наша история: показать в меню неизвестно что
    // хуже, чем не показать ничего.
    writeFile(R"({"version": 99, "projects": ["/work/a"]})");
    error.clear();
    QVERIFY(RecentProjects::load(&error).isEmpty());
    QVERIFY(error.contains(QStringLiteral("99")));

    qunsetenv("CHUI_RECENT_PROJECTS_JSON");
}

// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestFindHistory(int argc, char **argv)
{
    TestFindHistory test;
    return QTest::qExec(&test, argc, argv);
}

int runTestFileIcons(int argc, char **argv)
{
    TestFileIcons test;
    return QTest::qExec(&test, argc, argv);
}

int runTestToolIcons(int argc, char **argv)
{
    TestToolIcons test;
    return QTest::qExec(&test, argc, argv);
}

int runTestPython(int argc, char **argv)
{
    TestPython test;
    return QTest::qExec(&test, argc, argv);
}

int runTestNodeRunner(int argc, char **argv)
{
    TestNodeRunner test;
    return QTest::qExec(&test, argc, argv);
}

int runTestCommandRegistry(int argc, char **argv)
{
    TestCommandRegistry test;
    return QTest::qExec(&test, argc, argv);
}

int runTestFilePalette(int argc, char **argv)
{
    TestFilePalette test;
    return QTest::qExec(&test, argc, argv);
}

int runTestRecentFiles(int argc, char **argv)
{
    TestRecentFiles test;
    return QTest::qExec(&test, argc, argv);
}

int runTestRecentProjects(int argc, char **argv)
{
    TestRecentProjects test;
    return QTest::qExec(&test, argc, argv);
}

int runTestSettingsFile(int argc, char **argv)
{
    TestSettingsFile test;
    return QTest::qExec(&test, argc, argv);
}

// Стартовое окно: правила адреса и имени папки, открытие и создание проекта,
// история. Клон зовёт git отдельным процессом — здесь только то, что решается
// до него; окна и сети проверкам не нужно.
class TestStartScreen : public QObject
{
    Q_OBJECT

private slots:
    void init()
    {
        // История — во временный файл: боевой recent-projects.json не трогаем.
        m_dir.reset(new QTemporaryDir);
        QVERIFY(m_dir->isValid());
        qputenv("CHUI_RECENT_PROJECTS_JSON", (m_dir->path() + "/recent.json").toUtf8());
    }

    void cleanup()
    {
        qunsetenv("CHUI_RECENT_PROJECTS_JSON");
        m_dir.reset();
    }

    void repoNameFromUrl()
    {
        QCOMPARE(StartScreen::repoNameFromUrl("https://github.com/user/repo.git"), QString("repo"));
        QCOMPARE(StartScreen::repoNameFromUrl("https://github.com/user/repo/"), QString("repo"));
        QCOMPARE(StartScreen::repoNameFromUrl("git@github.com:user/repo.git"), QString("repo"));
        QCOMPARE(StartScreen::repoNameFromUrl("ssh://git@host/user/tools"), QString("tools"));
        QCOMPARE(StartScreen::repoNameFromUrl(""), QString());
    }

    void checkRepoUrl()
    {
        QVERIFY(!StartScreen::checkRepoUrl("").isEmpty());
        QVERIFY(!StartScreen::checkRepoUrl("   ").isEmpty());
        QVERIFY(!StartScreen::checkRepoUrl("https://github.com/user/repo.git лишнее").isEmpty());
        QVERIFY(!StartScreen::checkRepoUrl("просто слова").isEmpty());
        QVERIFY(StartScreen::checkRepoUrl("https://github.com/user/repo.git").isEmpty());
        QVERIFY(StartScreen::checkRepoUrl("git@github.com:user/repo.git").isEmpty());
        QVERIFY(StartScreen::checkRepoUrl("/srv/git/repo.git").isEmpty());
    }

    void checkFolderName()
    {
        QVERIFY(!StartScreen::checkFolderName("").isEmpty());
        QVERIFY(!StartScreen::checkFolderName(".").isEmpty());
        QVERIFY(!StartScreen::checkFolderName("..").isEmpty());
        QVERIFY(!StartScreen::checkFolderName("a/b").isEmpty());
        QVERIFY(StartScreen::checkFolderName("мой-проект").isEmpty());
    }

    void chooseProjectOpensFolder()
    {
        StartScreen screen;
        QSignalSpy spy(&screen, &StartScreen::projectChosen);
        const QString root = QFileInfo(m_dir->path()).absoluteFilePath();
        screen.chooseProject(root);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toString(), root);
        // Открытый проект — первой строкой истории, и она уже на диске.
        QCOMPARE(screen.recentProjects(), QStringList{root});
        QCOMPARE(RecentProjects::load(), QStringList{root});
    }

    void chooseProjectRejectsMissingFolder()
    {
        StartScreen screen;
        QSignalSpy spy(&screen, &StartScreen::projectChosen);
        screen.chooseProject(m_dir->path() + "/нет-такого");
        QCOMPARE(spy.count(), 0);
        QVERIFY(screen.messageIsError());
        QVERIFY(!screen.message().isEmpty());
    }

    void createProjectMakesFolder()
    {
        StartScreen screen;
        QSignalSpy spy(&screen, &StartScreen::projectChosen);
        const QString parent = m_dir->path();
        screen.createProject(parent, "новый");
        QVERIFY(QFileInfo(parent + "/новый").isDir());
        QCOMPARE(spy.count(), 1);

        // Занятая непустая папка — не молча открыть, а сказать об этом.
        QFile file(parent + "/новый/файл.txt");
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
        file.close();
        StartScreen second;
        QSignalSpy again(&second, &StartScreen::projectChosen);
        second.createProject(parent, "новый");
        QCOMPARE(again.count(), 0);
        QVERIFY(second.messageIsError());
    }

    void forgetRecentDropsRow()
    {
        StartScreen screen;
        const QString root = QFileInfo(m_dir->path()).absoluteFilePath();
        screen.chooseProject(root);
        QCOMPARE(screen.recentProjects().count(), 1);
        screen.forgetRecent(root);
        QVERIFY(screen.recentProjects().isEmpty());
        QVERIFY(RecentProjects::load().isEmpty());
    }

private:
    QScopedPointer<QTemporaryDir> m_dir;
};

int runTestStartScreen(int argc, char **argv)
{
    TestStartScreen test;
    return QTest::qExec(&test, argc, argv);
}

int runTestLayoutState(int argc, char **argv)
{
    TestLayoutState test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "AppTests.moc"
