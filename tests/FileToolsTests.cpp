// Файловые инструменты агента: read_file (диапазоны, потолки, sha1),
// edit_file против write_file, правки сервера от конца к началу, поиск по
// проекту. Дерево и файлы настоящие, во временном каталоге; сети нет.

#include "TestCommon.h"
#include "TestSupport.h"

using namespace test_support;

// Файловые инструменты: то, что раньше проверялось только руками в чате —
// частичное чтение, однозначность find, CRLF/BOM, пакет правок и скелет.
class TestFileTools : public QObject
{
    Q_OBJECT

private slots:
    void readRefusesHugeWithoutRange();
    void readRangeIsNumberedAndClipped();
    void readOutsideProject();
    void readOutsideViaSymlink();
    // Граница проекта, когда корень — сам «/»: префикс не должен давать «//».
    void projectRootIsRoot();
    // В снимке правки — полный текст файла: права только у владельца.
    void snapshotsAreOwnerOnly();
    void editRejectsAmbiguousFind();
    void editKeepsCrlfAndBom();
    void editAcceptsLfFindInCrlfFile();
    void editBatchIsAtomic();
    void writeNeedsFullAccess();
    void skeletonQmlNested();
    void skeletonMultiLineSignature();
    void skeletonSkipsLambdaBody();
    void skeletonPythonDecoratorAndMultiline();
    void skeletonJsExportArrow();
    void skeletonTypescript();
    void skeletonKeepsBomOutOfSignature();
    void skeletonCtorInitListBrace();
    void skeletonQtMacrosSurvive();
    void skeletonTemplatePrefix();
    void skeletonTsAmbientModuleOnce();
    void skeletonRefusesHugeFile();
    void searchFindsLine();
    void readStampsSha1();
    void editRejectsStaleRead();
    void editAcceptsMatchingBase();
    void writeNeedsBaseForExisting();
    void writeOverwriteBypassesBase();
    void writeRejectsStaleRead();
    void writeCreatesNewWithoutBase();
    void writeKeepsCrlfOnOverwrite();
    void readBudgetCutsRangeHonestly();
    void readBudgetCountsBytes();
    void readRefusesDenseFileWithoutRange();
    void readCutsSingleHugeLine();
    void readReportsJournalStamp();
    // Повторное чтение того же диапазона того же файла — шапка «без изменений»
    // вместо текста: текст уже в диалоге шага, и второй раз он стоил бы столько же.
    void readSameRangeTwiceIsShort();
    // Журнал диапазонов: покрытие, слияние и сброс на чужом отпечатке.
    void coverJournalRanges();
    void editWithoutBaseRejectsCommandChange();
    void editWithoutBaseAcceptsFreshRead();
    void editUpdatesJournal();
    void writeOverwriteRejectsCommandChange();
    void globFilesByMask();
    void readFilesByMask();
    void globSelectsAlphabetically();
    void readFilesRegistersStamps();
    void clipKeepsBudget();
    void readKeepsTailHintOnDeepPath();
    // Вывод read_file режется по границе строки, а не по байтам: строка
    // всегда целая, а указатель «продолжай с N» на месте.
    void readClipsByLineBoundary();
    void detectsTestCommand();
    void referencesShowContext();
    void diagnosticsListFormat();
    void serverEditsApplyFromEnd();
    void serverEditsKeepBomAndCrlf();
    void serverEditsRejectOverlapAndOutside();
    void serverEditsClampEndOfFile();
    void serverEditsNeedFullAccess();
    void editSavesSnapshotForUndo();
    // Стек снимков: вторая правка не затирает первый откат, и шаг назад повторяется.
    void snapshotStackStepsBack();
    void snapshotRefusesChangedFile();
    void writeSnapshotDeletesCreatedFile();
    void snapshotFailureKeepsEdit();
    void deleteRefusesWithoutFullAccess();
    void deleteRefusesDirectory();
    void deleteRestoresByUndo();
    void deleteRefusesWhenSnapshotFails();
    void moveReversesByUndo();
    void moveRefusesExistingDestination();
    void moveRefusesStaleRead();
    void moveUndoRefusesEditedDestination();
    void editSymbolBodyKeepsBracesAndIndent();
    void editSymbolReplacesWholeNode();
    void editSymbolRefusesOverload();
    void editSymbolSuggestsNames();
    void editSymbolWithoutGrammarRefuses();
    void editLinesReplaceRange();
    void editLinesOutsideFileRefuses();
    void editSymbolBatchAppliesFromEnd();
    void editRefusesMixedBatch();
    void editSymbolPythonBody();
    void editSymbolQmlBody();
    void editSymbolAfterQtMacro();
};

void TestFileTools::readRefusesHugeWithoutRange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList lines;
    for (int i = 0; i < FileTools::kReadWholeFileLimit + 50; ++i)
        lines.append(QStringLiteral("line %1").arg(i));
    const QString path = writeFile(dir, QStringLiteral("big.cpp"), lines.join('\n').toUtf8());
    QVERIFY(!path.isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("big.cpp")));
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("start_line")));
}

void TestFileTools::readRangeIsNumberedAndClipped()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList lines;
    for (int i = 1; i <= FileTools::kReadRangeLimit + 100; ++i)
        lines.append(QStringLiteral("line %1").arg(i));
    QVERIFY(!writeFile(dir, QStringLiteral("big.txt"), lines.join('\n').toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("big.txt"));
    arguments.insert(QStringLiteral("start_line"), 10);
    arguments.insert(QStringLiteral("end_line"), FileTools::kReadRangeLimit + 90);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), arguments);
    QVERIFY(result.ok);
    // Нумерация абсолютная, диапазон не шире kReadRangeLimit строк.
    QVERIFY(result.output.contains(QStringLiteral("10|line 10")));
    QVERIFY(
        result.output.contains(QStringLiteral("%1|line %1").arg(FileTools::kReadRangeLimit + 9)));
    QVERIFY(
        !result.output.contains(QStringLiteral("line %1").arg(FileTools::kReadRangeLimit + 10)));
}

// Замер по проекту: 400 строк — это 19-29 КБ, то есть в бюджет вывода 12 КБ
// влезает ≈160-250 строк. Раньше clip() резал вывод уже после шапки — модель
// видела «строки 1-400» и не знала, где остановилась. Теперь шапка правдива,
// а хвост говорит, с какой строки продолжать.
void TestFileTools::readBudgetCutsRangeHonestly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList lines;
    for (int i = 1; i <= 400; ++i)
        lines.append(QStringLiteral("%1:%2")
                         .arg(i, 4, 10, QLatin1Char('0'))
                         .arg(QString(90, QLatin1Char('x'))));
    QVERIFY(!writeFile(dir, QStringLiteral("dense.cpp"), lines.join('\n').toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("dense.cpp"));
    arguments.insert(QStringLiteral("start_line"), 1);
    arguments.insert(QStringLiteral("end_line"), 400);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), arguments);
    QVERIFY(result.ok);
    // Вывод в бюджете и не «обрезан» клипом вслепую.
    QVERIFY(result.output.size() <= FileTools::kToolClipLimit);
    QVERIFY(!result.output.contains(QStringLiteral("… ответ обрезан")));
    QVERIFY(!result.output.contains(QStringLiteral("строки 1-400")));
    QVERIFY(result.output.contains(QStringLiteral("дальше не прочитано")));
    QVERIFY(result.output.contains(QStringLiteral("продолжай с start_line=")));
}

// Бюджет вывода — в байтах UTF-8, а не в символах: кириллица занимает два
// байта на символ, и по QString::size() в те же 12 КБ влезало вдвое больше
// обещанного (24 КБ), после чего вывод молча срезал clip() — под шапкой
// «строки 1-400», из которых модель видела половину и не знала каких.
void TestFileTools::readBudgetCountsBytes()
{
    // Линейка бюджета: 500 «я» — это килобайт, а не 500 байт.
    QCOMPARE(FileTools::utf8Bytes(QString(500, QChar(0x044F))), 1000);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList lines;
    for (int i = 1; i <= 400; ++i) {
        lines.append(QStringLiteral("%1:%2")
                         .arg(i, 4, 10, QLatin1Char('0'))
                         .arg(QString(45, QChar(0x044F)))); // 45 символов = 90 байт
    }
    QVERIFY(!writeFile(dir, QStringLiteral("cyr.cpp"), lines.join('\n').toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("cyr.cpp"));
    arguments.insert(QStringLiteral("start_line"), 1);
    arguments.insert(QStringLiteral("end_line"), 400);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), arguments);
    QVERIFY(result.ok);
    // Бюджет в байтах соблюдён, и режет его счёт строк, а не clip() в конце.
    QVERIFY(FileTools::utf8Bytes(result.output) <= FileTools::kToolClipLimit);
    QVERIFY(!result.output.contains(QStringLiteral("… ответ обрезан")));
    QVERIFY(result.output.contains(QStringLiteral("дальше не прочитано")));

    // 12 КБ — это ≈120 таких строк, а не 240, как вышло бы по числу символов.
    const QString marker = QStringLiteral("(строки 1-");
    const int at = result.output.indexOf(marker);
    QVERIFY(at >= 0);
    int digitsEnd = at + marker.size();
    while (digitsEnd < result.output.size() && result.output.at(digitsEnd).isDigit())
        ++digitsEnd;
    const int shown = result.output.mid(at + marker.size(), digitsEnd - at - marker.size()).toInt();
    QVERIFY2(shown > 0 && shown < 200, qPrintable(QString::number(shown)));
}

// Число строк само по себе не защищает: 50 строк по 500 символов — это 25 КБ,
// больше всего бюджета. Без диапазона такой файл не читается, иначе модель
// получила бы обрезанный огрызок без понятной причины.
void TestFileTools::readRefusesDenseFileWithoutRange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList lines;
    for (int i = 0; i < 50; ++i)
        lines.append(QString(500, QLatin1Char('y')));
    QVERIFY(!writeFile(dir, QStringLiteral("dense.txt"), lines.join('\n').toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("dense.txt")));
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("start_line")));
    QVERIFY(result.output.contains(QStringLiteral("КБ")));
}

// Строка минифицированного файла бывает длиннее всего бюджета: режем её сами
// и помечаем, а не отдаём клипу весь вывод вместе с шапкой.
void TestFileTools::readCutsSingleHugeLine()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("min.js"), QString(20000, QLatin1Char('z')).toUtf8())
                 .isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("min.js"));
    arguments.insert(QStringLiteral("start_line"), 1);
    arguments.insert(QStringLiteral("end_line"), 1);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(result.output.size() <= FileTools::kToolClipLimit);
    QVERIFY(result.output.contains(QStringLiteral("строки 1-1")));
    QVERIFY(result.output.contains(QStringLiteral("длинные строки обрезаны")));
}

void TestFileTools::readOutsideProject()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("read_file"),
                                                    toolArgs(QStringLiteral("../../etc/passwd")));
    QVERIFY(!result.ok);
    QVERIFY(result.output.startsWith(QStringLiteral("путь вне проекта")));
}

// Ссылка внутри дерева — не часть проекта: после разворота путь оказывается
// вне корня, и читать через неё нельзя ни по имени, ни маской.
void TestFileTools::readOutsideViaSymlink()
{
    QTemporaryDir dir;
    QTemporaryDir outside;
    QVERIFY(dir.isValid() && outside.isValid());
    QVERIFY(!writeFile(outside, QStringLiteral("secret.txt"), QByteArrayLiteral("x\n")).isEmpty());
    if (!QFile::link(outside.path(), dir.path() + QStringLiteral("/link")))
        QSKIP("символические ссылки не поддерживаются");

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result direct = FileTools::run(context, QStringLiteral("read_file"),
                                                    toolArgs(QStringLiteral("link/secret.txt")));
    QVERIFY(!direct.ok);
    QVERIFY(direct.output.startsWith(QStringLiteral("путь вне проекта")));

    // read_files идёт через globFiles: пути оттуда раньше читались как есть.
    QJsonObject glob = toolArgs(QString());
    glob.insert(QStringLiteral("pattern"), QStringLiteral("link/*"));
    const FileTools::Result listed = FileTools::run(context, QStringLiteral("read_files"), glob);
    QVERIFY(!listed.output.contains(QStringLiteral("sha1=")));
    QVERIFY(listed.output.contains(QStringLiteral("путь вне проекта")));
}

