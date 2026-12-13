// Модели поверх ответов сервера: «Проблемы» (дерево, фильтр, шаг F8),
// «Ссылки», «Определение в просмотре» и карта файла — без сервера и без окна.

#include "TestCommon.h"
#include "TestSupport.h"

using namespace test_support;

// Модель панели «Проблемы»: приход по файлу заменяет его строки, счётчики и
// путь от корня считаются на лету.
class TestDiagnostics : public QObject
{
    Q_OBJECT

private slots:
    void groupsByFileAndCounts();
    void keepsRangeForEditor();
    // Счёт ошибок по файлу — по каноническому пути (проект через ссылку).
    void errorCountFollowsSymlink();
    void codeActionContextIsLspShaped();
    void panelAsksForFixesByRow();
    // Дерево панели: папка → файл → строка, счётчики по ветке и фильтр.
    void groupsByFolderAndFile();
    void filterNarrowsRows();
    void copiesRowText();
    // F8/Shift+F8: курсор по видимым проблемам и переход по кругу.
    void stepsOverVisibleProblems();
    void panelFollowsCurrentProblem();
    void panelGroupsFilterAndCopy();
};

// «Новых ошибок N» в ответе правки считается по одному файлу. Путь записи и
// путь из URI сервера приходят из разных мест: у проекта, открытого через
// ссылку (на macOS /tmp — это /private/tmp), они расходятся, и сверка строкой
// отвечала «ошибок нет», хотя они есть.
void TestDiagnostics::errorCountFollowsSymlink()
{
    QTemporaryDir real;
    QTemporaryDir holder;
    QVERIFY(real.isValid() && holder.isValid());
    const QString file = real.filePath(QStringLiteral("a.cpp"));
    {
        QFile out(file);
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write("int x;\n");
    }
    const QString link = holder.filePath(QStringLiteral("link"));
    if (!QFile::link(real.path(), link))
        QSKIP("символические ссылки не поддерживаются");

    DiagnosticsModel model;
    model.setFileDiagnostics(QDir(link).filePath(QStringLiteral("a.cpp")),
                             {QVariantMap{{QStringLiteral("line"), 0},
                                          {QStringLiteral("character"), 0},
                                          {QStringLiteral("severity"), 1},
                                          {QStringLiteral("message"), QStringLiteral("ошибка")}}});

    // Оба написания пути — один файл: цифра одна и та же.
    QCOMPARE(model.errorCountFor(QDir(link).filePath(QStringLiteral("a.cpp"))), 1);
    QCOMPARE(model.errorCountFor(file), 1);
    // Чужой файл и предупреждение ошибкой не считаются.
    QCOMPARE(model.errorCountFor(real.filePath(QStringLiteral("b.cpp"))), 0);
    model.setFileDiagnostics(real.filePath(QStringLiteral("c.cpp")),
                             {QVariantMap{{QStringLiteral("line"), 0},
                                          {QStringLiteral("character"), 0},
                                          {QStringLiteral("severity"), 2},
                                          {QStringLiteral("message"), QStringLiteral("шум")}}});
    QCOMPARE(model.errorCountFor(real.filePath(QStringLiteral("c.cpp"))), 0);
}

void TestDiagnostics::groupsByFileAndCounts()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QFileInfo(dir.filePath(QStringLiteral("src/a.cpp"))).absoluteFilePath();

    DiagnosticsModel model;
    model.setRootPath(dir.path());

    QVariantMap error;
    error.insert(QStringLiteral("line"), 3);
    error.insert(QStringLiteral("character"), 2);
    error.insert(QStringLiteral("severity"), 1);
    error.insert(QStringLiteral("message"), QStringLiteral("ошибка"));
    error.insert(QStringLiteral("source"), QStringLiteral("clangd"));
    QVariantMap warning = error;
    warning.insert(QStringLiteral("severity"), 2);
    warning.insert(QStringLiteral("message"), QStringLiteral("предупреждение"));

    model.setFileDiagnostics(path, {error, warning});
    QCOMPARE(model.count(), 2);
    QCOMPARE(model.errorCount(), 1);
    QCOMPARE(model.warningCount(), 1);
    // Путь в панели — от корня проекта, а не абсолютный.
    QCOMPARE(model.data(model.index(0, 0), DiagnosticsModel::FileRole).toString(),
             QStringLiteral("src/a.cpp"));
    QCOMPARE(model.data(model.index(0, 0), DiagnosticsModel::SeverityRole).toInt(), 1);
    const QVariantMap info = model.rowInfo(1);
    QCOMPARE(info.value(QStringLiteral("path")).toString(), path);
    QCOMPARE(info.value(QStringLiteral("line")).toInt(), 3);
    QCOMPARE(info.value(QStringLiteral("message")).toString(), QStringLiteral("предупреждение"));

    // Пустой список — файл стал чистым, строки исчезают вместе со счётчиками.
    model.setFileDiagnostics(path, {});
    QCOMPARE(model.count(), 0);
    QCOMPARE(model.errorCount(), 0);
    QVERIFY(model.rowInfo(0).isEmpty());
}

void TestDiagnostics::keepsRangeForEditor()
{
    const QString path = QStringLiteral("/tmp/chui-range/a.cpp");
    DiagnosticsModel model;

    QVariantMap item;
    item.insert(QStringLiteral("line"), 4);
    item.insert(QStringLiteral("character"), 2);
    item.insert(QStringLiteral("endLine"), 4);
    item.insert(QStringLiteral("endCharacter"), 9);
    item.insert(QStringLiteral("severity"), 2);
    item.insert(QStringLiteral("message"), QStringLiteral("мелочь"));
    model.setFileDiagnostics(path, {item});

    // Конец диапазона нужен редактору: без него волна была бы в один символ.
    QCOMPARE(model.data(model.index(0, 0), DiagnosticsModel::EndLineRole).toInt(), 4);
    QCOMPARE(model.data(model.index(0, 0), DiagnosticsModel::EndCharacterRole).toInt(), 9);

    // Тот, кто открыл файл позже прихода диагностики, берёт её отсюда.
    const QVariantList stored = model.diagnosticsFor(path);
    QCOMPARE(stored.size(), 1);
    QCOMPARE(stored.first().toMap().value(QStringLiteral("endCharacter")).toInt(), 9);
    QCOMPARE(stored.first().toMap().value(QStringLiteral("severity")).toInt(), 2);
    QVERIFY(model.diagnosticsFor(QStringLiteral("/tmp/chui-range/b.cpp")).isEmpty());
}

void TestDiagnostics::codeActionContextIsLspShaped()
{
    const QString path = QStringLiteral("/tmp/chui-actions/a.cpp");
    DiagnosticsModel model;

    QVariantMap first;
    first.insert(QStringLiteral("line"), 4);
    first.insert(QStringLiteral("character"), 2);
    first.insert(QStringLiteral("endLine"), 4);
    first.insert(QStringLiteral("endCharacter"), 9);
    first.insert(QStringLiteral("severity"), 1);
    first.insert(QStringLiteral("message"), QStringLiteral("нет ;"));
    first.insert(QStringLiteral("source"), QStringLiteral("clangd"));
    // code тоже часть контекста: tsserver по нему выбирает быструю правку
    // (без code остаётся только refactor — проверено живьём).
    first.insert(QStringLiteral("code"), QStringLiteral("6133"));
    // Соседняя строка и чужой файл в контекст не попадают: сервер выбирает
    // действия по диагностике именно этой строки.
    QVariantMap other = first;
    other.insert(QStringLiteral("line"), 5);
    model.setFileDiagnostics(path, {first, other});
    model.setFileDiagnostics(QStringLiteral("/tmp/chui-actions/b.cpp"), {first});

    const QVariantList context = model.codeActionContext(path, 4);
    QCOMPARE(context.size(), 1);
    const QVariantMap item = context.first().toMap();
    // Форма — та же, что ждёт context.diagnostics: range из двух позиций.
    const QVariantMap range = item.value(QStringLiteral("range")).toMap();
    const QVariantMap start = range.value(QStringLiteral("start")).toMap();
    const QVariantMap end = range.value(QStringLiteral("end")).toMap();
    QCOMPARE(start.value(QStringLiteral("line")).toInt(), 4);
    QCOMPARE(start.value(QStringLiteral("character")).toInt(), 2);
    QCOMPARE(end.value(QStringLiteral("line")).toInt(), 4);
    QCOMPARE(end.value(QStringLiteral("character")).toInt(), 9);
    QCOMPARE(item.value(QStringLiteral("severity")).toInt(), 1);
    QCOMPARE(item.value(QStringLiteral("message")).toString(), QStringLiteral("нет ;"));
    QCOMPARE(item.value(QStringLiteral("source")).toString(), QStringLiteral("clangd"));
    QCOMPARE(item.value(QStringLiteral("code")).toString(), QStringLiteral("6133"));

    // Строка без диагностики и пустой файл — пустой контекст, а не чужие строки.
    QVERIFY(model.codeActionContext(path, 0).isEmpty());
    QVERIFY(model.codeActionContext(QStringLiteral("/tmp/chui-actions/c.cpp"), 4).isEmpty());
}