// Корень проекта — сам «/»: законный случай (человек открыл корень диска).
// Граница тогда — префикс с одним слэшем; своя копия склейки префикса в
// resolveInProject давала «//», и все файловые инструменты отвечали «путь вне
// проекта». Правило теперь одно — ProjectPath::insideCanonical.
void TestFileTools::projectRootIsRoot()
{
    bool ok = false;
    const QString resolved =
        FileTools::resolveInProject(QStringLiteral("/"), QStringLiteral("etc"), &ok);
    QVERIFY(ok);
    QCOMPARE(resolved, QStringLiteral("/etc"));

    // У обычного корня граница держится по-прежнему: сосед — уже вне проекта.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    bool outside = true;
    FileTools::resolveInProject(dir.path(), QStringLiteral("../elsewhere.txt"), &outside);
    QVERIFY(!outside);
}

// Снимок правки — полный текст файла проекта. При umask 022 каталог получал
// 0755, а файл 0644, то есть был читаем любому локальному пользователю: у
// ai.ini и у буфера права уже ставились, у истории — нет.
void TestFileTools::snapshotsAreOwnerOnly()
{
#ifdef Q_OS_WIN
    QSKIP("на Windows права закрывает профиль пользователя");
#else
    QTemporaryDir dir;
    QTemporaryDir history;
    QVERIFY(dir.isValid() && history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("one"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("two"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);

    // Обход — до конца, пока переменная окружения ещё смотрит на временный
    // каталог: потом она возвращается на место.
    int snaps = 0;
    for (QDirIterator walk(history.path(), QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot,
                           QDirIterator::Subdirectories);
         walk.hasNext();) {
        const QString path = walk.next();
        const QFileInfo info(path);
        if (info.isDir()) {
            QVERIFY2(ownerOnlyPermissions(path, true), qPrintable(path));
            continue;
        }
        if (info.suffix() != QLatin1String("snap"))
            continue;
        ++snaps;
        QVERIFY2(ownerOnlyPermissions(path, false), qPrintable(path));
    }

    qunsetenv("CHUI_HISTORY_DIR");
    if (!savedDir.isEmpty())
        qputenv("CHUI_HISTORY_DIR", savedDir);

    QVERIFY(result.ok);
    QVERIFY(!result.snapshotId.isEmpty());
    QCOMPARE(snaps, 1);
#endif
}

void TestFileTools::editRejectsAmbiguousFind()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.cpp"),
                                   QByteArrayLiteral("int x = 1;\nint y = 2;\nint x = 1;\n"));
    QVERIFY(!path.isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("int x = 1;"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int x = 3;"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);

    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("2 раз")));
    // Файл не тронут: неоднозначная правка не пишет половину.
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int x = 1;\nint y = 2;\nint x = 1;\n"));
}