// Дерево панели: те же проблемы, что у плоской модели, но разложенные по
// папкам и файлам. Заголовки считают суммы по ветке сами — панель пишет их
// рядом с именем, не читая весь список.
void TestDiagnostics::groupsByFolderAndFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("src/app")));
    const QString appFile =
        QFileInfo(dir.filePath(QStringLiteral("src/app/a.cpp"))).absoluteFilePath();
    const QString srcFile = QFileInfo(dir.filePath(QStringLiteral("src/b.cpp"))).absoluteFilePath();
    const QString rootFile = QFileInfo(dir.filePath(QStringLiteral("top.py"))).absoluteFilePath();

    DiagnosticsModel model;
    model.setRootPath(dir.path());

    auto item = [](int line, int severity, const QString &message, const QString &source) {
        return QVariantMap{{QStringLiteral("line"), line},
                           {QStringLiteral("character"), 0},
                           {QStringLiteral("severity"), severity},
                           {QStringLiteral("message"), message},
                           {QStringLiteral("source"), source}};
    };
    model.setFileDiagnostics(
        appFile, {item(2, 1, QStringLiteral("нет ;"), QStringLiteral("clangd")),
                  item(6, 2, QStringLiteral("не используется"), QStringLiteral("clangd"))});
    model.setFileDiagnostics(srcFile,
                             {item(0, 1, QStringLiteral("плохо"), QStringLiteral("clangd"))});
    model.setFileDiagnostics(rootFile, {item(1, 3, QStringLiteral("мелочь"), QString())});
    // Плоский список идёт по пути и строке: a.cpp:2, a.cpp:6, b.cpp:0, top.py:1.
    QCOMPARE(model.count(), 4);

    DiagnosticsGroupsModel groups(&model);
    // Строки: папка «.» (файл в корне) со своим файлом и проблемой, затем
    // «src» с b.cpp и «src/app» с a.cpp. Заголовки — два уровня на ветку, а
    // группировка по ближней папке файла: вложенность видно строками.
    QCOMPARE(groups.count(), 10);
    QCOMPARE(groups.data(groups.index(0), DiagnosticsGroupsModel::KindRole).toInt(),
             int(DiagnosticsGroupsModel::FolderKind));
    QCOMPARE(groups.data(groups.index(0), DiagnosticsGroupsModel::LabelRole).toString(),
             QStringLiteral("."));
    QCOMPARE(groups.data(groups.index(0), DiagnosticsGroupsModel::DepthRole).toInt(), 0);
    // Счётчики ветки: «мелочь» — замечание, а не ошибка и не предупреждение.
    QCOMPARE(groups.data(groups.index(0), DiagnosticsGroupsModel::ProblemsRole).toInt(), 1);
    QCOMPARE(groups.data(groups.index(0), DiagnosticsGroupsModel::ErrorsRole).toInt(), 0);
    QCOMPARE(groups.data(groups.index(0), DiagnosticsGroupsModel::WarningsRole).toInt(), 0);

    // Файл под папкой: имя без пути, вложенность — глубина строки.
    QCOMPARE(groups.data(groups.index(1), DiagnosticsGroupsModel::KindRole).toInt(),
             int(DiagnosticsGroupsModel::FileKind));
    QCOMPARE(groups.data(groups.index(1), DiagnosticsGroupsModel::LabelRole).toString(),
             QStringLiteral("top.py"));
    QCOMPARE(groups.data(groups.index(1), DiagnosticsGroupsModel::DepthRole).toInt(), 1);
    // Проблема хранит путь к плоской строке: по нему ходят F8 и быстрые правки.
    QCOMPARE(groups.data(groups.index(2), DiagnosticsGroupsModel::ProblemRowRole).toInt(), 3);
    QCOMPARE(groups.data(groups.index(2), DiagnosticsGroupsModel::FileRole).toString(),
             QStringLiteral("top.py"));
    QCOMPARE(groups.data(groups.index(2), DiagnosticsGroupsModel::DepthRole).toInt(), 2);
    QCOMPARE(groups.viewRowForProblem(3), 2);

    // Папка собирает суммы своих файлов: у «src» — ошибка из b.cpp.
    QCOMPARE(groups.data(groups.index(3), DiagnosticsGroupsModel::LabelRole).toString(),
             QStringLiteral("src"));
    QCOMPARE(groups.data(groups.index(3), DiagnosticsGroupsModel::ProblemsRole).toInt(), 1);
    QCOMPARE(groups.data(groups.index(3), DiagnosticsGroupsModel::ErrorsRole).toInt(), 1);
    QCOMPARE(groups.data(groups.index(3), DiagnosticsGroupsModel::WarningsRole).toInt(), 0);
    QCOMPARE(groups.data(groups.index(4), DiagnosticsGroupsModel::LabelRole).toString(),
             QStringLiteral("b.cpp"));
    QCOMPARE(groups.data(groups.index(4), DiagnosticsGroupsModel::FileRole).toString(),
             QStringLiteral("src/b.cpp"));
    // Вложенная папка — своя ветка: две проблемы a.cpp, одна из них ошибка.
    QCOMPARE(groups.data(groups.index(6), DiagnosticsGroupsModel::LabelRole).toString(),
             QStringLiteral("src/app"));
    QCOMPARE(groups.data(groups.index(6), DiagnosticsGroupsModel::ProblemsRole).toInt(), 2);
    QCOMPARE(groups.data(groups.index(6), DiagnosticsGroupsModel::ErrorsRole).toInt(), 1);
    QCOMPARE(groups.data(groups.index(6), DiagnosticsGroupsModel::WarningsRole).toInt(), 1);
    QCOMPARE(groups.data(groups.index(8), DiagnosticsGroupsModel::ProblemRowRole).toInt(), 0);

    // Счётчики показа — по видимым строкам; фильтра нет, поэтому совпадают.
    QCOMPARE(groups.problems(), 4);
    QCOMPARE(groups.totalProblems(), 4);
    QCOMPARE(groups.errorCount(), 2);
    QCOMPARE(groups.warningCount(), 1);

    // Строка целиком для QML — теми же полями, что и у делегата.
    const QVariantMap info = groups.rowInfo(8);
    QCOMPARE(info.value(QStringLiteral("kind")).toInt(), int(DiagnosticsGroupsModel::ProblemKind));
    QCOMPARE(info.value(QStringLiteral("problemRow")).toInt(), 0);
    QCOMPARE(info.value(QStringLiteral("line")).toInt(), 2);
    QCOMPARE(info.value(QStringLiteral("message")).toString(), QStringLiteral("нет ;"));
    QVERIFY(groups.rowInfo(99).isEmpty());
    QCOMPARE(groups.viewRowForProblem(-1), -1);
}

// Фильтр — про показ, а не про список: у плоской модели он ничего не меняет
// (F8 и агент видят всё), у панели остаются только подходящие строки вместе
// с их заголовками.
void TestDiagnostics::filterNarrowsRows()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("src/app")));
    const QString appFile =
        QFileInfo(dir.filePath(QStringLiteral("src/app/a.cpp"))).absoluteFilePath();
    const QString srcFile = QFileInfo(dir.filePath(QStringLiteral("src/b.cpp"))).absoluteFilePath();

    DiagnosticsModel model;
    model.setRootPath(dir.path());
    model.setFileDiagnostics(appFile,
                             {QVariantMap{{QStringLiteral("line"), 1},
                                          {QStringLiteral("character"), 4},
                                          {QStringLiteral("severity"), 1},
                                          {QStringLiteral("message"), QStringLiteral("нет ;")},
                                          {QStringLiteral("source"), QStringLiteral("clangd")}}});
    model.setFileDiagnostics(srcFile,
                             {QVariantMap{{QStringLiteral("line"), 0},
                                          {QStringLiteral("character"), 0},
                                          {QStringLiteral("severity"), 2},
                                          {QStringLiteral("message"), QStringLiteral("unused")},
                                          {QStringLiteral("source"), QStringLiteral("qmllint")}}});

    DiagnosticsGroupsModel groups(&model);
    const int allRows = groups.count();
    QCOMPARE(allRows, 6); // папка src, два файла, две проблемы

    // Путь файла: остаётся одна ветка вместе с заголовками.
    groups.setFilter(QStringLiteral("B.CPP"));
    QCOMPARE(groups.filter(), QStringLiteral("B.CPP"));
    QCOMPARE(groups.count(), 3);
    QCOMPARE(groups.problems(), 1);
    QCOMPARE(groups.totalProblems(), 2);
    QCOMPARE(groups.errorCount(), 0);
    QCOMPARE(groups.warningCount(), 1);
    // Спрятанной проблемы нет и в строках: F8 её не увидит.
    QCOMPARE(groups.viewRowForProblem(0), -1);
    QCOMPARE(groups.viewRowForProblem(1), 2);

    // Текст сообщения и имя сервера — та же подстрока без учёта регистра.
    groups.setFilter(QStringLiteral("нет"));
    QCOMPARE(groups.problems(), 1);
    QCOMPARE(groups.viewRowForProblem(0), 2);
    groups.setFilter(QStringLiteral("QMLLINT"));
    QCOMPARE(groups.viewRowForProblem(1), 2);

    // Пробелы вокруг запроса ничего не значат, пустой фильтр возвращает всё.
    groups.setFilter(QStringLiteral("  "));
    QCOMPARE(groups.count(), allRows);
    QCOMPARE(groups.problems(), 2);

    // Ничего не подошло — строк нет, но «всего проблем» не ноль: это разные
    // новости, и панель говорит их по-разному.
    groups.setFilter(QStringLiteral("чужое"));
    QCOMPARE(groups.count(), 0);
    QCOMPARE(groups.problems(), 0);
    QCOMPARE(groups.totalProblems(), 2);
}