void TestFileTools::editKeepsCrlfAndBom()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Файл в CRLF с BOM: правка одного слова не должна переписать весь файл.
    const QByteArray original = QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\ntwo\r\n");
    QVERIFY(!writeFile(dir, QStringLiteral("win.txt"), original).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("win.txt"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("one\ntwo"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("one\nthree"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(result.ok);

    QFile file(dir.filePath(QStringLiteral("win.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    QVERIFY(bytes.startsWith("\xEF\xBB\xBF"));
    QCOMPARE(bytes, QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\nthree\r\n"));
}

void TestFileTools::editAcceptsLfFindInCrlfFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("win.cpp"),
                       QByteArrayLiteral("#include <a>\r\nint main()\r\n{\r\n}\r\n"))
                 .isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("win.cpp"));
    // Модель видит \n после read_file — на диске CRLF, но find должен совпасть.
    arguments.insert(QStringLiteral("find"), QStringLiteral("int main()\n{"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int main()\n{\n    return 0;"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(result.ok);

    QFile file(dir.filePath(QStringLiteral("win.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    QVERIFY(bytes.contains("\r\n    return 0;\r\n"));
    QVERIFY(!bytes.contains("\n    return 0;\n"));
}

void TestFileTools::editBatchIsAtomic()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("alpha\nbeta\ngamma\n");
    QVERIFY(!writeFile(dir, QStringLiteral("b.txt"), original).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonArray edits;
    edits.append(QJsonObject{{QStringLiteral("find"), QStringLiteral("alpha")},
                             {QStringLiteral("replace"), QStringLiteral("ALPHA")}});
    // Вторая правка не находится — пакет не должен применить первую.
    edits.append(QJsonObject{{QStringLiteral("find"), QStringLiteral("delta")},
                             {QStringLiteral("replace"), QStringLiteral("DELTA")}});
    QJsonObject arguments = toolArgs(QStringLiteral("b.txt"));
    arguments.insert(QStringLiteral("edits"), edits);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("правка 2 из 2")));

    QFile file(dir.filePath(QStringLiteral("b.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
}

// Правка тела символа: адрес — имя из file_skeleton, а не дословный find.
// Скобки, отступ и конец объявления берёт файл, поэтому модель не копирует
// старый текст и не промахивается отступом.
void TestFileTools::editSymbolBodyKeepsBracesAndIndent()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Объявление в классе и определение ниже: правится определение, то есть то,
    // у которого есть тело.
    const QByteArray original = QByteArrayLiteral("class Widget\n"
                                                  "{\n"
                                                  "public:\n"
                                                  "    void paint();\n"
                                                  "};\n"
                                                  "\n"
                                                  "void Widget::paint()\n"
                                                  "{\n"
                                                  "    old();\n"
                                                  "}\n");
    QVERIFY(!writeFile(dir, QStringLiteral("w.cpp"), original).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("w.cpp"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("paint"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("first();\nsecond();"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));

    QFile file(dir.filePath(QStringLiteral("w.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QByteArray bytes = file.readAll();
    QVERIFY(bytes.contains("    void paint();"));
    QVERIFY2(bytes.contains("{\n    first();\n    second();\n}\n"), bytes.constData());
    QVERIFY(!bytes.contains("old()"));
    file.close();

    // Тот же символ с уже отступленным телом: отступ не удваивается.
    arguments = toolArgs(QStringLiteral("w.cpp"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("Widget::paint"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("    third();\n"));
    const FileTools::Result second =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(second.ok, qPrintable(second.output));
    QVERIFY(file.open(QIODevice::ReadOnly));
    bytes = file.readAll();
    QVERIFY2(bytes.contains("{\n    third();\n}\n"), bytes.constData());
}

// Правка объявления целиком: replace вместо body. Хвост файла остаётся на месте,
// а строка с объявлением не задваивается.
void TestFileTools::editSymbolReplacesWholeNode()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("void run()\n"
                                                  "{\n"
                                                  "    a();\n"
                                                  "}\n"
                                                  "\n"
                                                  "// хвост\n");
    QVERIFY(!writeFile(dir, QStringLiteral("r.cpp"), original).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("r.cpp"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("run"));
    arguments.insert(QStringLiteral("replace"),
                     QStringLiteral("void run(int count)\n{\n    b(count);\n}"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));

    QFile file(dir.filePath(QStringLiteral("r.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("void run(int count)\n"
                                               "{\n"
                                               "    b(count);\n"
                                               "}\n"
                                               "\n"
                                               "// хвост\n"));
}

// Перегрузки: два объявления с телом и одним именем — адрес неоднозначен, и
// угадывать нечего. Отказ называет строки, а файл не меняется.
void TestFileTools::editSymbolRefusesOverload()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("void run(int a)\n"
                                                  "{\n"
                                                  "    one();\n"
                                                  "}\n"
                                                  "\n"
                                                  "void run(double b)\n"
                                                  "{\n"
                                                  "    two();\n"
                                                  "}\n");
    QVERIFY(!writeFile(dir, QStringLiteral("o.cpp"), original).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("o.cpp"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("run"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("three();"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY2(result.output.contains(QStringLiteral("есть в 2 местах")), qPrintable(result.output));
    QVERIFY(result.output.contains(QStringLiteral("строки 1-4")));
    QFile file(dir.filePath(QStringLiteral("o.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
}

// Ненайденный символ отвечает списком объявлений файла: без него модель гадает
// имя и тратит на это шаг.
void TestFileTools::editSymbolSuggestsNames()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("s.cpp"),
                       QByteArrayLiteral("class Widget\n"
                                         "{\n"
                                         "public:\n"
                                         "    void paint();\n"
                                         "};\n"))
                 .isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("s.cpp"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("repaint"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("x();"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY2(result.output.contains(QStringLiteral("не найден")), qPrintable(result.output));
    QVERIFY2(result.output.contains(QStringLiteral("Widget::paint")), qPrintable(result.output));
}

// Язык без грамматики: структурная адресация честно отказывает и называет то,
// что работает всегда, — find и номера строк.
void TestFileTools::editSymbolWithoutGrammarRefuses()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("n.txt"), QByteArrayLiteral("one\ntwo\n")).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("n.txt"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("one"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("three"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY2(result.output.contains(QStringLiteral("start_line/end_line")),
             qPrintable(result.output));
}

// Диапазон строк — третий адрес правки: номера из read_file. Строки заменяются
// целиком, и в выводе видно, что именно легло на диск.
void TestFileTools::editLinesReplaceRange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("l.txt"), QByteArrayLiteral("alpha\nbeta\ngamma\ndelta\n"))
             .isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("l.txt"));
    arguments.insert(QStringLiteral("start_line"), 2);
    arguments.insert(QStringLiteral("end_line"), 3);
    arguments.insert(QStringLiteral("replace"), QStringLiteral("BETA\nGAMMA"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));

    QFile file(dir.filePath(QStringLiteral("l.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("alpha\nBETA\nGAMMA\ndelta\n"));
    // Диф в ответе: модель видит результат, не перечитывая файл.
    QVERIFY2(result.output.contains(QStringLiteral("@@ строки 2")), qPrintable(result.output));
    QVERIFY(result.output.contains(QStringLiteral("- beta")));
    QVERIFY(result.output.contains(QStringLiteral("+ BETA")));
}

// Строка за концом файла — отказ, а не молчаливое обрезание диапазона.
void TestFileTools::editLinesOutsideFileRefuses()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("l.txt"), QByteArrayLiteral("one\n")).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("l.txt"));
    arguments.insert(QStringLiteral("start_line"), 3);
    arguments.insert(QStringLiteral("replace"), QStringLiteral("x"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY2(result.output.contains(QStringLiteral("вне файла")), qPrintable(result.output));
}

// Пакет структурных правок: границы считаются по исходному тексту и применяются
// от конца к началу, поэтому правка выше не съезжает от правки ниже.
void TestFileTools::editSymbolBatchAppliesFromEnd()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("class A\n"
                                                  "{\n"
                                                  "public:\n"
                                                  "    void one()\n"
                                                  "    {\n"
                                                  "        a();\n"
                                                  "    }\n"
                                                  "\n"
                                                  "    void two()\n"
                                                  "    {\n"
                                                  "        b();\n"
                                                  "    }\n"
                                                  "};\n");
    QVERIFY(!writeFile(dir, QStringLiteral("b.cpp"), original).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonArray edits;
    edits.append(QJsonObject{{QStringLiteral("symbol"), QStringLiteral("one")},
                             {QStringLiteral("body"), QStringLiteral("first();\nsecond();")}});
    edits.append(QJsonObject{{QStringLiteral("symbol"), QStringLiteral("two")},
                             {QStringLiteral("body"), QStringLiteral("third();")}});
    QJsonObject arguments = toolArgs(QStringLiteral("b.cpp"));
    arguments.insert(QStringLiteral("edits"), edits);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));
    QVERIFY2(result.output.contains(QStringLiteral("правок 2")), qPrintable(result.output));

    QFile file(dir.filePath(QStringLiteral("b.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    QVERIFY2(bytes.contains("{\n        first();\n        second();\n    }"), bytes.constData());
    QVERIFY2(bytes.contains("{\n        third();\n    }"), bytes.constData());
}

// Смешивать адреса в одном пакете нельзя: вторая правка считалась бы по
// координатам, съехавшим от первой.
void TestFileTools::editRefusesMixedBatch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("alpha\nbeta\n");
    QVERIFY(!writeFile(dir, QStringLiteral("m.txt"), original).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonArray edits;
    edits.append(QJsonObject{{QStringLiteral("find"), QStringLiteral("alpha")},
                             {QStringLiteral("replace"), QStringLiteral("ALPHA")}});
    edits.append(QJsonObject{{QStringLiteral("start_line"), 2},
                             {QStringLiteral("replace"), QStringLiteral("BETA")}});
    QJsonObject arguments = toolArgs(QStringLiteral("m.txt"));
    arguments.insert(QStringLiteral("edits"), edits);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY2(result.output.contains(QStringLiteral("смешаны")), qPrintable(result.output));
    QFile file(dir.filePath(QStringLiteral("m.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
}

// Python: тело — блок без скобок, отступ остаётся синтаксисом, а не украшением.
void TestFileTools::editSymbolPythonBody()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("p.py"),
                       QByteArrayLiteral("class A:\n"
                                         "    def run(self):\n"
                                         "        return 1\n"))
                 .isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("p.py"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("run"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("return 2"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));
    QFile file(dir.filePath(QStringLiteral("p.py")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("class A:\n"
                                               "    def run(self):\n"
                                               "        return 2\n"));
}

// QML: тело функции в фигурных скобках разворачивается в блок с отступом файла,
// а имя символа включает контейнеры объектов.
void TestFileTools::editSymbolQmlBody()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("Panel.qml"),
                       QByteArrayLiteral("Island {\n"
                                         "    ColumnLayout {\n"
                                         "        function helper() { return 1 }\n"
                                         "    }\n"
                                         "}\n"))
                 .isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("Panel.qml"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("Island::ColumnLayout::helper"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("return 2"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));
    QFile file(dir.filePath(QStringLiteral("Panel.qml")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    QVERIFY2(bytes.contains("        function helper() {\n"
                            "            return 2\n"
                            "        }"),
             bytes.constData());
}

void TestFileTools::writeNeedsFullAccess()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FileTools::Context context{dir.path(), QStringLiteral("ask")};
    QJsonObject arguments = toolArgs(QStringLiteral("new.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("text"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.startsWith(QStringLiteral("запись запрещена")));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("new.txt"))));
}

void TestFileTools::skeletonQmlNested()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString qml = QStringLiteral("import QtQuick\n"
                                       "Island {\n"
                                       "    property string title: \"t\"\n"
                                       "    ColumnLayout {\n"
                                       "        function helper() { return 1 }\n"
                                       "        Item {\n"
                                       "            Rectangle { }\n"
                                       "        }\n"
                                       "    }\n"
                                       "}\n");
    QVERIFY(!writeFile(dir, QStringLiteral("Panel.qml"), qml.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("Panel.qml")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("Island {")));
    QVERIFY(result.output.contains(QStringLiteral("ColumnLayout {")));
    QVERIFY(result.output.contains(QStringLiteral("property string title")));
    QVERIFY(result.output.contains(QStringLiteral("function helper()")));
}

// AST: сигнатура, разнесённая на строки, склеивается в одну, а тело функции
// в скелет не попадает — эвристика по отступам такие строки пропускала.
void TestFileTools::skeletonMultiLineSignature()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: cpp-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString cpp = QStringLiteral("class Widget {\n"
                                       "    void target(int a,\n"
                                       "                int b) const {\n"
                                       "        secretCall(a, b);\n"
                                       "    }\n"
                                       "};\n");
    QVERIFY(!writeFile(dir, QStringLiteral("widget.h"), cpp.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("widget.h")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("class Widget {")));
    QVERIFY(result.output.contains(QStringLiteral("void target(int a, int b) const {")));
    QVERIFY(!result.output.contains(QStringLiteral("secretCall")));
}

// Инициализатор поля с лямбдой — не ложная строка: тело лямбды отрезается
// узлом, а не первым «{» в тексте.
void TestFileTools::skeletonSkipsLambdaBody()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: cpp-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString cpp = QStringLiteral("struct Holder {\n"
                                       "    std::function<void(int)> cb = [this](int v) {\n"
                                       "        counter += v;\n"
                                       "    };\n"
                                       "    int size = 0;\n"
                                       "};\n");
    QVERIFY(!writeFile(dir, QStringLiteral("holder.h"), cpp.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("holder.h")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("cb = [this](int v) {")));
    QVERIFY(!result.output.contains(QStringLiteral("counter += v")));
    QVERIFY(result.output.contains(QStringLiteral("int size = 0;")));
}

void TestFileTools::skeletonPythonDecoratorAndMultiline()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: python-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString py = QStringLiteral("class Store(Base):\n"
                                      "    def put(self, key,\n"
                                      "            value):\n"
                                      "        hidden = 1\n"
                                      "        return value\n"
                                      "\n"
                                      "@cached\n"
                                      "def helper(a):\n"
                                      "    return a\n");
    QVERIFY(!writeFile(dir, QStringLiteral("store.py"), py.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("store.py")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("class Store(Base):")));
    QVERIFY(result.output.contains(QStringLiteral("def put(self, key, value):")));
    QVERIFY(result.output.contains(QStringLiteral("@cached")));
    QVERIFY(result.output.contains(QStringLiteral("def helper(a):")));
    QVERIFY(!result.output.contains(QStringLiteral("hidden")));
}

void TestFileTools::skeletonJsExportArrow()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: js-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString js = QStringLiteral("export const sum = (a,\n"
                                      "                    b) => a + b;\n"
                                      "export function run(x) {\n"
                                      "    internal(x);\n"
                                      "}\n"
                                      "const hidden = { deep: 1 };\n");
    QVERIFY(!writeFile(dir, QStringLiteral("api.js"), js.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("api.js")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("export const sum = (a, b) => a + b;")));
    QVERIFY(result.output.contains(QStringLiteral("export function run(x) {")));
    QVERIFY(!result.output.contains(QStringLiteral("internal(x)")));
    QVERIFY(!result.output.contains(QStringLiteral("hidden")));
}

// BOM и CRLF снимаются до разбора: иначе первый узел начинается с U+FEFF
// и сигнатура первого объявления выглядит мусором.
// TypeScript — своя грамматика (не JS): интерфейсы, типы и сигнатуры без тел
// в JS-разборе были бы ошибками, и скелет свалился бы на эвристику.
void TestFileTools::skeletonTypescript()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: ts-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString ts = QStringLiteral("export interface Point {\n"
                                      "    x: number;\n"
                                      "    y: number;\n"
                                      "}\n"
                                      "type Id = string;\n"
                                      "export class Store implements Point {\n"
                                      "    x = 0;\n"
                                      "    constructor(private readonly name: string) {}\n"
                                      "    save(): void {\n"
                                      "        hidden();\n"
                                      "    }\n"
                                      "}\n");
    QVERIFY(!writeFile(dir, QStringLiteral("store.ts"), ts.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("store.ts")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("export interface Point {")));
    QVERIFY(result.output.contains(QStringLiteral("type Id = string;")));
    QVERIFY(result.output.contains(QStringLiteral("export class Store implements Point {")));
    QVERIFY(result.output.contains(QStringLiteral("save(): void {")));
    // Тело метода в скелет не попадает.
    QVERIFY(!result.output.contains(QStringLiteral("hidden")));
}

void TestFileTools::skeletonKeepsBomOutOfSignature()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: cpp-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray raw =
        QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("void first() {\r\n}\r\n");
    QVERIFY(!writeFile(dir, QStringLiteral("bom.cpp"), raw).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("bom.cpp")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("1|void first() {")));
    QVERIFY(!result.output.contains(QChar(0xFEFF)));
}

// Список инициализации конструктора: «{» в нём — инициализатор поля, а не
// тело. Срез по первому «{» отрезал у такой сигнатуры конец.
void TestFileTools::skeletonCtorInitListBrace()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: cpp-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString cpp = QStringLiteral("struct Vec {\n"
                                       "    Vec() : m_x(0), m_arr{1, 2, 3} {}\n"
                                       "    int m_x;\n"
                                       "    int m_arr[3];\n"
                                       "};\n");
    QVERIFY(!writeFile(dir, QStringLiteral("vec.cpp"), cpp.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("vec.cpp")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("Vec() : m_x(0), m_arr{1, 2, 3} {")));
    QVERIFY(result.output.contains(QStringLiteral("int m_arr[3];")));
}

// Qt-макросы пишут без точки с запятой, и разбор уезжал: класс вместе с
// Q_PROPERTY пропадал из скелета целиком. Догоняющие «;» расставляются без
// сдвига строк — по номерам из скелета потом идут read_file и edit_file.
void TestFileTools::skeletonQtMacrosSurvive()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: cpp-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString h = QStringLiteral("Q_DECLARE_METATYPE(QVector<int>)\n"
                                     "\n"
                                     "class Panel : public QObject {\n"
                                     "    Q_OBJECT\n"
                                     "    Q_PROPERTY(int count\n"
                                     "               READ count\n"
                                     "               NOTIFY countChanged)\n"
                                     "    QML_ELEMENT\n"
                                     "public:\n"
                                     "    Q_INVOKABLE void reload();\n"
                                     "};\n");
    QVERIFY(!writeFile(dir, QStringLiteral("panel.h"), h.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("panel.h")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("Q_DECLARE_METATYPE(QVector<int>)")));
    QVERIFY(result.output.contains(QStringLiteral("class Panel : public QObject {")));
    QVERIFY(result.output.contains(QStringLiteral("Q_OBJECT")));
    QVERIFY(result.output.contains(
        QStringLiteral("Q_PROPERTY(int count READ count NOTIFY countChanged)")));
    QVERIFY(result.output.contains(QStringLiteral("QML_ELEMENT")));
    QVERIFY(result.output.contains(QStringLiteral("Q_INVOKABLE void reload();")));
}

// Параметры шаблона — часть сигнатуры: без префикса шаблонный класс не
// отличить от обычного, а requires-условие терялось вовсе.
void TestFileTools::skeletonTemplatePrefix()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: cpp-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString cpp = QStringLiteral("template <typename T>\n"
                                       "struct Outer {\n"
                                       "    template <typename U>\n"
                                       "    void put(U value);\n"
                                       "};\n"
                                       "\n"
                                       "template <typename T>\n"
                                       "requires std::integral<T>\n"
                                       "T clamp(T v) { return v; }\n");
    QVERIFY(!writeFile(dir, QStringLiteral("outer.h"), cpp.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("outer.h")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("template <typename T> struct Outer {")));
    QVERIFY(result.output.contains(QStringLiteral("template <typename U> void put(U value);")));
    QVERIFY(result.output.contains(
        QStringLiteral("template <typename T> requires std::integral<T> T clamp(T v) {")));
}

// «module» — имя и у declare-объявления, и ключевого слова внутри него: пока
// безымянные токены не отсеивались, строка выводилась дважды.
void TestFileTools::skeletonTsAmbientModuleOnce()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: ts-скелет строится эвристикой");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString ts = QStringLiteral("declare module \"ext\" {\n"
                                      "    export function f(a: string): number;\n"
                                      "}\n");
    QVERIFY(!writeFile(dir, QStringLiteral("ext.d.ts"), ts.toUtf8()).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("ext.d.ts")));
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("module \"ext\" {")));
    QCOMPARE(int(result.output.count(QStringLiteral("module"))), 1);
}

// Скелет читает файл целиком — и потолок у него тот же, что у обзора по маске
// (kGlobHashLimit): минифицированная сборка в 40 МБ иначе тянулась бы в память
// ради 150 сигнатур. Выше потолка — честный отказ с советом читать диапазоном:
// скелет по первым килобайтам выглядел бы полной картой файла.
void TestFileTools::skeletonRefusesHugeFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeSparseFile(dir, QStringLiteral("huge.cpp"), FileTools::kGlobHashLimit + 1024);
    QVERIFY(!path.isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::run(context, QStringLiteral("file_skeleton"),
                                                    toolArgs(QStringLiteral("huge.cpp")));
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("read_file")));
    QVERIFY(result.output.contains(QStringLiteral("КБ")));
}

// Ремонт макросов (Q_OBJECT без «;») сдвигает разбор: границы символа обязаны
// вернуться к исходному тексту, иначе правка попадёт в соседнюю строку.
void TestFileTools::editSymbolAfterQtMacro()
{
    if (!Skeleton::compiledIn())
        QSKIP("сборка без tree-sitter: символов нет");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("class A : public QObject\n"
                                                  "{\n"
                                                  "    Q_OBJECT\n"
                                                  "public:\n"
                                                  "    void run();\n"
                                                  "};\n"
                                                  "\n"
                                                  "void A::run()\n"
                                                  "{\n"
                                                  "    x();\n"
                                                  "}\n");
    QVERIFY(!writeFile(dir, QStringLiteral("m.cpp"), original).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("m.cpp"));
    arguments.insert(QStringLiteral("symbol"), QStringLiteral("A::run"));
    arguments.insert(QStringLiteral("body"), QStringLiteral("y();"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));
    QFile file(dir.filePath(QStringLiteral("m.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("class A : public QObject\n"
                                               "{\n"
                                               "    Q_OBJECT\n"
                                               "public:\n"
                                               "    void run();\n"
                                               "};\n"
                                               "\n"
                                               "void A::run()\n"
                                               "{\n"
                                               "    y();\n"
                                               "}\n"));
}

void TestFileTools::searchFindsLine()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("src")));
    QVERIFY(!writeFile(dir, QStringLiteral("src/a.cpp"),
                       QByteArrayLiteral("void one();\nvoid target();\n"))
                 .isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("."));
    arguments.insert(QStringLiteral("query"), QStringLiteral("TARGET"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("search_text"), arguments);
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("src/a.cpp:2:")));
}

namespace {
// Отпечаток из шапки read_file: «…, sha1=<40 hex>)».
QString sha1FromOutput(const QString &output)
{
    const int at = output.indexOf(QStringLiteral("sha1="));
    if (at < 0)
        return QString();
    return output.mid(at + 5, 40);
}
} // namespace

// read_file отдаёт модели отпечаток содержимого — с ним edit_file понимает,
// что правка ложится поверх устаревшего чтения.
void TestFileTools::readStampsSha1()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    QVERIFY(result.ok);
    const QString stamp = sha1FromOutput(result.output);
    QCOMPARE(stamp.size(), 40);
    QVERIFY(stamp.toLower() == stamp);
    // Отпечаток считается по байтам на диске — тот же, что увидит edit_file.
    QCOMPARE(stamp, QString::fromLatin1(QCryptographicHash::hash(QByteArrayLiteral("int x = 1;\n"),
                                                                 QCryptographicHash::Sha1)
                                            .toHex()));
}

void TestFileTools::editRejectsStaleRead()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    const QString stamp = sha1FromOutput(read.output);
    QVERIFY(!stamp.isEmpty());

    // Между чтением и правкой файл изменили снаружи (другое окно, git, человек).
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 2;\n")).isEmpty());

    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("int x = 1;"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int x = 3;"));
    arguments.insert(QStringLiteral("base_sha1"), stamp);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);

    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("изменился после чтения")));
    QVERIFY(result.output.contains(QStringLiteral("перечитай файл")));
    // Чужие изменения целы: устаревшая правка не пишет вовсе.
    QFile file(dir.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int x = 2;\n"));
}

void TestFileTools::editAcceptsMatchingBase()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    const QString stamp = sha1FromOutput(read.output);
    QVERIFY(!stamp.isEmpty());

    // Отпечаток совпал — правка идёт; без base_sha1 поведение прежнее.
    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("int x = 1;"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int x = 3;"));
    arguments.insert(QStringLiteral("base_sha1"), stamp);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(result.ok);

    QFile file(dir.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int x = 3;\n"));
}

// Перезапись существующего файла без отпечатка запрещена: иначе write_file
// остаётся дырой в защите, которая уже работает у edit_file.
void TestFileTools::writeNeedsBaseForExisting()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArrayLiteral("one\n");
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), original).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("two\n"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("уже существует")));

    QFile file(dir.filePath(QStringLiteral("a.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
}

// Явный флаг «писать заново» — второй законный путь: модель может заменить
// файл целиком, но обязана сказать это, а не сделать молча.
void TestFileTools::writeOverwriteBypassesBase()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("two\n"));
    arguments.insert(QStringLiteral("overwrite"), true);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("перезапись")));

    QFile file(dir.filePath(QStringLiteral("a.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("two\n"));
}

void TestFileTools::writeRejectsStaleRead()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    const QString stamp = sha1FromOutput(read.output);
    QVERIFY(!stamp.isEmpty());

    // Файл изменили снаружи: запись поверх устаревшего чтения не проходит.
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 2;\n")).isEmpty());

    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("int x = 3;\n"));
    arguments.insert(QStringLiteral("base_sha1"), stamp);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("изменился после чтения")));

    QFile file(dir.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int x = 2;\n"));
}

// Новый файл — не конфликт: base_sha1 не нужен, отпечаток при этом не
// принимается (он относится к другому файлу).
void TestFileTools::writeCreatesNewWithoutBase()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};

    QJsonObject arguments = toolArgs(QStringLiteral("src/new.cpp"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("int main() {}\n"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("новый файл")));

    QFile file(dir.filePath(QStringLiteral("src/new.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int main() {}\n"));

    QJsonObject stale = toolArgs(QStringLiteral("other.cpp"));
    stale.insert(QStringLiteral("content"), QStringLiteral("x\n"));
    stale.insert(QStringLiteral("base_sha1"), QString(40, QLatin1Char('a')));
    const FileTools::Result rejected = FileTools::run(context, QStringLiteral("write_file"), stale);
    QVERIFY(!rejected.ok);
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("other.cpp"))));
}

// Перезапись поверх прочитанного сохраняет BOM и CRLF: иначе write_file
// давал бы diff на весь файл там, где edit_file уже аккуратен.
void TestFileTools::writeKeepsCrlfOnOverwrite()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("win.txt"),
                       QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\ntwo\r\n"))
                 .isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("win.txt")));
    const QString stamp = sha1FromOutput(read.output);
    QVERIFY(!stamp.isEmpty());

    QJsonObject arguments = toolArgs(QStringLiteral("win.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("one\nthree\n"));
    arguments.insert(QStringLiteral("base_sha1"), stamp);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(result.ok);

    QFile file(dir.filePath(QStringLiteral("win.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\nthree\r\n"));
}

// ── Журнал чтения: run_command в обход base_sha1 ─────────────────────────────
// read_file отдаёт не только отпечаток в шапке, но и запись для журнала
// контроллера: ключ — путь от корня, отпечаток — то, что модель видела.
void TestFileTools::readReportsJournalStamp()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString absolute =
        writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n"));
    QVERIFY(!absolute.isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    // Ключ журнала не зависит от того, как модель назвала путь: абсолютный
    // и относительный дают одну запись.
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(absolute));
    QVERIFY(result.ok);
    QCOMPARE(result.stampPath, QStringLiteral("a.cpp"));
    QCOMPARE(result.stamp, sha1FromOutput(result.output));
}

// Тот же диапазон того же файла, уже отданный модели в этом ходе, второй раз
// текстом не едет: модель его прочитала, а шаг с 12 КБ стоил бы ≈3 тыс.
// токенов ещё раз. Право на дедуп даёт журнал диапазонов (Context::readCovers).
void TestFileTools::readSameRangeTwiceIsShort()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList lines;
    for (int i = 1; i <= 60; ++i)
        lines.append(QStringLiteral("int value%1 = %1;").arg(i));
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), lines.join('\n').toUtf8()).isEmpty());

    FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject range = toolArgs(QStringLiteral("a.cpp"));
    range.insert(QStringLiteral("start_line"), 10);
    range.insert(QStringLiteral("end_line"), 30);
    const FileTools::Result first = FileTools::run(context, QStringLiteral("read_file"), range);
    QVERIFY(first.ok);
    QVERIFY(first.output.contains(QStringLiteral("10|int value10 = 10;")));
    // Диапазон, который вызов отдал модели, — по нему и работает дедуп.
    QCOMPARE(first.readFirst, 10);
    QCOMPARE(first.readLast, 30);
    context.readCovers.insert(
        first.stampPath,
        FileTools::coverMerge(QString(), first.stamp, first.readFirst, first.readLast));

    // Тот же диапазон — шапка вместо текста: ни строк, ни цены.
    const FileTools::Result second = FileTools::run(context, QStringLiteral("read_file"), range);
    QVERIFY(second.ok);
    QVERIFY(second.output.contains(QStringLiteral("без изменений")));
    QVERIFY(!second.output.contains(QStringLiteral("int value10 = 10;")));
    QVERIFY(second.output.size() < 300);

    // Другой диапазон того же файла — полноценное чтение: в диалоге его нет.
    QJsonObject wider = toolArgs(QStringLiteral("a.cpp"));
    wider.insert(QStringLiteral("start_line"), 10);
    wider.insert(QStringLiteral("end_line"), 40);
    const FileTools::Result third = FileTools::run(context, QStringLiteral("read_file"), wider);
    QVERIFY(third.ok);
    QVERIFY(third.output.contains(QStringLiteral("10|int value10 = 10;")));

    // Файл изменился — старый диапазон к новому тексту не относится.
    QStringList changed = lines;
    changed[4] = QStringLiteral("int value5 = 555;");
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), changed.join('\n').toUtf8()).isEmpty());
    const FileTools::Result fourth = FileTools::run(context, QStringLiteral("read_file"), range);
    QVERIFY(fourth.ok);
    QVERIFY(fourth.output.contains(QStringLiteral("10|int value10 = 10;")));
}