// «Копировать»: «путь:строка:колонка: текст (сервер)» — номера с единицы.
void TestDiagnostics::copiesRowText()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("src/app")));
    const QString path =
        QFileInfo(dir.filePath(QStringLiteral("src/app/a.cpp"))).absoluteFilePath();

    DiagnosticsModel model;
    model.setRootPath(dir.path());
    model.setFileDiagnostics(path,
                             {QVariantMap{{QStringLiteral("line"), 3},
                                          {QStringLiteral("character"), 2},
                                          {QStringLiteral("severity"), 1},
                                          {QStringLiteral("message"), QStringLiteral("нет ;")},
                                          {QStringLiteral("source"), QStringLiteral("clangd")}}});

    DiagnosticsGroupsModel groups(&model);
    const int row = groups.viewRowForProblem(0);
    QCOMPARE(row, 2);
    QCOMPARE(groups.problemText(row), QStringLiteral("src/app/a.cpp:4:3: нет ; (clangd)"));
    QCOMPARE(groups.allProblemsText(), QStringLiteral("src/app/a.cpp:4:3: нет ; (clangd)"));

    // Заголовки папки и файла текста не дают: копировать там нечего.
    QCOMPARE(groups.problemText(0), QString());
    QCOMPARE(groups.problemText(1), QString());
    QCOMPARE(groups.problemText(-1), QString());
    QCOMPARE(groups.problemText(99), QString());

    // Фильтр спрятал строку — и «копировать всё» её не берёт: копируют видимое.
    groups.setFilter(QStringLiteral("чужое"));
    QCOMPARE(groups.allProblemsText(), QString());
}

// Переход по проблемам (F8/Shift+F8) считает модель строк панели, а не она
// сама: Main.qml только открывает файл и ставит каретку. Поэтому проверяется
// без окна — вызовами stepProblem и счётом сигналов.
void TestDiagnostics::stepsOverVisibleProblems()
{
    DiagnosticsModel model;
    DiagnosticsGroupsModel groups(&model);
    QSignalSpy moved(&groups, &DiagnosticsGroupsModel::currentProblemChanged);
    QVERIFY(moved.isValid());

    // Пустой список — шагать некуда, и это не ошибка: клавиша просто молчит.
    QVERIFY(groups.stepProblem(1).isEmpty());
    QVERIFY(groups.stepProblem(-1).isEmpty());
    QCOMPARE(model.currentRow(), -1);
    QCOMPARE(moved.count(), 0);

    auto problem = [](int line, int severity, const QString &message) {
        return QVariantMap{{QStringLiteral("line"), line},
                           {QStringLiteral("character"), 0},
                           {QStringLiteral("severity"), severity},
                           {QStringLiteral("message"), message}};
    };
    const QString first = QStringLiteral("/tmp/chui-step/a.cpp");
    const QString second = QStringLiteral("/tmp/chui-step/b.cpp");
    model.setFileDiagnostics(first, {problem(1, 1, QStringLiteral("ошибка")),
                                     problem(9, 2, QStringLiteral("предупреждение"))});
    model.setFileDiagnostics(second, {problem(4, 1, QStringLiteral("ошибка"))});
    // Порядок — по пути и строке: a.cpp:1, a.cpp:9, b.cpp:4.
    QCOMPARE(model.count(), 3);

    // Первый шаг — с начала списка: раньше мы не ходили.
    QVariantMap info = groups.stepProblem(1);
    QCOMPARE(model.currentRow(), 0);
    QCOMPARE(info.value(QStringLiteral("path")).toString(), first);
    QCOMPARE(info.value(QStringLiteral("line")).toInt(), 1);
    QVERIFY(moved.count() > 0);

    info = groups.stepProblem(1);
    QCOMPARE(info.value(QStringLiteral("line")).toInt(), 9);
    info = groups.stepProblem(1);
    QCOMPARE(info.value(QStringLiteral("path")).toString(), second);
    QCOMPARE(model.currentRow(), 2);
    // С последней — на первую: иначе F8 в конце списка молча перестал бы работать.
    info = groups.stepProblem(1);
    QCOMPARE(model.currentRow(), 0);
    QCOMPARE(info.value(QStringLiteral("path")).toString(), first);

    // Назад — в другую сторону и так же по кругу.
    QCOMPARE(groups.stepProblem(-1).value(QStringLiteral("path")).toString(), second);
    QCOMPARE(model.currentRow(), 2);
    QCOMPARE(groups.stepProblem(-1).value(QStringLiteral("line")).toInt(), 9);

    // Выбор мышью ставит тот же номер; вне списка — «выбранного нет».
    groups.setCurrentProblem(0);
    QCOMPARE(model.currentRow(), 0);
    groups.setCurrentProblem(3);
    QCOMPARE(model.currentRow(), -1);
    // С «ничего не выбрано» Shift+F8 встаёт на последнюю, а не на первую.
    QCOMPARE(groups.stepProblem(-1).value(QStringLiteral("path")).toString(), second);

    // Сервер переслал короткий список — номер зажимается, а не сбрасывается:
    // повторный приход той же диагностики не должен сбивать с строки.
    groups.setCurrentProblem(2);
    model.setFileDiagnostics(second, {});
    QCOMPARE(model.count(), 2);
    QCOMPARE(model.currentRow(), 1);

    // Фильтр: спрятанная проблема выходит из кольца F8, и шаг с неё уводит
    // к видимой, а не к соседней по плоскому списку.
    groups.setFilter(QStringLiteral("предупреждение"));
    QCOMPARE(groups.problems(), 1);
    groups.setCurrentProblem(0);
    QCOMPARE(model.currentRow(), 0);
    QCOMPARE(groups.stepProblem(1).value(QStringLiteral("line")).toInt(), 9);
    QCOMPARE(model.currentRow(), 1);
    // И по кругу: единственная видимая — та же самая.
    QCOMPARE(groups.stepProblem(1).value(QStringLiteral("line")).toInt(), 9);

    // Совсем опустело — курсора нет.
    groups.setFilter(QString());
    model.clearAll();
    QCOMPARE(model.currentRow(), -1);
    QVERIFY(groups.stepProblem(1).isEmpty());
}