void TestFileTools::coverJournalRanges()
{
    const QString stamp = QStringLiteral("a1b2");
    QString cover = FileTools::coverMerge(QString(), stamp, 10, 60);
    QVERIFY(FileTools::coverContains(cover, stamp, 10, 60));
    // Вложенный диапазон покрыт, выходящий за записанный — нет.
    QVERIFY(FileTools::coverContains(cover, stamp, 20, 40));
    QVERIFY(!FileTools::coverContains(cover, stamp, 5, 60));
    QVERIFY(!FileTools::coverContains(cover, stamp, 10, 61));
    // Другой отпечаток — файл менялся, журнал к нему не относится.
    QVERIFY(!FileTools::coverContains(cover, QStringLiteral("ffff"), 10, 60));

    // Второй диапазон дописывается и не теряет первый.
    cover = FileTools::coverMerge(cover, stamp, 100, 120);
    QVERIFY(FileTools::coverContains(cover, stamp, 10, 60));
    QVERIFY(FileTools::coverContains(cover, stamp, 100, 120));
    // Повтор того же диапазона запись не дублирует.
    cover = FileTools::coverMerge(cover, stamp, 100, 120);
    QCOMPARE(cover.count(QLatin1Char(';')) + 1, 2);
    // Новый отпечаток начинает журнал заново: старые диапазоны врут про текст.
    cover = FileTools::coverMerge(cover, QStringLiteral("ffff"), 1, 5);
    QVERIFY(!FileTools::coverContains(cover, stamp, 10, 60));
    QVERIFY(FileTools::coverContains(cover, QStringLiteral("ffff"), 1, 5));
    // Пустая запись — не покрытие ни для чего.
    QVERIFY(!FileTools::coverContains(QString(), stamp, 1, 1));
}

// Команда (git checkout, скрипт) меняет файл в обход отпечатка модели: раньше
// это ловилось только при переданном base_sha1, а правка без него затирала
// чужое содержимое. Теперь сверяется журнал последнего чтения.
void TestFileTools::editWithoutBaseRejectsCommandChange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    QVERIFY(!read.stamp.isEmpty());
    // Контроллер запомнил чтение — именно это делает startFileTool.
    context.readStamps.insert(read.stampPath, read.stamp);

    // Между чтением и правкой отработала run_command.
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 2;\n")).isEmpty());

    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("int x = 1;"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int x = 3;"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);

    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("изменился после чтения")));
    QVERIFY(result.output.contains(QStringLiteral("run_command")));
    QFile file(dir.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int x = 2;\n"));
}

// Журнал не мешает законной правке: файл после чтения не менялся, base_sha1
// можно не передавать — поведение прежнее.
void TestFileTools::editWithoutBaseAcceptsFreshRead()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    context.readStamps.insert(read.stampPath, read.stamp);

    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("int x = 1;"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int x = 3;"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(result.ok);

    QFile file(dir.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int x = 3;\n"));
}

// Своя правка обновляет журнал: серия правок без base_sha1 не упирается в
// отпечаток, снятый до первой из них.
void TestFileTools::editUpdatesJournal()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x = 1;\n")).isEmpty());

    FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.cpp")));
    context.readStamps.insert(read.stampPath, read.stamp);

    QJsonObject arguments = toolArgs(QStringLiteral("a.cpp"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("int x = 1;"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("int x = 3;"));
    const FileTools::Result first = FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(first.ok);
    QCOMPARE(first.stampPath, QStringLiteral("a.cpp"));
    // Отпечаток — уже записанного файла, а не прочитанного раньше.
    QCOMPARE(first.stamp,
             QString::fromLatin1(QCryptographicHash::hash(QByteArrayLiteral("int x = 3;\n"),
                                                          QCryptographicHash::Sha1)
                                     .toHex()));
    context.readStamps.insert(first.stampPath, first.stamp);

    QJsonObject second = toolArgs(QStringLiteral("a.cpp"));
    second.insert(QStringLiteral("find"), QStringLiteral("int x = 3;"));
    second.insert(QStringLiteral("replace"), QStringLiteral("int x = 4;"));
    QVERIFY(FileTools::run(context, QStringLiteral("edit_file"), second).ok);
}

// overwrite=true освобождает от base_sha1, но не от журнала: файл, изменённый
// командой после чтения, всё равно требует перечитать.
void TestFileTools::writeOverwriteRejectsCommandChange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.txt")));
    context.readStamps.insert(read.stampPath, read.stamp);

    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("two\n")).isEmpty());

    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("three\n"));
    arguments.insert(QStringLiteral("overwrite"), true);
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("изменился после чтения")));

    QFile file(dir.filePath(QStringLiteral("a.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("two\n"));
}

namespace {
// Файл по вложенному пути: каталоги создаются сами (writeFile пишет только
// в корень временного каталога).
bool putFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    return file.write(bytes) == bytes.size();
}
} // namespace

// Маска файлов: «**/» — на любую глубину, без неё — только свой каталог.
// Каталоги сборки и зависимостей пропускаются, за корень инструмент не выходит.
void TestFileTools::globFilesByMask()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString src = dir.path() + QStringLiteral("/src");
    const QString deep = src + QStringLiteral("/deep");
    QVERIFY(putFile(src + QStringLiteral("/a.h"), QByteArrayLiteral("// a")));
    QVERIFY(putFile(deep + QStringLiteral("/b.h"), QByteArrayLiteral("// b")));
    QVERIFY(putFile(dir.path() + QStringLiteral("/build/gen.h"), QByteArrayLiteral("// gen")));
    QVERIFY(putFile(dir.path() + QStringLiteral("/root.qml"), QByteArrayLiteral("Item {}")));

    QCOMPARE(FileTools::globFiles(dir.path(), QStringLiteral("**/*.h"), 50),
             (QStringList{src + QStringLiteral("/a.h"), deep + QStringLiteral("/b.h")}));
    QCOMPARE(FileTools::globFiles(dir.path(), QStringLiteral("src/*.h"), 50),
             QStringList{src + QStringLiteral("/a.h")});
    QCOMPARE(FileTools::globFiles(dir.path(), QStringLiteral("*.qml"), 50),
             QStringList{dir.path() + QStringLiteral("/root.qml")});
    // Потолок: маска на весь проект не должна тянуть всё в один ответ.
    QCOMPARE(FileTools::globFiles(dir.path(), QStringLiteral("**/*.h"), 1).size(), 1);
    // Абсолютный путь и «..» — пусто: инструмент работает только в проекте.
    QVERIFY(FileTools::globFiles(dir.path(), QStringLiteral("/etc/*.conf"), 10).isEmpty());
    QVERIFY(FileTools::globFiles(dir.path(), QStringLiteral("../*.h"), 10).isEmpty());
}

// read_files: обзор нескольких файлов одним вызовом, номера строк как у
// read_file, и честное напоминание, что для правки нужно точное чтение.
void TestFileTools::readFilesByMask()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(putFile(dir.path() + QStringLiteral("/src/one.cpp"),
                    QByteArrayLiteral("int one() {}\nint two() {}\n")));
    QVERIFY(putFile(dir.path() + QStringLiteral("/src/deep/two.cpp"),
                    QByteArrayLiteral("// второй\n")));

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const QJsonObject arguments{{QStringLiteral("pattern"), QStringLiteral("src/*.cpp")}};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_files"), arguments);
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("one.cpp")));
    QVERIFY(result.output.contains(QStringLiteral("int one() {}")));
    QVERIFY(result.output.contains(QStringLiteral("(2 строк")));
    QVERIFY(result.output.contains(QStringLiteral("1|int one")));
    // Обзор не заменяет точное чтение — об этом сказано прямо.
    QVERIFY(result.output.contains(QStringLiteral("read_file")));

    // Но sha1 в шапке настоящий: он совпадает с отпечатком read_file и годится
    // для edit_file.base_sha1 — иначе найденное обзором пришлось бы перечитывать
    // только ради отпечатка.
    const FileTools::Result full =
        FileTools::run(context, QStringLiteral("read_file"),
                       QJsonObject{{QStringLiteral("path"), QStringLiteral("src/one.cpp")}});
    QVERIFY(full.ok);
    QVERIFY(!full.stamp.isEmpty());
    QVERIFY(result.output.contains(QStringLiteral("sha1=") + full.stamp));
    const QJsonObject edit{{QStringLiteral("path"), QStringLiteral("src/one.cpp")},
                           {QStringLiteral("find"), QStringLiteral("int one() {}")},
                           {QStringLiteral("replace"), QStringLiteral("int one(int x) {}")},
                           {QStringLiteral("base_sha1"), full.stamp}};
    QVERIFY(FileTools::run(context, QStringLiteral("edit_file"), edit).ok);

    // Длинный файл обрезается по lines с подсказкой, с какой строки продолжать.
    QStringList many;
    for (int i = 0; i < 60; ++i)
        many.append(QStringLiteral("line %1").arg(i));
    QVERIFY(putFile(dir.path() + QStringLiteral("/src/long.cpp"),
                    many.join(QLatin1Char('\n')).toUtf8()));
    const QJsonObject cut{{QStringLiteral("pattern"), QStringLiteral("src/long.cpp")},
                          {QStringLiteral("lines"), 10}};
    const FileTools::Result short_ = FileTools::run(context, QStringLiteral("read_files"), cut);
    QVERIFY(short_.ok);
    QVERIFY(short_.output.contains(QStringLiteral("start_line=11")));

    // Ничего не нашлось — ошибка с маской, а не пустой ответ.
    const QJsonObject empty{{QStringLiteral("pattern"), QStringLiteral("src/*.h")}};
    QVERIFY(!FileTools::run(context, QStringLiteral("read_files"), empty).ok);
}

// Отбор по маске детерминирован: при потолке в ответ идут первые по алфавиту,
// а не те, что QDirIterator выдал первыми. Прежний срез по limit до sort()
// зависел от порядка обхода каталогов — на одном и том же дереве обзор
// показывал разные файлы.
void TestFileTools::globSelectsAlphabetically()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Каталог «zebra» создан первым: обход до него и доходит первым.
    QVERIFY(putFile(dir.path() + QStringLiteral("/zebra/x.cpp"), QByteArrayLiteral("// z")));
    QVERIFY(putFile(dir.path() + QStringLiteral("/aaa/y.cpp"), QByteArrayLiteral("// a")));

    QCOMPARE(FileTools::globFiles(dir.path(), QStringLiteral("**/*.cpp"), 1),
             QStringList{dir.path() + QStringLiteral("/aaa/y.cpp")});
}

// Обзор по маске — тоже чтение: отпечатки его файлов идут в журнал, и правка
// без base_sha1 после обзора сверяется с ними. Заодно потолок говорит, что
// файлов больше, а не молчит: раньше «12 файлов» и «12 из 300» для модели
// выглядели одинаково.
void TestFileTools::readFilesRegistersStamps()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(putFile(dir.path() + QStringLiteral("/src/a.cpp"), QByteArrayLiteral("int a() {}\n")));
    QVERIFY(putFile(dir.path() + QStringLiteral("/src/b.cpp"), QByteArrayLiteral("int b() {}\n")));

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const QJsonObject mask{{QStringLiteral("pattern"), QStringLiteral("src/*.cpp")},
                           {QStringLiteral("limit"), 1}};
    const FileTools::Result review = FileTools::run(context, QStringLiteral("read_files"), mask);
    QVERIFY(review.ok);
    QVERIFY(review.output.contains(QStringLiteral("файлов по маске больше 1")));

    // Отпечаток в журнале — тот же, что в шапке read_file этого файла.
    const FileTools::Result full =
        FileTools::run(context, QStringLiteral("read_file"),
                       QJsonObject{{QStringLiteral("path"), QStringLiteral("src/a.cpp")}});
    QVERIFY(!full.stamp.isEmpty());
    QCOMPARE(review.stamps.value(QStringLiteral("src/a.cpp")), full.stamp);

    // Файл изменён в обход инструментов после обзора: правка без base_sha1
    // упирается в журнал…
    QVERIFY(putFile(dir.path() + QStringLiteral("/src/a.cpp"),
                    QByteArrayLiteral("int a() { return 1; }\n")));
    const QJsonObject edit{{QStringLiteral("path"), QStringLiteral("src/a.cpp")},
                           {QStringLiteral("find"), QStringLiteral("return 1")},
                           {QStringLiteral("replace"), QStringLiteral("return 2")}};
    FileTools::Context reviewed = context;
    reviewed.readStamps = review.stamps;
    const FileTools::Result refused = FileTools::run(reviewed, QStringLiteral("edit_file"), edit);
    QVERIFY(!refused.ok);
    QVERIFY(refused.output.contains(QStringLiteral("изменился после чтения")));
    // …а с пустым журналом (до этой правки) та же правка проходила бы молча.
    QVERIFY(FileTools::run(context, QStringLiteral("edit_file"), edit).ok);
}

// Пометка об обрезке — часть бюджета: раньше она добавлялась поверх лимита,
// и обещанные килобайты вывода превращались в килобайты плюс пометку.
void TestFileTools::clipKeepsBudget()
{
    constexpr int limit = 200;
    const QString clipped = FileTools::clipToBytes(QString(1000, QChar(0x044F)), limit);
    QVERIFY(clipped.endsWith(QStringLiteral("… ответ обрезан")));
    QVERIFY2(FileTools::utf8Bytes(clipped) <= limit,
             qPrintable(QStringLiteral("%1 байт при бюджете %2")
                            .arg(FileTools::utf8Bytes(clipped))
                            .arg(limit)));
    // Текст, который влезает, не трогаем и пометкой не пугаем.
    const QString fits = QStringLiteral("короткий ответ");
    QCOMPARE(FileTools::clipToBytes(fits, limit), fits);
}

// Подсказка «продолжай с start_line» не вытесняется длинной шапкой: путь в
// глубоком дереве сам стоит сотни байт, и фиксированный резерв в 200 байт
// уступал ему место в бюджете — модель получала меньше строк, чем обещано,
// и не знала, откуда продолжать.
void TestFileTools::readKeepsTailHintOnDeepPath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QString deep = dir.path();
    for (int i = 0; i < 14; ++i)
        deep += QStringLiteral("/каталог-с-длинным-именем-%1").arg(i);
    QStringList lines;
    for (int i = 1; i <= 400; ++i)
        lines.append(QStringLiteral("%1:%2")
                         .arg(i, 4, 10, QLatin1Char('0'))
                         .arg(QString(90, QLatin1Char('x'))));
    const QString name = deep + QStringLiteral("/dense.cpp");
    QVERIFY(putFile(name, lines.join('\n').toUtf8()));

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const QJsonObject arguments{{QStringLiteral("path"), QDir(dir.path()).relativeFilePath(name)},
                                {QStringLiteral("start_line"), 1},
                                {QStringLiteral("end_line"), 400}};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(FileTools::utf8Bytes(result.output) <= FileTools::kToolClipLimit);
    QVERIFY(result.output.contains(QStringLiteral("продолжай с start_line=")));
}

// clipToBytes по всему выводу резал посреди строки и съедал хвост с
// «продолжай с…» — ровно то, по чему модель узнаёт, откуда читать дальше.
// Теперь строки отбрасываются с конца целиком: ответ влезает в потолок,
// каждая строка целая, а указатель называет первую непоказанную строку.
void TestFileTools::readClipsByLineBoundary()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList lines;
    for (int i = 1; i <= 400; ++i)
        lines.append(QStringLiteral("%1:%2")
                         .arg(i, 4, 10, QLatin1Char('0'))
                         .arg(QString(60, QLatin1Char('x'))));
    QVERIFY(putFile(dir.path() + QStringLiteral("/dense.cpp"), lines.join('\n').toUtf8()));

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const QJsonObject arguments{{QStringLiteral("path"), QStringLiteral("dense.cpp")},
                                {QStringLiteral("start_line"), 1},
                                {QStringLiteral("end_line"), 400}};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("read_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(FileTools::utf8Bytes(result.output) <= FileTools::kToolClipLimit);

    // Хвост с указателем на месте, и называет он первую непоказанную строку.
    const QRegularExpression pointer(QStringLiteral("продолжай с start_line=(\\d+)"));
    const QRegularExpressionMatch match = pointer.match(result.output);
    QVERIFY2(match.hasMatch(), qPrintable(result.output.right(200)));
    const int next = match.captured(1).toInt();
    QVERIFY(next > 1 && next <= 400);
    // Строка перед указателем показана целиком, следующая за ней — не показана.
    QVERIFY(result.output.contains(lines.at(next - 2)));
    QVERIFY(!result.output.contains(lines.at(next - 1)));

    // Ни одной резаной строки: у каждой строки тела — номер, «|» и ровно
    // столько символов содержимого, сколько в строке файла.
    const QStringList outLines = result.output.split(QLatin1Char('\n'));
    int numbered = 0;
    for (const QString &line : outLines) {
        const int bar = line.indexOf(QLatin1Char('|'));
        if (bar < 0)
            continue; // шапка и пометки
        QCOMPARE(line.mid(bar + 1).size(), lines.first().size());
        ++numbered;
    }
    QVERIFY(numbered > 10);
}

// find_references: «путь:строка: строка-контекст», путь от корня проекта,
// повторы на одной строке схлопнуты, лишние места — честной подписью.
namespace {
// Правка в форме LSP: строки и колонки с нуля, character — в единицах UTF-16.
QVariantMap serverEdit(int line, int character, int endLine, int endCharacter,
                       const QString &newText)
{
    return QVariantMap{{QStringLiteral("line"), line},
                       {QStringLiteral("character"), character},
                       {QStringLiteral("endLine"), endLine},
                       {QStringLiteral("endCharacter"), endCharacter},
                       {QStringLiteral("newText"), newText}};
}

} // namespace

// Правки сервера приходят без гарантии порядка и с координатами до правки:
// применяем от конца к началу, иначе вторая замена съехала бы на длину первой.
void TestFileTools::serverEditsApplyFromEnd()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int foo = 1;\nfoo++;\n"));
    QVERIFY(!path.isEmpty());

    // Нарочно в обратном порядке: файл должен получить обе замены.
    const QVariantList files{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("a.cpp")},
        {QStringLiteral("edits"), QVariantList{serverEdit(1, 0, 1, 3, QStringLiteral("bar")),
                                               serverEdit(0, 4, 0, 7, QStringLiteral("bar"))}}}};

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::applyServerEdits(context, files);
    QVERIFY2(result.ok, qPrintable(result.output));
    QCOMPARE(readFileText(path), QStringLiteral("int bar = 1;\nbar++;\n"));
    // Запись есть — отпечаток в журнал: следующая правка без base_sha1 не
    // должна упираться в устаревший sha1.
    QVERIFY(result.stamps.contains(QStringLiteral("a.cpp")));
    QVERIFY(result.output.contains(QStringLiteral("a.cpp")));
    // И он же — одним полем, как у edit_file: форматирование пишет файл ещё
    // раз уже после правки агента, и без этого откат отказывал бы «файл
    // изменён после правки» (ChatController::finishFormat).
    QCOMPARE(result.stampPath, QStringLiteral("a.cpp"));
    QCOMPARE(result.stamp, result.stamps.value(QStringLiteral("a.cpp")));
    QVERIFY(!result.stamp.isEmpty());
}

// BOM и CRLF — свойство файла, а не правки: сервер про них не знает и
// присылает чистый текст, а файл после переименования должен остаться прежним.
void TestFileTools::serverEditsKeepBomAndCrlf()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original(QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("int foo = 1;\r\n"));
    const QString path = writeFile(dir, QStringLiteral("crlf.cpp"), original);
    QVERIFY(!path.isEmpty());

    // Вся первая строка («int foo = 1;» — 12 символов) на новую.
    const QVariantList files{
        QVariantMap{{QStringLiteral("path"), QStringLiteral("crlf.cpp")},
                    {QStringLiteral("edits"),
                     QVariantList{serverEdit(0, 0, 0, 12, QStringLiteral("int baz = 1;"))}}}};
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result = FileTools::applyServerEdits(context, files);
    QVERIFY2(result.ok, qPrintable(result.output));

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    file.close();
    QVERIFY(bytes.startsWith("\xEF\xBB\xBF"));
    QVERIFY(bytes.contains("\r\n"));
    QVERIFY(bytes.contains("int baz = 1;"));
}

// Перекрытие и строка за концом файла — отказ целиком: половина правки хуже,
// чем никакой, а текст на диске мог разойтись с тем, что знает сервер.
void TestFileTools::serverEditsRejectOverlapAndOutside()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int foo = 1;\n"));
    QVERIFY(!path.isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};

    const QVariantList overlapped{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("b.cpp")},
        {QStringLiteral("edits"), QVariantList{serverEdit(0, 4, 0, 7, QStringLiteral("bar")),
                                               serverEdit(0, 6, 0, 9, QStringLiteral("baz"))}}}};
    const FileTools::Result first = FileTools::applyServerEdits(context, overlapped);
    QVERIFY(!first.ok);
    QVERIFY(first.output.contains(QStringLiteral("перекрываются")));
    QCOMPARE(readFileText(path), QStringLiteral("int foo = 1;\n"));

    const QVariantList outside{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("b.cpp")},
        {QStringLiteral("edits"), QVariantList{serverEdit(40, 0, 40, 1, QStringLiteral("x"))}}}};
    const FileTools::Result second = FileTools::applyServerEdits(context, outside);
    QVERIFY(!second.ok);
    QVERIFY(second.output.contains(QStringLiteral("вне файла")));
    QCOMPARE(readFileText(path), QStringLiteral("int foo = 1;\n"));
}

// Конец файла «строкой за последней» — законная позиция для серверов (так
// делает qmlls в textDocument/formatting), а вот любая строка дальше — по-прежнему
// ошибка: текст на диске мог разойтись с тем, что знает сервер.
void TestFileTools::serverEditsClampEndOfFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("d.qml"), QByteArrayLiteral("Item {}\n"));
    QVERIFY(!path.isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};

    // В файле одна строка с переводом строки: строки с номером 1 уже нет, а
    // «строка 2» — та самая позиция сразу за последней.
    const QVariantList whole{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("d.qml")},
        {QStringLiteral("edits"),
         QVariantList{serverEdit(0, 0, 2, 0, QStringLiteral("Item {\n    width: 1\n}\n"))}}}};
    const FileTools::Result result = FileTools::applyServerEdits(context, whole);
    QVERIFY2(result.ok, qPrintable(result.output));
    QCOMPARE(readFileText(path), QStringLiteral("Item {\n    width: 1\n}\n"));

    // А это уже не «следующая за последней», а выдуманная строка — отказ.
    const QVariantList outside{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("d.qml")},
        {QStringLiteral("edits"), QVariantList{serverEdit(0, 0, 5, 0, QStringLiteral("x"))}}}};
    const FileTools::Result second = FileTools::applyServerEdits(context, outside);
    QVERIFY(!second.ok);
    QVERIFY(second.output.contains(QStringLiteral("вне файла")));
    QCOMPARE(readFileText(path), QStringLiteral("Item {\n    width: 1\n}\n"));
}

// В режиме «Спрашивать» агент не пишет ничего — те же правила, что у
// edit_file/write_file: к серверу можно обратиться и там, но запись запрещена.
void TestFileTools::serverEditsNeedFullAccess()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("c.cpp"), QByteArrayLiteral("int foo = 1;\n"));
    QVERIFY(!path.isEmpty());

    const QVariantList files{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("c.cpp")},
        {QStringLiteral("edits"), QVariantList{serverEdit(0, 4, 0, 7, QStringLiteral("bar"))}}}};
    const FileTools::Context context{dir.path(), QStringLiteral("ask")};
    const FileTools::Result result = FileTools::applyServerEdits(context, files);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("запрещена")));
    QCOMPARE(readFileText(path), QStringLiteral("int foo = 1;\n"));
}