// Панель подсвечивает ту же строку, что выбрал F8, и прокручивает к ней: клик
// мышью и клавиатура идут через один номер в модели.
void TestDiagnostics::panelFollowsCurrentProblem()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "DiagnosticsPanel {\n"
                                        "    width: 400; height: 200;\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> panel(component.create());
    QVERIFY2(panel, qPrintable(component.errorString()));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QFileInfo(dir.filePath(QStringLiteral("a.cpp"))).absoluteFilePath();
    DiagnosticsModel model;
    model.setRootPath(dir.path());
    model.setFileDiagnostics(path,
                             {QVariantMap{{QStringLiteral("line"), 1},
                                          {QStringLiteral("character"), 0},
                                          {QStringLiteral("severity"), 1},
                                          {QStringLiteral("message"), QStringLiteral("раз")}},
                              QVariantMap{{QStringLiteral("line"), 7},
                                          {QStringLiteral("character"), 0},
                                          {QStringLiteral("severity"), 2},
                                          {QStringLiteral("message"), QStringLiteral("два")}}});
    DiagnosticsGroupsModel groups(&model);
    panel->setProperty("model", QVariant::fromValue(static_cast<QObject *>(&groups)));

    QQuickWindow window;
    window.resize(400, 200);
    if (auto *item = qobject_cast<QQuickItem *>(panel.data()))
        item->setParentItem(window.contentItem());
    window.show();

    // Список панели ищем по его же свойству: objectName у него нет.
    QObject *list = nullptr;
    for (QObject *child : panel->findChildren<QObject *>()) {
        if (child->property("currentIndex").isValid() && child->property("count").isValid()) {
            list = child;
            break;
        }
    }
    QVERIFY2(list, "в панели нет списка проблем");
    // Заголовки папки и файла тоже строки списка: первая проблема — третья.
    QCOMPARE(list->property("count").toInt(), 4);

    // F8 нажимает Main.qml — здесь тот же вызов модели; панель обязана встать
    // на ту же строку, а не на её плоский номер.
    groups.stepProblem(1);
    QTRY_COMPARE(list->property("currentIndex").toInt(), 2);
    groups.stepProblem(1);
    QTRY_COMPARE(list->property("currentIndex").toInt(), 3);
    groups.stepProblem(-1);
    QTRY_COMPARE(list->property("currentIndex").toInt(), 2);

    // Обратный путь: клик мышью (тот же selectRow) ставит номер в модели.
    QVERIFY(QMetaObject::invokeMethod(panel.data(), "selectRow", Q_ARG(QVariant, QVariant(3))));
    QCOMPARE(model.currentRow(), 1);

    // Фильтр, спрятавший выбранную проблему, снимает подсветку: строки,
    // которой нет в списке, текущей быть не может. Снятый фильтр возвращает
    // подсветку на ту же проблему — номер в модели не потерялся.
    groups.setFilter(QStringLiteral("раз"));
    QTRY_COMPARE(list->property("currentIndex").toInt(), -1);
    groups.setFilter(QString());
    QTRY_COMPARE(list->property("currentIndex").toInt(), 3);
}

// Панель «Проблемы» сама в LSP не ходит: она спрашивает строку сигналом
// (контроллер знает сервер), а номер выбранного действия отдаёт наружу.
void TestDiagnostics::panelAsksForFixesByRow()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "DiagnosticsPanel {\n"
                                        "    width: 400; height: 200\n"
                                        "    property int askedRow: -2\n"
                                        "    codeActions: [{index: 1, title: \"Добавить ;\","
                                        "                   disabled: \"\"}]\n"
                                        "    onCodeActionsRequested: (row) => askedRow = row\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> panel(component.create());
    QVERIFY2(panel, qPrintable(component.errorString()));

    // Модель — настоящая (роли строк читает делегат панели): одна ошибка в
    // файле, по ней и спрашиваем правки.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QFileInfo(dir.filePath(QStringLiteral("a.cpp"))).absoluteFilePath();
    DiagnosticsModel model;
    model.setRootPath(dir.path());
    model.setFileDiagnostics(path,
                             {QVariantMap{{QStringLiteral("line"), 3},
                                          {QStringLiteral("character"), 1},
                                          {QStringLiteral("severity"), 1},
                                          {QStringLiteral("message"), QStringLiteral("нет ;")}}});
    DiagnosticsGroupsModel groups(&model);
    panel->setProperty("model", QVariant::fromValue(static_cast<QObject *>(&groups)));

    // Popup без окна не открывается — даём панели настоящее (offscreen) окно.
    QQuickWindow window;
    window.resize(400, 200);
    if (auto *item = qobject_cast<QQuickItem *>(panel.data()))
        item->setParentItem(window.contentItem());
    window.show();

    // Спрашиваем у строки проблемы, а контроллеру уезжает плоский номер: у
    // него и у F8 адрес один и тот же.
    QVERIFY(QMetaObject::invokeMethod(panel.data(), "requestFixes", Q_ARG(QVariant, QVariant(2))));
    QCOMPARE(panel->property("askedRow").toInt(), 0);

    // Заголовок папки — не проблема: правок у него не спрашивают вовсе,
    // иначе меню открылось бы над чужим местом.
    QVERIFY(QMetaObject::invokeMethod(panel.data(), "requestFixes", Q_ARG(QVariant, QVariant(0))));
    QCOMPARE(panel->property("askedRow").toInt(), 0);

    // Обратный путь — тоже сигналом: номер действия панель не применяет сама.
    QVERIFY(panel->metaObject()->indexOfSignal("codeActionChosen(int)") >= 0);
    QVERIFY(panel->metaObject()->indexOfSignal("codeActionsRequested(int)") >= 0);
}

// Панель целиком: дерево в списке, фильтр через поле шапки и «копировать» в
// буфер обмена — то, что иначе видно только глазами.
void TestDiagnostics::panelGroupsFilterAndCopy()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "DiagnosticsPanel {\n"
                                        "    width: 400; height: 200\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> panel(component.create());
    QVERIFY2(panel, qPrintable(component.errorString()));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("src")));
    const QString first = QFileInfo(dir.filePath(QStringLiteral("src/a.cpp"))).absoluteFilePath();
    const QString second = QFileInfo(dir.filePath(QStringLiteral("src/b.cpp"))).absoluteFilePath();

    DiagnosticsModel model;
    model.setRootPath(dir.path());
    model.setFileDiagnostics(first,
                             {QVariantMap{{QStringLiteral("line"), 3},
                                          {QStringLiteral("character"), 2},
                                          {QStringLiteral("severity"), 1},
                                          {QStringLiteral("message"), QStringLiteral("нет ;")},
                                          {QStringLiteral("source"), QStringLiteral("clangd")}}});
    model.setFileDiagnostics(second,
                             {QVariantMap{{QStringLiteral("line"), 0},
                                          {QStringLiteral("character"), 0},
                                          {QStringLiteral("severity"), 2},
                                          {QStringLiteral("message"), QStringLiteral("unused")},
                                          {QStringLiteral("source"), QStringLiteral("qmllint")}}});
    DiagnosticsGroupsModel groups(&model);
    panel->setProperty("model", QVariant::fromValue(static_cast<QObject *>(&groups)));

    QQuickWindow window;
    window.resize(400, 200);
    if (auto *item = qobject_cast<QQuickItem *>(panel.data()))
        item->setParentItem(window.contentItem());
    window.show();

    QObject *list = nullptr;
    for (QObject *child : panel->findChildren<QObject *>()) {
        if (child->property("currentIndex").isValid() && child->property("count").isValid()) {
            list = child;
            break;
        }
    }
    QVERIFY2(list, "в панели нет списка проблем");
    QTRY_COMPARE(list->property("count").toInt(), groups.count());

    // Фильтр панели — тот же, что у модели: поле шапки только передаёт текст.
    QVERIFY(QMetaObject::invokeMethod(panel.data(), "applyFilter",
                                      Q_ARG(QVariant, QVariant(QStringLiteral("b.cpp")))));
    QCOMPARE(groups.filter(), QStringLiteral("b.cpp"));
    QTRY_COMPARE(list->property("count").toInt(), 3);
    QCOMPARE(panel->property("filterText").toString(), QStringLiteral("b.cpp"));

    // «Копировать» кладёт в буфер строку видимой проблемы.
    QClipboard *clipboard = QGuiApplication::clipboard();
    QVERIFY(clipboard);
    clipboard->setText(QStringLiteral("прежнее"));
    const int row = groups.viewRowForProblem(1);
    QVERIFY(row >= 0);
    QVERIFY(QMetaObject::invokeMethod(panel.data(), "copyRow", Q_ARG(QVariant, QVariant(row))));
    QCOMPARE(clipboard->text(), QStringLiteral("src/b.cpp:1:1: unused (qmllint)"));
    // «Копировать всё» — тоже видимое: фильтр не обманывает ожидания.
    QVERIFY(QMetaObject::invokeMethod(panel.data(), "copyAll"));
    QCOMPARE(clipboard->text(), QStringLiteral("src/b.cpp:1:1: unused (qmllint)"));

    // Снятый фильтр возвращает полный список, а закрытие панели — чистое поле.
    QVERIFY(QMetaObject::invokeMethod(panel.data(), "clearFilter"));
    QCOMPARE(groups.filter(), QString());
    QTRY_COMPARE(list->property("count").toInt(), groups.count());
}

// Список ссылок (Shift+F12): ответ textDocument/references сворачивается в
// строки той же формы, что у поиска по проекту, — путь от корня, строка с
// единицы и текст строки файла. Считать его без сервера можно: модель получает
// готовые места.
class TestReferences : public QObject
{
    Q_OBJECT

private slots:
    void rowsFollowLocations();
    void emptyAnswerAndNotes();
    void panelActivatesRow();
};

void TestReferences::rowsFollowLocations()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src")));
    const QString first = writeFile(dir, QStringLiteral("src/first.cpp"),
                                    QByteArrayLiteral("int value = 1;\nint other = value;\n"));
    const QString second = writeFile(dir, QStringLiteral("src/second.cpp"),
                                     QByteArrayLiteral("void f() { value(); }\n"));
    QVERIFY(!first.isEmpty());
    QVERIFY(!second.isEmpty());

    ReferencesModel model;
    // Порядок ответа — порядок обхода сервером: модель выправляет его по файлу
    // и строке, чтобы один и тот же ответ всегда читался одинаково.
    const QVariantList locations{
        QVariantMap{{QStringLiteral("path"), second},
                    {QStringLiteral("line"), 0},
                    {QStringLiteral("character"), 11}},
        QVariantMap{{QStringLiteral("path"), first},
                    {QStringLiteral("line"), 1},
                    {QStringLiteral("character"), 10}},
        QVariantMap{{QStringLiteral("path"), first},
                    {QStringLiteral("line"), 0},
                    {QStringLiteral("character"), 4}},
    };
    model.setResults(root, QStringLiteral("value"), locations);
    QCOMPARE(model.count(), 3);
    QCOMPARE(model.symbol(), QStringLiteral("value"));
    QVERIFY(model.note().contains(QStringLiteral("3")));

    // Строка — с единицы: LSP считает с нуля, панель — как «Проблемы».
    const QVariantMap top = model.rowInfo(0);
    QCOMPARE(top.value(QStringLiteral("file")).toString(), QStringLiteral("src/first.cpp"));
    QCOMPARE(top.value(QStringLiteral("line")).toInt(), 1);
    QCOMPARE(top.value(QStringLiteral("text")).toString(), QStringLiteral("int value = 1;"));
    QCOMPARE(model.rowInfo(1).value(QStringLiteral("line")).toInt(), 2);
    QCOMPARE(model.rowInfo(2).value(QStringLiteral("file")).toString(),
             QStringLiteral("src/second.cpp"));
    // Текст строки читается с диска: видно, что за ссылка, не открывая её.
    QCOMPARE(model.rowInfo(2).value(QStringLiteral("text")).toString(),
             QStringLiteral("void f() { value(); }"));

    // Файл вне корня остаётся абсолютным: сокращать его до «..» бессмысленно.
    QTemporaryDir outside;
    QVERIFY(outside.isValid());
    const QString alien = outside.path() + QStringLiteral("/a.cpp");
    model.setResults(root, QStringLiteral("value"),
                     {QVariantMap{{QStringLiteral("path"), alien}, {QStringLiteral("line"), 0}}});
    QCOMPARE(model.count(), 1);
    QCOMPARE(model.rowInfo(0).value(QStringLiteral("file")).toString(), alien);
}

void TestReferences::emptyAnswerAndNotes()
{
    ReferencesModel model;
    // Сервер ответил, но мест нет — это «ничего не найдено», а не причина.
    model.setResults(QString(), QStringLiteral("value"), {});
    QCOMPARE(model.count(), 0);
    QVERIFY(model.note().contains(QStringLiteral("ничего не найдено")));

    // Списка нет по другой причине: панель говорит её словами, а не молчит.
    model.setNote(QStringLiteral("value"), QStringLiteral("a.cpp: сервер не умеет список ссылок"));
    QCOMPARE(model.count(), 0);
    QCOMPARE(model.symbol(), QStringLiteral("value"));
    QCOMPARE(model.note(), QStringLiteral("a.cpp: сервер не умеет список ссылок"));

    // Новый запрос: строки прошлого ответа сняты, имя символа новое.
    model.clear(QStringLiteral("other"));
    QCOMPARE(model.count(), 0);
    QCOMPARE(model.symbol(), QStringLiteral("other"));
    QVERIFY(model.note().isEmpty());
}

void TestReferences::panelActivatesRow()
{
    const QString path = QStringLiteral("/tmp/proj/src/main.cpp");
    ReferencesModel model;
    model.setResults(QStringLiteral("/tmp/proj"), QStringLiteral("value"),
                     {QVariantMap{{QStringLiteral("path"), path},
                                  {QStringLiteral("line"), 6},
                                  {QStringLiteral("character"), 2}}});

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 500; height: 200\n"
                                        "    visible: true\n"
                                        "    ReferencesPanel { id: panel }\n"
                                        "    property alias panelAlias: panel\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> window(component.create());
    QVERIFY2(window, qUtf8Printable(component.errorString()));

    QObject *panel = window->property("panelAlias").value<QObject *>();
    QVERIFY(panel);
    panel->setProperty("model", QVariant::fromValue(static_cast<QObject *>(&model)));

    // Enter и клик идут одним путём: строка — из rowInfo, место — наружу
    // сигналом (файл открывает и каретку ставит Main).
    QSignalSpy activated(panel, SIGNAL(activated(QString, int)));
    QVERIFY(QMetaObject::invokeMethod(panel, "activateRow", Q_ARG(QVariant, 0)));
    QCOMPARE(activated.count(), 1);
    const QList<QVariant> args = activated.takeFirst();
    QCOMPARE(args.at(0).toString(), path);
    QCOMPARE(args.at(1).toInt(), 7);
}

// «Определение в просмотре» (Alt+F12): ответ textDocument/definition не
// открывается вкладкой, а показывается островком — цели, отрывок текста и
// выбор одной из них. Модель проверяется без сервера и без окна, панель — на
// настоящем QML-файле.
class TestDefinitionPeek : public QObject
{
    Q_OBJECT

private slots:
    void targetsAndPreview();
    void notesWhenNothingToShow();
    void panelOpensTarget();
};

void TestDefinitionPeek::targetsAndPreview()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src")));

    QStringList lines;
    for (int i = 1; i <= 30; ++i)
        lines.append(QStringLiteral("// %1").arg(i));
    // Объявление на 13-й строке с телом до 15-й: сервер (LocationLink) отдаёт
    // конец диапазона, и отрывок должен показать объявление целиком.
    lines[12] = QStringLiteral("int target() {");
    lines[13] = QStringLiteral("    return 1;");
    lines[14] = QStringLiteral("}");
    const QString first = writeFile(dir, QStringLiteral("src/first.cpp"),
                                    (lines.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8());
    QVERIFY(!first.isEmpty());
    const QString second =
        writeFile(dir, QStringLiteral("src/second.cpp"),
                  QByteArrayLiteral("int target();\nint target() { return 2; }\n"));
    QVERIFY(!second.isEmpty());

    DefinitionPeekModel model;
    // Порядок сервера — порядок его обхода; последнее место — тот же адрес, что
    // и второе (объявление и определение приходят двумя Location).
    model.setResults(root, QStringLiteral("target"),
                     {QVariantMap{{QStringLiteral("path"), second},
                                  {QStringLiteral("line"), 1},
                                  {QStringLiteral("character"), 4}},
                      QVariantMap{{QStringLiteral("path"), first},
                                  {QStringLiteral("line"), 12},
                                  {QStringLiteral("character"), 4},
                                  {QStringLiteral("endLine"), 14}},
                      QVariantMap{{QStringLiteral("path"), first},
                                  {QStringLiteral("line"), 12},
                                  {QStringLiteral("character"), 4}}});
    // Дубль одного и того же места — одна строка: выбирать между ними нечего.
    QCOMPARE(model.count(), 2);
    QCOMPARE(model.symbol(), QStringLiteral("target"));
    QVERIFY(model.note().contains(QStringLiteral("2")));

    // Первая цель — по файлу и строке; строка — с единицы (как gotoLine).
    QCOMPARE(model.current(), 0);
    QCOMPARE(model.file(), QStringLiteral("src/first.cpp"));
    QCOMPARE(model.line(), 13);
    const QVariantMap target = model.targets().at(0).toMap();
    QCOMPARE(target.value(QStringLiteral("path")).toString(), first);
    QCOMPARE(target.value(QStringLiteral("text")).toString(), QStringLiteral("int target() {"));

    // Отрывок: пара строк выше объявления и до конца объявления из ответа,
    // строка объявления помечена — её и подсвечивает панель.
    const QVariantList preview = model.preview();
    QCOMPARE(preview.first().toMap().value(QStringLiteral("number")).toInt(), 11);
    QCOMPARE(preview.last().toMap().value(QStringLiteral("number")).toInt(), 15);
    int marked = 0;
    for (const QVariant &row : preview) {
        if (!row.toMap().value(QStringLiteral("target")).toBool())
            continue;
        ++marked;
        QCOMPARE(row.toMap().value(QStringLiteral("number")).toInt(), 13);
    }
    QCOMPARE(marked, 1);
    QVERIFY(model.previewNote().isEmpty());

    // Стрелка — следующая цель, и отрывок перечитывается под неё. Конца
    // объявления сервер не дал — окно вниз от строки объявления.
    model.step(1);
    QCOMPARE(model.current(), 1);
    QCOMPARE(model.file(), QStringLiteral("src/second.cpp"));
    QCOMPARE(model.line(), 2);
    QCOMPARE(model.preview().first().toMap().value(QStringLiteral("number")).toInt(), 1);
    QCOMPARE(model.preview().size(), 2);
    // За края список не выходит: стрелка на последней цели ничего не меняет.
    model.step(1);
    QCOMPARE(model.current(), 1);
    model.step(-5);
    QCOMPARE(model.current(), 0);

    // Вне корня путь остаётся абсолютным: сокращать его до «..» бессмысленно.
    QTemporaryDir outside;
    QVERIFY(outside.isValid());
    const QString alien =
        writeFile(outside, QStringLiteral("a.cpp"), QByteArrayLiteral("int a;\n"));
    QVERIFY(!alien.isEmpty());
    model.setResults(root, QStringLiteral("a"),
                     {QVariantMap{{QStringLiteral("path"), alien}, {QStringLiteral("line"), 0}}});
    QCOMPARE(model.file(), alien);
}