// Снимок прежнего текста: правка оставляет в истории байты «как было», и откат
// возвращает их побайтово — BOM и CRLF тоже, иначе diff врал бы на весь файл.
void TestFileTools::editSavesSnapshotForUndo()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\ntwo\r\n");
    QVERIFY(!writeFile(dir, QStringLiteral("win.txt"), original).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("win.txt"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("two"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("three"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(!result.snapshotId.isEmpty());
    // Снимок не утаил причину: правка могла пройти, а откат — не состояться.
    QVERIFY(!result.output.contains(QStringLiteral("снимок прежней версии не сделан")));

    QString absolute;
    QString sha1;
    const QString error = FileHistory::restore(dir.path(), QStringLiteral("win.txt"),
                                               result.snapshotId, result.stamp, &absolute, &sha1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(QFileInfo(absolute).canonicalFilePath(), dir.filePath(QStringLiteral("win.txt")));
    QFile file(absolute);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
    // Отпечаток восстановленного файла — тот же, что был до правки: по нему
    // журнал чтения узнаёт этот текст.
    QCOMPARE(sha1.size(), 40);
}

// Снимки одного файла лежат стеком: вторая правка не затирает первый откат, и
// «шаг назад» повторяется — но только сверху: версию, которую перекрыли более
// новой работой, откат по-прежнему не затирает.
void TestFileTools::snapshotStackStepsBack()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("one"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("two"));
    const FileTools::Result first = FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(first.ok);

    arguments.insert(QStringLiteral("find"), QStringLiteral("two"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("three"));
    const FileTools::Result second =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(second.ok);
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("three\n"));

    // Стек знает оба слоя и их порядок: новый -> старый.
    const QStringList layers = FileHistory::snapshots(dir.path(), QStringLiteral("a.txt"));
    QCOMPARE(layers, QStringList({second.snapshotId, first.snapshotId}));
    QCOMPARE(FileHistory::previous(dir.path(), QStringLiteral("a.txt"), second.snapshotId),
             first.snapshotId);
    QVERIFY(FileHistory::previous(dir.path(), QStringLiteral("a.txt"), first.snapshotId).isEmpty());

    // Старую версию сразу не вернуть: в файле работа, которой в том снимке нет.
    const QString stale =
        FileHistory::restore(dir.path(), QStringLiteral("a.txt"), first.snapshotId, first.stamp);
    QVERIFY(stale.contains(QStringLiteral("изменён после правки")));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("three\n"));

    // Откат верхнего слоя возвращает состояние до второй правки, а не пустоту.
    QVERIFY(
        FileHistory::restore(dir.path(), QStringLiteral("a.txt"), second.snapshotId, second.stamp)
            .isEmpty());
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("two\n"));

    // ...и следом идёт следующий шаг назад — до первой правки.
    QVERIFY(FileHistory::restore(dir.path(), QStringLiteral("a.txt"), first.snapshotId, first.stamp)
                .isEmpty());
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("one\n"));

    // Слои израсходованы: третий шаг возвращать нечем.
    QVERIFY(
        !FileHistory::restore(dir.path(), QStringLiteral("a.txt"), first.snapshotId, first.stamp)
             .isEmpty());
    QVERIFY(FileHistory::snapshots(dir.path(), QStringLiteral("a.txt")).isEmpty());
}

// Файл, изменённый после правки агента, откатом не затирается: в нём может быть
// работа человека, которой в снимке нет.
void TestFileTools::snapshotRefusesChangedFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("one"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("two"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(result.ok);

    // Пользователь дописал своё — откат обязан отказать, а не стереть.
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("two\nmine\n")).isEmpty());
    const QString error =
        FileHistory::restore(dir.path(), QStringLiteral("a.txt"), result.snapshotId, result.stamp);
    QVERIFY(error.contains(QStringLiteral("изменён после правки")));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("two\nmine\n"));
}

// write_file нового файла: откат — это удаление созданного, а не возврат
// пустого файла (до правки его не было).
void TestFileTools::writeSnapshotDeletesCreatedFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("new.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("hello\n"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(result.ok);
    QVERIFY(!result.snapshotId.isEmpty());
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("new.txt"))));

    QVERIFY(
        FileHistory::restore(dir.path(), QStringLiteral("new.txt"), result.snapshotId, result.stamp)
            .isEmpty());
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("new.txt"))));
}

// Снимок — страховка, а не условие записи: каталог истории недоступен — правка
// всё равно ложится на диск, а в выводе сказано, что откатывать будет нечем.
void TestFileTools::snapshotFailureKeepsEdit()
{
    QTemporaryDir dir;
    QTemporaryDir broken;
    QVERIFY(dir.isValid());
    QVERIFY(broken.isValid());
    // Под CHUI_HISTORY_DIR — обычный файл: каталог снимков на его месте не создать.
    const QString blocker = broken.filePath(QStringLiteral("blocker"));
    QVERIFY(!writeFile(broken, QStringLiteral("blocker"), QByteArrayLiteral("x")).isEmpty());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(blocker));

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("hello\n"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("write_file"), arguments);

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);

    QVERIFY(result.ok);
    QVERIFY(result.snapshotId.isEmpty());
    QVERIFY(result.output.contains(QStringLiteral("снимок прежней версии не сделан")));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("hello\n"));
}

// Удаление и перемещение — только при полном доступе: в режиме «Спрашивать»
// их и в схеме нет, а вызов не должен проходить в обход схемы.
void TestFileTools::deleteRefusesWithoutFullAccess()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("ask")};
    const FileTools::Result removed =
        FileTools::run(context, QStringLiteral("delete_file"), toolArgs(QStringLiteral("a.txt")));
    QVERIFY(!removed.ok);
    QVERIFY(removed.output.contains(QStringLiteral("запрещено")));

    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("destination"), QStringLiteral("b.txt"));
    const FileTools::Result moved = FileTools::run(context, QStringLiteral("move_file"), arguments);
    QVERIFY(!moved.ok);

    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("a.txt"))));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("b.txt"))));
}

// Каталог — не файл: delete_file его не трогает и говорит причину, а не молчит.
void TestFileTools::deleteRefusesDirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("sub")));
    QVERIFY(!writeFile(dir, QStringLiteral("sub/a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("delete_file"), toolArgs(QStringLiteral("sub")));
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("каталог")));
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("sub/a.txt"))));
}

// Удалённый агент файл возвращается откатом побайтово — и BOM, и CRLF:
// у удаления нет другой страховки, кроме снимка.
void TestFileTools::deleteRestoresByUndo()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original = QByteArray("\xEF\xBB\xBF") + QByteArrayLiteral("one\r\ntwo\r\n");
    QVERIFY(!writeFile(dir, QStringLiteral("win.txt"), original).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("delete_file"), toolArgs(QStringLiteral("win.txt")));
    QVERIFY2(result.ok, qPrintable(result.output));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("win.txt"))));
    QVERIFY(!result.snapshotId.isEmpty());
    // Файла нет — состояние диска после вызова именно пустой отпечаток.
    QVERIFY(result.stamp.isEmpty());

    QString absolute;
    QString sha1;
    const QString error = FileHistory::restore(dir.path(), QStringLiteral("win.txt"),
                                               result.snapshotId, result.stamp, &absolute, &sha1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QFile file(dir.filePath(QStringLiteral("win.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
    QCOMPARE(sha1.size(), 40);
}

// Снимок у удаления — условие, а не страховка: без него байты негде взять, и
// удаление отменяется (правка в такой же ситуации проходит — там текст ещё на диске).
void TestFileTools::deleteRefusesWhenSnapshotFails()
{
    QTemporaryDir dir;
    QTemporaryDir broken;
    QVERIFY(dir.isValid());
    QVERIFY(broken.isValid());
    const QString blocker = broken.filePath(QStringLiteral("blocker"));
    QVERIFY(!writeFile(broken, QStringLiteral("blocker"), QByteArrayLiteral("x")).isEmpty());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(blocker));

    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("delete_file"), toolArgs(QStringLiteral("a.txt")));

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);

    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("снимок")));
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("a.txt"))));
}

// Откат перемещения — обратный mv, а не копия: файл возвращается на старое
// место и исчезает с нового.
void TestFileTools::moveReversesByUndo()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\ntwo\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("destination"), QStringLiteral("sub/b.txt"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("move_file"), arguments);
    QVERIFY2(result.ok, qPrintable(result.output));
    QVERIFY(!result.snapshotId.isEmpty());
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("a.txt"))));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("sub/b.txt"))), QStringLiteral("one\ntwo\n"));

    QString absolute;
    QString sha1;
    QStringList alsoChanged;
    const QString error =
        FileHistory::restore(dir.path(), QStringLiteral("a.txt"), result.snapshotId, result.stamp,
                             &absolute, &sha1, &alsoChanged);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("one\ntwo\n"));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("sub/b.txt"))));
    // Новый путь — тоже событие для сервера: файла там больше нет.
    QCOMPARE(alsoChanged.size(), 1);
    QCOMPARE(QFileInfo(alsoChanged.first()).canonicalFilePath(),
             QFileInfo(dir.filePath(QStringLiteral("sub/b.txt"))).canonicalFilePath());

    // Откатывать больше нечего: снимок израсходован (файл вернулся на место).
    const QString again =
        FileHistory::restore(dir.path(), QStringLiteral("a.txt"), result.snapshotId, result.stamp);
    QVERIFY(!again.isEmpty());
}

// Перемещение с заменой не делается: у снимка один файл, и чужой файл по
// новому пути не должен исчезнуть молча.
void TestFileTools::moveRefusesExistingDestination()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("b.txt"), QByteArrayLiteral("two\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("destination"), QStringLiteral("b.txt"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("move_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("уже существует")));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("a.txt"))), QStringLiteral("one\n"));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("b.txt"))), QStringLiteral("two\n"));
}

// Файл, изменённый после чтения, не перемещается: журнал чтения тот же, что
// у правки, а модель видит не то, что лежит на диске.
void TestFileTools::moveRefusesStaleRead()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    FileTools::Context context{dir.path(), QStringLiteral("full")};
    const FileTools::Result read =
        FileTools::run(context, QStringLiteral("read_file"), toolArgs(QStringLiteral("a.txt")));
    QVERIFY(read.ok && !read.stamp.isEmpty());
    context.readStamps.insert(read.stampPath, read.stamp);

    // Команда в обход инструментов поменяла файл — журнал чтения устарел.
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\nmine\n")).isEmpty());
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("destination"), QStringLiteral("b.txt"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("move_file"), arguments);
    QVERIFY(!result.ok);
    QVERIFY(result.output.contains(QStringLiteral("изменился после чтения")));
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("a.txt"))));
}

// Откат перемещения не затирает работу, сделанную после агента: файл по
// новому пути изменили — значит, обратный mv вернул бы не то, что переносили.
void TestFileTools::moveUndoRefusesEditedDestination()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("destination"), QStringLiteral("b.txt"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("move_file"), arguments);
    QVERIFY(result.ok);

    QVERIFY(!writeFile(dir, QStringLiteral("b.txt"), QByteArrayLiteral("one\nmine\n")).isEmpty());
    const QString error =
        FileHistory::restore(dir.path(), QStringLiteral("a.txt"), result.snapshotId, result.stamp);
    QVERIFY(error.contains(QStringLiteral("изменён после перемещения")));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("a.txt"))));
    QCOMPARE(readFileText(dir.filePath(QStringLiteral("b.txt"))), QStringLiteral("one\nmine\n"));
}