void TestDefinitionPeek::notesWhenNothingToShow()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString shortFile =
        writeFile(dir, QStringLiteral("short.cpp"), QByteArrayLiteral("// 1\n// 2\n// 3\n"));
    QVERIFY(!shortFile.isEmpty());

    DefinitionPeekModel model;
    // Сервер ответил, но мест нет: «объявление не найдено», а не пустая панель.
    model.setResults(QString(), QStringLiteral("target"), {});
    QCOMPARE(model.count(), 0);
    QCOMPARE(model.current(), -1);
    QCOMPARE(model.note(), QStringLiteral("объявление не найдено"));
    QVERIFY(model.preview().isEmpty());

    // Причина, по которой сервер не спросили, — словами.
    model.setNote(QStringLiteral("target"),
                  QStringLiteral("a.cpp: языкового сервера для файла нет"));
    QCOMPARE(model.count(), 0);
    QCOMPARE(model.symbol(), QStringLiteral("target"));
    QCOMPARE(model.note(), QStringLiteral("a.cpp: языкового сервера для файла нет"));

    // Файл цели удалили: отрывка нет, и это сказано — иначе пустота читалась бы
    // как «объявления нет».
    model.setResults(
        QString(), QStringLiteral("target"),
        {QVariantMap{{QStringLiteral("path"), dir.filePath(QStringLiteral("gone.cpp"))},
                     {QStringLiteral("line"), 0}}});
    QCOMPARE(model.count(), 1);
    QVERIFY(model.preview().isEmpty());
    QCOMPARE(model.previewNote(), QStringLiteral("файл не читается"));

    // Строка за концом файла: ответ устарел (файл успели сократить) — панель
    // говорит об этом, а не показывает соседнюю строку.
    model.setResults(
        QString(), QStringLiteral("target"),
        {QVariantMap{{QStringLiteral("path"), shortFile}, {QStringLiteral("line"), 40}}});
    QVERIFY(model.preview().isEmpty());
    QVERIFY(model.previewNote().contains(QStringLiteral("41")));

    // Новый запрос: цели прошлого ответа сняты, слово новое, ответа ещё нет.
    model.clear(QStringLiteral("other"));
    QCOMPARE(model.count(), 0);
    QCOMPARE(model.symbol(), QStringLiteral("other"));
    QVERIFY(model.note().isEmpty());
}

void TestDefinitionPeek::panelOpensTarget()
{
    const QString first = QStringLiteral("/tmp/proj/src/first.cpp");
    const QString second = QStringLiteral("/tmp/proj/src/second.cpp");

    DefinitionPeekModel model;
    // Превью берёт текст у того, кто его отдал: в приложении это открытые
    // вкладки, в тесте — строки ниже.
    model.setReader([first, second](const QString &path) {
        if (path == first)
            return QStringLiteral("int a;\nint b;\nint c;\n");
        if (path == second)
            return QStringLiteral("int d;\n");
        return QString();
    });
    model.setResults(QStringLiteral("/tmp/proj"), QStringLiteral("a"),
                     {QVariantMap{{QStringLiteral("path"), second}, {QStringLiteral("line"), 0}},
                      QVariantMap{{QStringLiteral("path"), first}, {QStringLiteral("line"), 1}}});
    QCOMPARE(model.count(), 2);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    // Корень — окно: Esc проверяется настоящим нажатием, а событие клавиши
    // идёт в окно.
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 600; height: 400\n"
                                        "    visible: true\n"
                                        "    PeekPanel { id: peek; anchors.fill: parent }\n"
                                        "    property alias peekAlias: peek\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> root(component.create());
    QVERIFY2(root, qUtf8Printable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.data());
    QVERIFY2(window, "корень не окно");
    window->show();

    QObject *panel = root->property("peekAlias").value<QObject *>();
    QVERIFY(panel);
    panel->setProperty("model", QVariant::fromValue(static_cast<QObject *>(&model)));
    QCOMPARE(panel->property("visible").toBool(), false);

    QSignalSpy chosen(panel, SIGNAL(chosen(QString, int)));
    QVERIFY(chosen.isValid());
    QSignalSpy closed(panel, SIGNAL(closed()));
    QVERIFY(closed.isValid());

    QVERIFY(QMetaObject::invokeMethod(panel, "open"));
    QCOMPARE(panel->property("visible").toBool(), true);

    // Enter открывает выбранную цель: путь и строка — из модели, файл открывает
    // уже тот, кто слушает сигнал.
    QVERIFY(QMetaObject::invokeMethod(panel, "accept"));
    QCOMPARE(chosen.count(), 1);
    QList<QVariant> args = chosen.takeFirst();
    QCOMPARE(args.at(0).toString(), first);
    QCOMPARE(args.at(1).toInt(), 2);
    // Панель закрыта и сказала об этом: клавиатура возвращается редактору.
    QCOMPARE(panel->property("visible").toBool(), false);
    QCOMPARE(closed.count(), 1);

    // Стрелка листает цели: следующая цель — другой файл.
    QVERIFY(QMetaObject::invokeMethod(panel, "open"));
    QVERIFY(QMetaObject::invokeMethod(panel, "step", Q_ARG(QVariant, 1)));
    QCOMPARE(model.current(), 1);
    QVERIFY(QMetaObject::invokeMethod(panel, "accept"));
    QCOMPARE(chosen.count(), 1);
    args = chosen.takeFirst();
    QCOMPARE(args.at(0).toString(), second);
    QCOMPARE(args.at(1).toInt(), 1);

    // Esc закрывает островок и говорит об этом — по этому сигналу клавиатура
    // возвращается редактору.
    QVERIFY(QMetaObject::invokeMethod(panel, "open"));
    QCOMPARE(panel->property("visible").toBool(), true);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_COMPARE(panel->property("visible").toBool(), false);
    QCOMPARE(closed.count(), 3);

    // Пустой ответ: Enter ничего не открывает, а не открывает чужое место.
    model.setResults(QStringLiteral("/tmp/proj"), QStringLiteral("a"), {});
    QVERIFY(QMetaObject::invokeMethod(panel, "open"));
    QVERIFY(QMetaObject::invokeMethod(panel, "accept"));
    QCOMPARE(chosen.count(), 0);
}