void TestFileTools::referencesShowContext()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.cpp"),
                                   QByteArrayLiteral("int foo = 1;\nint bar = foo;\n"));
    QVERIFY(!path.isEmpty());

    QVariantList locations{
        QVariantMap{{QStringLiteral("path"), path},
                    {QStringLiteral("line"), 1},
                    {QStringLiteral("character"), 10}},
        // Второе упоминание на той же строке: вторая такая же строка контекста
        // модели ничего не добавляет.
        QVariantMap{{QStringLiteral("path"), path},
                    {QStringLiteral("line"), 1},
                    {QStringLiteral("character"), 0}},
        QVariantMap{{QStringLiteral("path"), path},
                    {QStringLiteral("line"), 0},
                    {QStringLiteral("character"), 4}},
    };
    const QStringList out = FileTools::formatReferences(dir.path(), locations).split('\n');
    QCOMPARE(out.size(), 2);
    // Путь — от корня и с номером строки с 1 (как у read_file), а не с нуля.
    QCOMPARE(out.at(0), QStringLiteral("a.cpp:2: int bar = foo;"));
    QCOMPARE(out.at(1), QStringLiteral("a.cpp:1: int foo = 1;"));

    // Пустой ответ сервера — текст, а не пустая карточка: иначе модель решит,
    // что вывод потерялся.
    QVERIFY(FileTools::formatReferences(dir.path(), {}).contains(QStringLiteral("ссылок нет")));

    // Больше мест, чем kReferenceLimit: обрезка с честным числом остатка.
    QStringList content;
    for (int i = 0; i < FileTools::kReferenceLimit + 5; ++i)
        content.append(QStringLiteral("line %1;").arg(i + 1));
    const QString manyPath =
        writeFile(dir, QStringLiteral("many.cpp"), content.join('\n').toUtf8());
    QVERIFY(!manyPath.isEmpty());
    QVariantList many;
    for (int i = 0; i < content.size(); ++i) {
        many.append(QVariantMap{{QStringLiteral("path"), manyPath},
                                {QStringLiteral("line"), i},
                                {QStringLiteral("character"), 0}});
    }
    const QStringList clipped = FileTools::formatReferences(dir.path(), many).split('\n');
    QCOMPARE(clipped.size(), FileTools::kReferenceLimit + 1);
    QCOMPARE(clipped.at(0), QStringLiteral("many.cpp:1: line 1;"));
    QVERIFY(clipped.last().contains(QStringLiteral("ещё 5 мест")));
}

// diagnostics: шапка со счётом, ошибки раньше предупреждений, путь от корня,
// отбор по файлу, пустой ответ — «проблем нет», а не пустая карточка.
void TestFileTools::diagnosticsListFormat()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString a = dir.filePath(QStringLiteral("a.cpp"));
    const QString b = dir.filePath(QStringLiteral("b.cpp"));

    auto item = [](const QString &path, int line, int severity, const QString &message) {
        return QVariantMap{{QStringLiteral("path"), path},
                           {QStringLiteral("file"), QFileInfo(path).fileName()},
                           {QStringLiteral("line"), line},
                           {QStringLiteral("severity"), severity},
                           {QStringLiteral("message"), message},
                           {QStringLiteral("source"), QStringLiteral("stub")}};
    };
    const QVariantList items{
        item(b, 4, 2, QStringLiteral("не используется")),
        item(a, 1, 1, QStringLiteral("нет такой функции\nвторая строка")),
    };

    const QStringList out = FileTools::formatDiagnostics(dir.path(), QString(), items).split('\n');
    QCOMPARE(out.size(), 3);
    QCOMPARE(out.at(0), QStringLiteral("ошибок 1, предупреждений 1"));
    // Ошибка раньше предупреждения, несмотря на порядок прихода; путь — от
    // корня, номера строк — с 1, сообщение — одной строкой и с источником.
    QCOMPARE(out.at(1), QStringLiteral("a.cpp:2: ошибка: нет такой функции вторая строка (stub)"));
    QCOMPARE(out.at(2), QStringLiteral("b.cpp:5: предупреждение: не используется (stub)"));

    // Отбор по файлу и пустой ответ: пусто — значит «проверяли и чисто».
    QCOMPARE(FileTools::formatDiagnostics(dir.path(), a, items).split('\n').size(), 2);
    QVERIFY(FileTools::formatDiagnostics(dir.path(), b, {})
                .contains(QStringLiteral("b.cpp: проблем нет")));
    QVERIFY(FileTools::formatDiagnostics(dir.path(), QString(), {})
                .contains(QStringLiteral("проблем нет")));

    // Потолок: лишние строки не уходят, а в шапке честное «показаны первые».
    QVariantList many;
    for (int i = 0; i < FileTools::kDiagnosticLimit + 3; ++i)
        many.append(item(a, i, 1, QStringLiteral("ошибка %1").arg(i)));
    const QStringList clipped =
        FileTools::formatDiagnostics(dir.path(), QString(), many).split('\n');
    QCOMPARE(clipped.size(), FileTools::kDiagnosticLimit + 1);
    QVERIFY(clipped.at(0).contains(QStringLiteral("показаны первые %1 из %2")
                                       .arg(FileTools::kDiagnosticLimit)
                                       .arg(many.size())));
}

// test_command: способ запуска тестов по маркерам в проекте. Не опознан —
// пустая строка (и ошибка инструмента), а не догадка: пусть модель спросит.
void TestFileTools::detectsTestCommand()
{
    QTemporaryDir empty;
    QVERIFY(empty.isValid());
    QVERIFY(FileTools::testCommand(empty.path()).isEmpty());
    const FileTools::Context context{empty.path(), QStringLiteral("full")};
    QVERIFY(!FileTools::run(context, QStringLiteral("test_command"), QJsonObject()).ok);

    // CMake/CTest: каталог сборки с CTestTestfile.cmake.
    QTemporaryDir cmake;
    QVERIFY(putFile(cmake.path() + QStringLiteral("/build/CTestTestfile.cmake"),
                    QByteArrayLiteral("# testfile")));
    QCOMPARE(FileTools::testCommand(cmake.path()),
             QStringLiteral("ctest --test-dir build --output-on-failure"));
    const FileTools::Context cmakeContext{cmake.path(), QStringLiteral("full")};
    const FileTools::Result result =
        FileTools::run(cmakeContext, QStringLiteral("test_command"), QJsonObject());
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("ctest --test-dir build")));

    // Python: каталог tests/ — повод звать pytest.
    QTemporaryDir python;
    QVERIFY(QDir().mkpath(python.path() + QStringLiteral("/tests")));
    QCOMPARE(FileTools::testCommand(python.path()), QStringLiteral("python3 -m pytest -q"));

    // npm: только если в package.json есть скрипт test.
    QTemporaryDir node;
    QVERIFY(putFile(node.path() + QStringLiteral("/package.json"),
                    QByteArrayLiteral("{\"scripts\":{\"test\":\"jest\"}}")));
    QCOMPARE(FileTools::testCommand(node.path()), QStringLiteral("npm test --silent"));
    QTemporaryDir nodeNoScript;
    QVERIFY(putFile(nodeNoScript.path() + QStringLiteral("/package.json"),
                    QByteArrayLiteral("{\"scripts\":{\"build\":\"tsc\"}}")));
    QVERIFY(FileTools::testCommand(nodeNoScript.path()).isEmpty());

    // Rust и Go опознаются по манифесту.
    QTemporaryDir cargo;
    QVERIFY(putFile(cargo.path() + QStringLiteral("/Cargo.toml"), QByteArrayLiteral("[package]")));
    QCOMPARE(FileTools::testCommand(cargo.path()), QStringLiteral("cargo test --quiet"));
    QTemporaryDir go;
    QVERIFY(putFile(go.path() + QStringLiteral("/go.mod"), QByteArrayLiteral("module m")));
    QCOMPARE(FileTools::testCommand(go.path()), QStringLiteral("go test ./..."));

    // Фильтр по имени входит в саму строку, а не заводит второй запуск:
    // синтаксис у каждого запускающего свой, поэтому проверяется каждая ветка.
    // ctest: -R — регулярное выражение, «.*» кроет и «Класс::функция» (Qt Test),
    // и «Класс.функция» (gtest) без догадки о разделителе.
    QCOMPARE(FileTools::testCommand(cmake.path(), QStringLiteral("TestFileTools"),
                                    QStringLiteral("detectsTestCommand")),
             QStringLiteral("ctest --test-dir build --output-on-failure "
                            "-R 'TestFileTools.*detectsTestCommand'"));
    QCOMPARE(FileTools::testCommand(cmake.path(), QString(), QStringLiteral("detectsTestCommand")),
             QStringLiteral("ctest --test-dir build --output-on-failure -R detectsTestCommand"));
    // pytest: файл — node id (точнее -k), имя — -k, оба — выражение «и то, и то».
    QCOMPARE(FileTools::testCommand(python.path(), QStringLiteral("tests/test_math.py"),
                                    QStringLiteral("test_add")),
             QStringLiteral("python3 -m pytest -q tests/test_math.py::test_add"));
    QCOMPARE(FileTools::testCommand(python.path(), QStringLiteral("test_math"),
                                    QStringLiteral("test_add")),
             QStringLiteral("python3 -m pytest -q -k 'test_math and test_add'"));
    // npm: файл — позиционный аргумент после «--», имя — -t (jest и vitest).
    QCOMPARE(FileTools::testCommand(node.path(), QStringLiteral("math"), QStringLiteral("adds")),
             QStringLiteral("npm test --silent -- math -t adds"));
    QCOMPARE(FileTools::testCommand(cargo.path(), QStringLiteral("Suite"), QStringLiteral("adds")),
             QStringLiteral("cargo test --quiet Suite::adds"));
    QCOMPARE(FileTools::testCommand(go.path(), QStringLiteral("TestSuite"), QStringLiteral("Adds")),
             QStringLiteral("go test ./... -run 'TestSuite.*Adds'"));
    // Имя из модели может быть чем угодно, а строка уходит в run_command: перевод
    // строки — разделитель команд наравне с `;`, поэтому такое имя целиком
    // в кавычках, а не второй командой в той же строке.
    QCOMPARE(
        FileTools::testCommand(cmake.path(), QStringLiteral("Suite\nrm -rf /tmp/x"), QString()),
        QStringLiteral("ctest --test-dir build --output-on-failure "
                       "-R 'Suite\nrm -rf /tmp/x'"));
    QCOMPARE(FileTools::testCommand(cargo.path(), QStringLiteral("a;b"), QString()),
             QStringLiteral("cargo test --quiet 'a;b'"));

    // Промах фильтра — предупреждение в выводе, а не отказ: строка та же, что
    // без фильтра, и модель должна узнать, как читать «ничего не запускалось».
    const FileTools::Result filtered =
        FileTools::run(cmakeContext, QStringLiteral("test_command"),
                       QJsonObject{{QStringLiteral("suite"), QStringLiteral("TestFileTools")}});
    QVERIFY(filtered.ok);
    QVERIFY(filtered.output.contains(QStringLiteral("-R TestFileTools")));
    QVERIFY(filtered.output.contains(QStringLiteral("No tests were found")));
    QVERIFY(!filtered.output.contains(QStringLiteral("не принимает")));

    // make test фильтра не принимает: команда не изменилась, и об этом сказано.
    QTemporaryDir make;
    QVERIFY(
        putFile(make.path() + QStringLiteral("/Makefile"), QByteArrayLiteral("test:\n\tctest\n")));
    QCOMPARE(FileTools::testCommand(make.path(), QStringLiteral("Suite"), QString()),
             QStringLiteral("make test"));
    const FileTools::Context makeContext{make.path(), QStringLiteral("full")};
    const FileTools::Result ignored =
        FileTools::run(makeContext, QStringLiteral("test_command"),
                       QJsonObject{{QStringLiteral("function"), QStringLiteral("adds")}});
    QVERIFY(ignored.ok);
    QVERIFY(ignored.output.contains(QStringLiteral("make test")));
    QVERIFY(ignored.output.contains(QStringLiteral("не принимает")));
}


// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestFileTools(int argc, char **argv)
{
    TestFileTools test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "FileToolsTests.moc"