namespace {

// Карта файла в том виде, в каком её отдаёт сервер documentSymbol: line — строка
// имени, blockEndLine — конец всего объявления (вся функция с телом). Одна на
// несколько проверок: островок, крошки и закреплённая строка живут по одной
// карте, поэтому и образец у них один.
QVariantList fileSymbolsSample()
{
    return {
        QVariantMap{{QStringLiteral("name"), QStringLiteral("ChatController")},
                    {QStringLiteral("kindName"), QStringLiteral("класс")},
                    {QStringLiteral("depth"), 0},
                    {QStringLiteral("line"), 0},
                    {QStringLiteral("blockEndLine"), 20}},
        QVariantMap{{QStringLiteral("name"), QStringLiteral("send")},
                    {QStringLiteral("kindName"), QStringLiteral("метод")},
                    {QStringLiteral("container"), QStringLiteral("ChatController")},
                    {QStringLiteral("depth"), 1},
                    {QStringLiteral("line"), 3},
                    {QStringLiteral("blockEndLine"), 8}},
        QVariantMap{{QStringLiteral("name"), QStringLiteral("helper")},
                    {QStringLiteral("kindName"), QStringLiteral("метод")},
                    {QStringLiteral("container"), QStringLiteral("ChatController")},
                    {QStringLiteral("depth"), 1},
                    {QStringLiteral("line"), 11},
                    {QStringLiteral("blockEndLine"), 15}},
        QVariantMap{{QStringLiteral("name"), QStringLiteral("freeFunction")},
                    {QStringLiteral("kindName"), QStringLiteral("функция")},
                    {QStringLiteral("depth"), 0},
                    {QStringLiteral("line"), 24},
                    {QStringLiteral("blockEndLine"), 28}},
    };
}

// Документ на 40 строк: карте нужны только номера строк, текст — чтобы
// редактору было куда ставить каретку.
QString numberedLines(int count)
{
    QStringList lines;
    lines.reserve(count);
    for (int i = 1; i <= count; ++i)
        lines.append(QStringLiteral("// %1").arg(i));
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

} // namespace

// Карта файла — одна на три показа: островок символов (Ctrl+Shift+O), крошки
// над текстом и закреплённую строку при прокрутке. Отбор, цепочка крошек и
// номер строки проверяются без окна (как палитра и «Проблемы»), а сами показы —
// на настоящих QML-файлах с заглушкой контроллера.
class TestFileSymbols : public QObject
{
    Q_OBJECT

private slots:
    void rowsAndFilterFromSymbols();
    void serverAnswerWinsOverOwnMap();
    // Крошки: цепочка строится по границам объявлений, а не по дереву разбора.
    void crumbsFollowNesting();
    // Ctrl+Shift+O: список объявлений, фильтр в поле и переход к символу.
    void outlineJumpsToSymbol();
    // Крошки над текстом и закреплённая строка — обе из той же карты.
    void breadcrumbsAndStickyFollowCaret();
};

void TestFileSymbols::rowsAndFilterFromSymbols()
{
    const QString path = QStringLiteral("/tmp/proj/src/chat.cpp");
    FileSymbolsModel map;
    map.setPath(path);
    map.applySymbols(path, fileSymbolsSample(), true);
    QVERIFY(map.fromServer());
    QCOMPARE(map.count(), 4);

    // Строка островка: имя, подпись и номер строки — с единицы (как gotoLine),
    // глубина — из карты (по ней список сдвигается вправо).
    const QVariantMap top = map.rows().at(0).toMap();
    QCOMPARE(top.value(QStringLiteral("name")).toString(), QStringLiteral("ChatController"));
    QCOMPARE(top.value(QStringLiteral("line")).toInt(), 1);
    QCOMPARE(top.value(QStringLiteral("depth")).toInt(), 0);
    QCOMPARE(top.value(QStringLiteral("dir")).toString(), QStringLiteral("класс"));
    // Одинаковые имена методов разных классов различает контейнер.
    QCOMPARE(map.rows().at(1).toMap().value(QStringLiteral("dir")).toString(),
             QStringLiteral("ChatController · метод"));
    QCOMPARE(map.lineAt(3), 25);

    // Фильтр — подстрока без учёта регистра по имени, контейнеру и виду.
    map.setQuery(QStringLiteral("HELP"));
    QCOMPARE(map.count(), 1);
    QCOMPARE(map.lineAt(0), 12);
    map.setQuery(QStringLiteral("ChatController"));
    QCOMPARE(map.count(), 3);
    map.setQuery(QStringLiteral("класс"));
    QCOMPARE(map.count(), 1);
    // Пустой результат по фильтру — «ничего не найдено», а не «объявлений нет»:
    // это разные состояния, и путать их нельзя.
    map.setQuery(QStringLiteral("щщ"));
    QCOMPARE(map.count(), 0);
    QCOMPARE(map.note(), QStringLiteral("Ничего не найдено"));
    map.setQuery(QString());
    QCOMPARE(map.count(), 4);
    QVERIFY(map.note().isEmpty());
    // Номер строки за пределами списка — 0, а не соседняя строка.
    QCOMPARE(map.lineAt(-1), 0);
    QCOMPARE(map.lineAt(map.count()), 0);
}

void TestFileSymbols::serverAnswerWinsOverOwnMap()
{
    const QString path = QStringLiteral("/tmp/proj/src/chat.cpp");
    FileSymbolsModel map;
    map.setPath(path);
    // Своя карта (Skeleton): вида и конца объявления в отдельном поле нет,
    // границы — endLine узла разбора.
    const QVariantList own{
        QVariantMap{{QStringLiteral("name"), QStringLiteral("ChatController")},
                    {QStringLiteral("line"), 0},
                    {QStringLiteral("endLine"), 4},
                    {QStringLiteral("depth"), 0}},
    };
    map.applySymbols(path, own, false);
    QVERIFY(!map.fromServer());
    QCOMPARE(map.count(), 1);
    // Без вида подпись строки остаётся пустой, а не выдумывает «функция».
    QCOMPARE(map.rows().at(0).toMap().value(QStringLiteral("dir")).toString(), QString());
    QCOMPARE(map.crumbs(5).size(), 1);
    QCOMPARE(map.crumbs(6).size(), 0);

    // Ответ сервера заменяет свою карту, и это видно по счётчику правок: иначе
    // связь QML не пересчитала бы крошки при том же числе строк.
    const int before = map.mapRevision();
    map.applySymbols(path, fileSymbolsSample(), true);
    QVERIFY(map.fromServer());
    QCOMPARE(map.count(), 4);
    QVERIFY(map.mapRevision() > before);

    // Пустой ответ сервера (индекс ещё греется) не стирает карту: «объявлений
    // нет» было бы неправдой там, где они есть.
    map.applySymbols(path, {}, true);
    QCOMPARE(map.count(), 4);
    // Своя карта, пришедшая после сервера, тоже ничего не затирает.
    map.applySymbols(path, own, false);
    QCOMPARE(map.count(), 4);
    // Карта чужого файла не показывается вовсе.
    map.applySymbols(QStringLiteral("/tmp/proj/src/other.cpp"), own, false);
    QCOMPARE(map.count(), 4);

    // Активной стала другая вкладка: прежняя карта снята, и список честно
    // говорит, что объявлений не нашлось, а не показывает чужие строки.
    map.setPath(QStringLiteral("/tmp/proj/src/other.cpp"));
    QCOMPARE(map.path(), QStringLiteral("/tmp/proj/src/other.cpp"));
    QCOMPARE(map.count(), 0);
    QCOMPARE(map.note(), QStringLiteral("Объявлений в файле не нашлось"));
    // Вкладок нет вовсе — и это другое состояние.
    map.setPath(QString());
    QCOMPARE(map.note(), QStringLiteral("Нет открытого файла"));
}

void TestFileSymbols::crumbsFollowNesting()
{
    const QString path = QStringLiteral("/tmp/proj/src/chat.cpp");
    FileSymbolsModel map;
    map.setPath(path);
    map.applySymbols(path, fileSymbolsSample(), true);

    // Строка класса — одна крошка; внутри метода — две, от внешнего к внутреннему.
    QVariantList chain = map.crumbs(1);
    QCOMPARE(chain.size(), 1);
    QCOMPARE(chain.at(0).toMap().value(QStringLiteral("name")).toString(),
             QStringLiteral("ChatController"));
    chain = map.crumbs(5);
    QCOMPARE(chain.size(), 2);
    QCOMPARE(chain.at(1).toMap().value(QStringLiteral("name")).toString(), QStringLiteral("send"));
    // Строка крошки — с единицы: по ней ставится каретка.
    QCOMPARE(chain.at(1).toMap().value(QStringLiteral("line")).toInt(), 4);

    // Между методами остаётся только класс: send кончился на строке 9.
    QCOMPARE(map.crumbs(10).size(), 1);
    // Соседний метод накрывает свою строку, а не чужую.
    chain = map.crumbs(13);
    QCOMPARE(chain.size(), 2);
    QCOMPARE(chain.at(1).toMap().value(QStringLiteral("name")).toString(),
             QStringLiteral("helper"));
    // Вне объявлений — пусто, а не последняя крошка.
    QCOMPARE(map.crumbs(22).size(), 0);
    chain = map.crumbs(25);
    QCOMPARE(chain.size(), 1);
    QCOMPARE(chain.at(0).toMap().value(QStringLiteral("name")).toString(),
             QStringLiteral("freeFunction"));

    // Фильтр островка крошки не сужает: карта одна, а список показа — её часть.
    map.setQuery(QStringLiteral("helper"));
    QCOMPARE(map.count(), 1);
    QCOMPARE(map.crumbs(5).size(), 2);

    // Ноль и отрицательная строка — пустая цепочка, а не первая попавшаяся.
    QCOMPARE(map.crumbs(0).size(), 0);
    QCOMPARE(map.crumbs(-3).size(), 0);
}

void TestFileSymbols::outlineJumpsToSymbol()
{
    const QString path = QStringLiteral("/tmp/chui-outline.cpp");
    CodeDocument document(path);
    document.setFileContent(path, numberedLines(40));

    FileSymbolsModel map;
    map.setPath(path);
    map.applySymbols(path, fileSymbolsSample(), true);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "EditorPane {\n"
                                        "    id: pane\n"
                                        // Размер явно: крошки и закреплённая строка
                                        // живут по геометрии, а не только по тексту.
                                        "    width: 600; height: 400\n"
                                        "    property var doc: null\n"
                                        "    property var map: null\n"
                                        "    controller: QtObject {\n"
                                        "        property var activeDocument: pane.doc\n"
                                        "        property var fileSymbols: pane.map\n"
                                        "        property int tabCount: 1\n"
                                        // Счётчик: Ctrl+Shift+O должен спросить карту
                                        // заново, а не показать старую.
                                        "        property int outlineRequests: 0\n"
                                        "        function requestOutlineSymbols() {\n"
                                        "            outlineRequests += 1\n"
                                        "        }\n"
                                        "    }\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> pane(component.create());
    QVERIFY2(pane, qUtf8Printable(component.errorString()));
    pane->setProperty("doc", QVariant::fromValue(static_cast<QObject *>(&document)));
    pane->setProperty("map", QVariant::fromValue(static_cast<QObject *>(&map)));

    QQuickWindow window;
    window.resize(600, 400);
    auto *item = qobject_cast<QQuickItem *>(pane.data());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    window.show();

    QObject *editor = pane->findChild<QObject *>(QStringLiteral("codeEditor"));
    QVERIFY2(editor, "в панели нет редактора");
    QObject *view = nullptr;
    for (QObject *child : pane->findChildren<QObject *>()) {
        if (child->property("cursorPosition").isValid() &&
            child->property("tabStopDistance").isValid()) {
            view = child;
            break;
        }
    }
    QVERIFY2(view, "в редакторе нет TextEdit");
    QTRY_COMPARE(view->property("text").toString(), document.contents());

    QObject *panel = pane->findChild<QObject *>(QStringLiteral("outlinePanel"));
    QVERIFY2(panel, "в панели редактора нет островка карты файла");
    QCOMPARE(panel->property("visible").toBool(), false);

    QObject *controller = pane->property("controller").value<QObject *>();
    QVERIFY(controller);
    QVERIFY(QMetaObject::invokeMethod(pane.data(), "openOutline"));
    QCOMPARE(controller->property("outlineRequests").toInt(), 1);
    QCOMPARE(panel->property("visible").toBool(), true);

    // Строки островка — те же, что у карты: панель своей копии не держит.
    QObject *list = pane->findChild<QObject *>(QStringLiteral("outlineList"));
    QVERIFY(list);
    QCOMPARE(list->property("count").toInt(), 4);

    // Фильтр в поле сужает карту (и список вместе с ней).
    QObject *field = pane->findChild<QObject *>(QStringLiteral("outlineField"));
    QVERIFY2(field, "в островке нет поля фильтра");
    field->setProperty("text", QStringLiteral("helper"));
    QCOMPARE(map.count(), 1);
    QCOMPARE(list->property("count").toInt(), 1);

    // Enter (accept и есть Enter в поле) — к строке символа; островок закрылся.
    int expected = -1;
    QVERIFY(QMetaObject::invokeMethod(editor, "positionAtLine", Q_RETURN_ARG(int, expected),
                                      Q_ARG(int, 12)));
    QVERIFY(QMetaObject::invokeMethod(panel, "accept"));
    QCOMPARE(panel->property("visible").toBool(), false);
    QCOMPARE(view->property("cursorPosition").toInt(), expected);

    // Esc закрывает островок, ничего не переставляя.
    QVERIFY(QMetaObject::invokeMethod(pane.data(), "openOutline"));
    QCOMPARE(panel->property("visible").toBool(), true);
    QVERIFY(QMetaObject::invokeMethod(panel, "close"));
    QCOMPARE(panel->property("visible").toBool(), false);
    QCOMPARE(view->property("cursorPosition").toInt(), expected);
}

void TestFileSymbols::breadcrumbsAndStickyFollowCaret()
{
    const QString path = QStringLiteral("/tmp/chui-crumbs.cpp");
    CodeDocument document(path);
    document.setFileContent(path, numberedLines(40));

    FileSymbolsModel map;
    map.setPath(path);
    map.applySymbols(path, fileSymbolsSample(), true);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "EditorPane {\n"
                                        "    id: pane\n"
                                        // Размер явно: закреплённая строка зависит от
                                        // прокрутки, а прокрутка — от высоты панели.
                                        "    width: 600; height: 400\n"
                                        "    property var doc: null\n"
                                        "    property var map: null\n"
                                        "    controller: QtObject {\n"
                                        "        property var activeDocument: pane.doc\n"
                                        "        property var fileSymbols: pane.map\n"
                                        "        property int tabCount: 1\n"
                                        "    }\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> pane(component.create());
    QVERIFY2(pane, qUtf8Printable(component.errorString()));
    pane->setProperty("doc", QVariant::fromValue(static_cast<QObject *>(&document)));
    pane->setProperty("map", QVariant::fromValue(static_cast<QObject *>(&map)));

    QQuickWindow window;
    window.resize(600, 400);
    auto *item = qobject_cast<QQuickItem *>(pane.data());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    window.show();

    QObject *editor = pane->findChild<QObject *>(QStringLiteral("codeEditor"));
    QVERIFY2(editor, "в панели нет редактора");
    QObject *view = nullptr;
    for (QObject *child : pane->findChildren<QObject *>()) {
        if (child->property("cursorPosition").isValid() &&
            child->property("tabStopDistance").isValid()) {
            view = child;
            break;
        }
    }
    QVERIFY2(view, "в редакторе нет TextEdit");
    QTRY_COMPARE(view->property("text").toString(), document.contents());

    auto positionOfLine = [editor](int line) {
        int position = -1;
        QMetaObject::invokeMethod(editor, "positionAtLine", Q_RETURN_ARG(int, position),
                                  Q_ARG(int, line));
        return position;
    };

    // Каретка в первой строке класса — одна крошка, и это класс.
    view->setProperty("cursorPosition", positionOfLine(1));
    QTRY_COMPARE(pane->property("crumbs").value<QVariantList>().size(), 1);
    QCOMPARE(pane->property("crumbs")
                 .value<QVariantList>()
                 .at(0)
                 .toMap()
                 .value(QStringLiteral("name"))
                 .toString(),
             QStringLiteral("ChatController"));

    // Каретка внутри метода — цепочка из двух, от внешнего к внутреннему.
    view->setProperty("cursorPosition", positionOfLine(5));
    QTRY_COMPARE(pane->property("crumbs").value<QVariantList>().size(), 2);
    const QVariantList chain = pane->property("crumbs").value<QVariantList>();
    QCOMPARE(chain.at(1).toMap().value(QStringLiteral("name")).toString(), QStringLiteral("send"));

    // Щелчок по крошке — к её объявлению (строка из карты, с единицы).
    QVERIFY(QMetaObject::invokeMethod(pane.data(), "gotoCrumb", Q_ARG(QVariant, 0)));
    QCOMPARE(view->property("cursorPosition").toInt(), positionOfLine(1));

    // Строка вне объявлений — крошек нет, полоса пустая (но место под неё
    // остаётся: иначе текст прыгал бы при движении каретки).
    view->setProperty("cursorPosition", positionOfLine(22));
    QTRY_COMPARE(pane->property("crumbs").value<QVariantList>().size(), 0);

    QQuickItem *viewItem = qobject_cast<QQuickItem *>(view);
    QVERIFY(viewItem);
    // Прокрутка — не прямой родитель текста: дети Flickable живут внутри его
    // contentItem, а у того contentY — уже не свойство прокрутки.
    QQuickItem *flick = viewItem->parentItem();
    while (flick && !flick->property("contentHeight").isValid())
        flick = flick->parentItem();
    QVERIFY2(flick, "у текста нет прокрутки");
    flick->setProperty("contentY", 160.0);
    QTRY_VERIFY(editor->property("topLine").toInt() > 1);
    // Шапка класса и шапка метода уже над экраном — закреплённая строка их называет.
    QTRY_VERIFY(editor->property("stickyCrumbs").value<QVariantList>().size() > 0);
    QObject *sticky = editor->findChild<QObject *>(QStringLiteral("editorStickyLine"));
    QVERIFY2(sticky, "в редакторе нет закреплённой строки");
    QVERIFY(sticky->property("height").toReal() > 0);

    // Вернулись в начало файла — показывать нечего, и место не занято.
    flick->setProperty("contentY", 0.0);
    QTRY_COMPARE(editor->property("stickyCrumbs").value<QVariantList>().size(), 0);
    QTRY_COMPARE(sticky->property("height").toReal(), 0.0);
}


// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestDiagnostics(int argc, char **argv)
{
    TestDiagnostics test;
    return QTest::qExec(&test, argc, argv);
}

int runTestReferences(int argc, char **argv)
{
    TestReferences test;
    return QTest::qExec(&test, argc, argv);
}

int runTestDefinitionPeek(int argc, char **argv)
{
    TestDefinitionPeek test;
    return QTest::qExec(&test, argc, argv);
}

int runTestFileSymbols(int argc, char **argv)
{
    TestFileSymbols test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "LspModelsTests.moc"
