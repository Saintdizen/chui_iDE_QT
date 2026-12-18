// Проект: индекс путей и поиск, дерево проводника и его состояние в tree.json,
// git-статус, замена по файлам, границы проекта, правила .gitignore, раскрытие
// файла в дереве и панель поиска по проекту.

#include "TestCommon.h"
#include "TestSupport.h"

using namespace test_support;

// ── Индекс файлов проекта (search_text) ─────────────────────────────────────
class TestProjectIndex : public QObject
{
    Q_OBJECT

private slots:
    void indexesTextFilesOnly();
    void honorsGitignore();
    void reusesSnapshotUntilInvalidated();
    void searchSeesNewFileAfterInvalidate();
    void searchNarrowsBySubdirectory();
    void searchUsesContentIndex();
    void searchIgnoresStaleText();
    void searchFindsShortQuery();
    void searchFindsNewFileFromWatcher();
    void searchSeesInPlaceEditFromWatcher();
    void searchDoesNotTrustUnappliedWatches();
    void watcherCapsAreVisible();
    void segmentCoversFilesOutsideBudget();
    void segmentSurvivesIndexReset();
    void regexSearchUsesIndexToo();
    void regexPrefilterKeepsMatches();
    void regexPrefilterUsesSegment();
    void foreignSegmentIsNotTrusted();
    void bigTreeMeasurements();
};

namespace {
// Совпадения одного поиска: пути в том порядке, в каком их отдал индекс.
QStringList hitFiles(const ProjectIndex::Search &found)
{
    QStringList files;
    for (const ProjectIndex::Match &match : found.matches)
        files.append(match.file);
    return files;
}
} // namespace

// Индекс — кэш путей, а не содержимого: бинарники, незнакомые расширения и
// шумные каталоги в него не попадают, иначе поиск читал бы мегабайты данных.
void TestProjectIndex::indexesTextFilesOnly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int a;\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("README"), QByteArrayLiteral("text\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("data.bin"), QByteArray(16, '\0')).isEmpty());
    QVERIFY(
        !writeFile(dir, QStringLiteral("notes.unknownext"), QByteArrayLiteral("x\n")).isEmpty());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("build")));
    QVERIFY(
        !writeFile(dir, QStringLiteral("build/gen.cpp"), QByteArrayLiteral("int b;\n")).isEmpty());

    ProjectIndex::invalidate();
    bool truncated = true;
    const QStringList files = ProjectIndex::files(dir.path(), &truncated);
    QVERIFY(!truncated);
    QVERIFY(files.contains(QStringLiteral("a.cpp")));
    QVERIFY(files.contains(QStringLiteral("README")));
    QVERIFY(!files.contains(QStringLiteral("data.bin")));
    QVERIFY(!files.contains(QStringLiteral("notes.unknownext")));
    QVERIFY(!files.contains(QStringLiteral("build/gen.cpp")));
}

// .gitignore проекта — второе правило отбора после жёсткого списка имён: без
// него venv, dist, target, vendor и out попадали в индекс, а оттуда — в поиск,
// в палитру и в обзор агента.
void TestProjectIndex::honorsGitignore()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("venv/lib")));
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("src")));
    QVERIFY(!writeFile(dir, QStringLiteral("venv/lib/gen.cpp"), QByteArrayLiteral("int needle;\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("src/real.cpp"), QByteArrayLiteral("int needle;\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral(".gitignore"), QByteArrayLiteral("venv/\n")).isEmpty());

    ProjectIndex::invalidate(dir.path());
    const QStringList files = ProjectIndex::files(dir.path());
    QVERIFY(files.contains(QStringLiteral("src/real.cpp")));
    // Скрытый каталог в обход не попадает вовсе — не «отфильтрован построчно»,
    // а именно не прочитан: обход в него не заходит.
    QVERIFY(!files.contains(QStringLiteral("venv/lib/gen.cpp")));

    const ProjectIndex::Search found = ProjectIndex::search(dir.path(), QStringLiteral("needle"));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("src/real.cpp")});

    // Убрали правило — файл вернулся: снимок правил собирается на каждый обход.
    QVERIFY(!writeFile(dir, QStringLiteral(".gitignore"), QByteArray()).isEmpty());
    ProjectIndex::invalidate(dir.path());
    QVERIFY(ProjectIndex::files(dir.path()).contains(QStringLiteral("venv/lib/gen.cpp")));
}

// Повторный вызов берёт готовый список, invalidate — обходит дерево заново:
// иначе search_text не увидел бы файл, созданный командой или другим окном.
void TestProjectIndex::reusesSnapshotUntilInvalidated()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int a;\n")).isEmpty());

    ProjectIndex::invalidate(dir.path());
    const int before = ProjectIndex::scanCount();
    ProjectIndex::files(dir.path());
    ProjectIndex::files(dir.path());
    QCOMPARE(ProjectIndex::scanCount(), before + 1);

    QVERIFY(!writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int b;\n")).isEmpty());
    QVERIFY(!ProjectIndex::files(dir.path()).contains(QStringLiteral("b.cpp")));
    ProjectIndex::invalidate(dir.path());
    QVERIFY(ProjectIndex::files(dir.path()).contains(QStringLiteral("b.cpp")));
    QCOMPARE(ProjectIndex::scanCount(), before + 2);
}

// search_text идёт по индексу: без сброса новый файл не нашёлся бы.
void TestProjectIndex::searchSeesNewFileAfterInvalidate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int needle = 1;\n")).isEmpty());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    const QJsonObject arguments{{QStringLiteral("query"), QStringLiteral("needle")}};
    const FileTools::Result first =
        FileTools::run(context, QStringLiteral("search_text"), arguments);
    QVERIFY(first.ok);
    QVERIFY(first.output.contains(QStringLiteral("a.cpp:1:")));

    QVERIFY(
        !writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int needle = 2;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());
    const FileTools::Result second =
        FileTools::run(context, QStringLiteral("search_text"), arguments);
    QVERIFY(second.ok);
    QVERIFY(second.output.contains(QStringLiteral("b.cpp:1:")));
}

// Регулярка: целиком шаблон триграммами не отбирается, поэтому проверяются все
// файлы списка — но текст берётся из индекса, а не с диска, пока он свежий.
void TestProjectIndex::regexSearchUsesIndexToo()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"),
                       QByteArrayLiteral("int value42 = 1;\n// nothing\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("b.h"), QByteArrayLiteral("#pragma once\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());

    const QRegularExpression pattern(QStringLiteral("value\\d+"),
                                     QRegularExpression::CaseInsensitiveOption);
    const ProjectIndex::Search found = ProjectIndex::searchRegex(dir.path(), pattern);
    QCOMPARE(found.matches.size(), 1);
    QCOMPARE(found.matches.first().file, QStringLiteral("a.cpp"));
    QCOMPARE(found.matches.first().line, 1);
    QVERIFY(found.matches.first().text.contains(QStringLiteral("value42")));
    // Проверено по индексу, а не чтением с диска: индекс здесь уже собран.
    QVERIFY(found.indexed > 0);
    QCOMPARE(found.fromDisk, 0);

    // Шаблон, которого нет ни в одном файле, — пустой результат, а не всё подряд.
    QVERIFY(ProjectIndex::searchRegex(dir.path(), QRegularExpression(QStringLiteral("zzz\\d{3}")))
                .matches.isEmpty());
    // Битый шаблон — тоже пусто: панель скажет причину сама.
    QVERIFY(
        ProjectIndex::searchRegex(dir.path(), QRegularExpression("(unclosed")).matches.isEmpty());
}

// Обязательные литералы шаблона — только фильтр: файл без них не читается и не
// скармливается движку, но ни одно совпадение из-за них пропасть не может.
// Проверка идёт по шаблонам, где обязательность куска как раз под вопросом:
// альтернация, `?`/`*`/`{0,3}`, негативный lookaround, инлайн-флаги.
void TestProjectIndex::regexPrefilterKeepsMatches()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("literal.cpp"), QByteArrayLiteral("int findNeedle(1);\n"))
             .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("plain.cpp"), QByteArrayLiteral("nothing here\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("bar.cpp"), QByteArrayLiteral("here bar\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("y.cpp"), QByteArrayLiteral("yz\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("away.cpp"), QByteArrayLiteral("away\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("beta.cpp"), QByteArrayLiteral("beta\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("quant.cpp"),
                       QByteArrayLiteral("int buffer_400_0_7 = 921;\n"))
                 .isEmpty());
    ProjectIndex::invalidate(dir.path());

    // Литералы шаблона отсеивают посторонние файлы: по ним регулярка не
    // запускалась, а совпадение все равно нашлось.
    ProjectIndex::Search found = ProjectIndex::searchRegex(
        dir.path(), QRegularExpression(QStringLiteral("find\\s*Needle\\(")));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("literal.cpp")});
    QVERIFY(found.filtered > 0);

    // Регистр: шаблон ищет в другом регистре — фильтр обязан это учитывать.
    found = ProjectIndex::searchRegex(
        dir.path(), QRegularExpression(QStringLiteral("FINDNEEDLE"),
                                       QRegularExpression::CaseInsensitiveOption));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("literal.cpp")});

    // `?`, `*`, `{0,3}`: кусок перед квантором не обязателен — файл без него
    // обязан найтись.
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(dir.path(),
                                                QRegularExpression(QStringLiteral("(foo)?bar")))),
             QStringList{QStringLiteral("bar.cpp")});
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(dir.path(),
                                                QRegularExpression(QStringLiteral("(foo)*bar")))),
             QStringList{QStringLiteral("bar.cpp")});
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(dir.path(),
                                                QRegularExpression(QStringLiteral("x{0,3}yz")))),
             QStringList{QStringLiteral("y.cpp")});
    // `+` — квантор, а не символ шаблона: иначе в обязательные куски попало бы
    // «+_7» и файл с совпадением был бы отсеян ещё до регулярки.
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(
                 dir.path(), QRegularExpression(QStringLiteral("int\\sbuffer_4\\d\\d_\\d+_7")))),
             QStringList{QStringLiteral("quant.cpp")});
    // Негативный lookaround: то, что в нём, встречаться как раз НЕ должно.
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(
                 dir.path(), QRegularExpression(QStringLiteral("(?!skip)away")))),
             QStringList{QStringLiteral("away.cpp")});
    // Верхняя альтернация и инлайн-флаги: обязательного куска нет вовсе.
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(dir.path(),
                                                QRegularExpression(QStringLiteral("alpha|beta")))),
             QStringList{QStringLiteral("beta.cpp")});
    QCOMPARE(hitFiles(ProjectIndex::searchRegex(dir.path(),
                                                QRegularExpression(QStringLiteral("(?i)BETA")))),
             QStringList{QStringLiteral("beta.cpp")});

    ProjectIndex::invalidate();
}

// Файлы вне бюджета текста отбираются по сегменту постингов и по литералам
// шаблона: без обязательного куска файл не читается с диска вовсе.
void TestProjectIndex::regexPrefilterUsesSegment()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    qputenv("CHUI_INDEX_CACHE", QFile::encodeName(cache.path()));
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int alpha = 1;\n")).isEmpty());
    QVERIFY(
        !writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int beta = 2;\n")).isEmpty());

    // Бюджет меньше любого файла: оба живут постингами на диске.
    ProjectIndex::setTextBudget(1);
    ProjectIndex::invalidate(dir.path());

    // Литерала «zzz» нет ни в одном файле сегмента — читать нечего.
    const ProjectIndex::Search empty =
        ProjectIndex::searchRegex(dir.path(), QRegularExpression(QStringLiteral("zzz\\d+")));
    QVERIFY(empty.matches.isEmpty());
    QCOMPARE(empty.fromDisk, 0);
    QCOMPARE(empty.filtered, 2);
    QVERIFY(ProjectIndex::stats(dir.path()).segment);

    // А литерал «alp» есть только в одном — второй файл не читается.
    const ProjectIndex::Search found =
        ProjectIndex::searchRegex(dir.path(), QRegularExpression(QStringLiteral("alp(ha)\\b")));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("a.cpp")});
    QCOMPARE(found.fromDisk, 1);

    ProjectIndex::setTextBudget(0);
    ProjectIndex::invalidate();
    qunsetenv("CHUI_INDEX_CACHE");
}

// Сегмент индекса — файл в каталоге, открытом для всей машины: чужой файл
// или симлинк на чужой не читается и не применяется, а пересобирается свой
// (TASKS.md, P1.8).
void TestProjectIndex::foreignSegmentIsNotTrusted()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    qputenv("CHUI_INDEX_CACHE", QFile::encodeName(cache.path()));
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int alpha = 1;\n")).isEmpty());

    // Бюджет меньше любого файла: постинги живут только сегментом на диске.
    ProjectIndex::setTextBudget(1);
    ProjectIndex::invalidate(dir.path());
    const ProjectIndex::Search first =
        ProjectIndex::search(dir.path(), QStringLiteral("alpha"));
    QCOMPARE(hitFiles(first), QStringList{QStringLiteral("a.cpp")});
    const QStringList written = QDir(cache.path()).entryList(QDir::Files);
    QCOMPARE(written.size(), 1);
    const QString segment = cache.filePath(written.first());
    QVERIFY(ProjectIndex::stats(dir.path()).segment);

    // Тот же байт-в-байт сегмент, но подложенный симлинком: подпись списка
    // сходится, и без проверки владельца/типа чужой файл был бы принят.
    QTemporaryDir elsewhere;
    QVERIFY(elsewhere.isValid());
    const QString foreign = elsewhere.filePath(QStringLiteral("theirs.idx"));
    QVERIFY(QFile::copy(segment, foreign));
    QVERIFY(QFile::remove(segment));
    QVERIFY(QFile::link(foreign, segment));
    QVERIFY(QFileInfo(segment).isSymLink());

    // Байты чужого файла до пересборки: после — те же (ссылка снята, а не
    // переписана по ту сторону, куда она ведёт).
    QFile theirs(foreign);
    QVERIFY(theirs.open(QIODevice::ReadOnly));
    const QByteArray theirsBytes = theirs.readAll();
    theirs.close();

    ProjectIndex::invalidate(dir.path());
    const ProjectIndex::Search second = ProjectIndex::search(dir.path(), QStringLiteral("alpha"));
    QCOMPARE(hitFiles(second), QStringList{QStringLiteral("a.cpp")});
    // Свой сегмент пересобран, чужой не тронут.
    QVERIFY(!QFileInfo(segment).isSymLink());
    QVERIFY(theirs.open(QIODevice::ReadOnly));
    QCOMPARE(theirs.readAll(), theirsBytes);
    theirs.close();

    // И права: файл, доступный на запись группе и всем, — тоже не свой.
    QVERIFY(QFile::setPermissions(segment, QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                               QFileDevice::ReadGroup | QFileDevice::WriteGroup |
                                               QFileDevice::ReadOther | QFileDevice::WriteOther));
    ProjectIndex::invalidate(dir.path());
    const ProjectIndex::Search third =
        ProjectIndex::search(dir.path(), QStringLiteral("alpha"));
    QCOMPARE(hitFiles(third), QStringList{QStringLiteral("a.cpp")});
    QVERIFY(
        !(QFileInfo(segment).permissions() & (QFileDevice::WriteGroup | QFileDevice::WriteOther)));

    ProjectIndex::setTextBudget(0);
    ProjectIndex::invalidate();
    qunsetenv("CHUI_INDEX_CACHE");
}

// path у search_text — не второй обход, а фильтр по префиксу индекса.
void TestProjectIndex::searchNarrowsBySubdirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("src")));
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("tests")));
    QVERIFY(
        !writeFile(dir, QStringLiteral("src/a.cpp"), QByteArrayLiteral("int needle;\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("tests/b.cpp"), QByteArrayLiteral("int needle;\n"))
                 .isEmpty());
    ProjectIndex::invalidate(dir.path());

    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("src"));
    arguments.insert(QStringLiteral("query"), QStringLiteral("needle"));
    const FileTools::Result result =
        FileTools::run(context, QStringLiteral("search_text"), arguments);
    QVERIFY(result.ok);
    QVERIFY(result.output.contains(QStringLiteral("src/a.cpp:1:")));
    QVERIFY(!result.output.contains(QStringLiteral("tests/b.cpp")));
}

// Полнотекстовый индекс: текст файлов лежит в памяти вместе с триграммами,
// поэтому второй поиск не читает диск, а файлы без нужных триграмм даже не
// проверяются.
void TestProjectIndex::searchUsesContentIndex()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"),
                       QByteArrayLiteral("int needle = 1;\nint other = 2;\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int haystack = 3;\n"))
                 .isEmpty());
    ProjectIndex::invalidate(dir.path());

    const ProjectIndex::Search first = ProjectIndex::search(dir.path(), QStringLiteral("needle"));
    QCOMPARE(hitFiles(first), QStringList{QStringLiteral("a.cpp")});
    QCOMPARE(first.matches.at(0).line, 1);
    QVERIFY(first.matches.at(0).text.contains(QStringLiteral("int needle = 1;")));
    QCOMPARE(first.fromDisk, 0);

    // Первый поиск собрал индекс содержимого: оба файла в бюджете.
    const ProjectIndex::Stats stats = ProjectIndex::stats(dir.path());
    QCOMPARE(stats.files, 2);
    QCOMPARE(stats.indexed, 2);
    QVERIFY(stats.covered);
    QVERIFY(stats.postings > 0);

    const ProjectIndex::Search second =
        ProjectIndex::search(dir.path(), QStringLiteral("haystack"));
    QCOMPARE(hitFiles(second), QStringList{QStringLiteral("b.cpp")});
    QCOMPARE(second.fromDisk, 0);
    QCOMPARE(second.indexed, 1); // a.cpp отсеян триграммами, а не чтением с диска
}

// Файл, изменённый в обход инструментов, не должен давать совпадений в старом
// тексте: индекс сверяет текст с диском по mtime/size и просит пересборку.
void TestProjectIndex::searchIgnoresStaleText()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int needle = 1;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());
    QCOMPARE(ProjectIndex::search(dir.path(), QStringLiteral("needle")).matches.size(), 1);

    // Размер другой: сверка не должна зависеть от разрешения mtime.
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int haystack = 12345;\n"))
                 .isEmpty());
    QCOMPARE(ProjectIndex::search(dir.path(), QStringLiteral("needle")).matches.size(), 0);
    const ProjectIndex::Search fresh = ProjectIndex::search(dir.path(), QStringLiteral("haystack"));
    QCOMPARE(hitFiles(fresh), QStringList{QStringLiteral("a.cpp")});
}

// Запрос короче трёх символов триграммами не отбирается — он проверяется по
// всему тексту из памяти, а не с диска.
void TestProjectIndex::searchFindsShortQuery()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int ab = 1;\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int cd = 2;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());

    const ProjectIndex::Search found = ProjectIndex::search(dir.path(), QStringLiteral("ab"));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("a.cpp")});
    QCOMPARE(found.fromDisk, 0);
    QCOMPARE(found.indexed, 2);
}

// Наблюдение за деревом вместо TTL: новый файл виден без invalidate — событие
// файловой системы помечает индекс, а поиск сам пересобирает список путей.
void TestProjectIndex::searchFindsNewFileFromWatcher()
{
    QVERIFY(ProjectIndex::attachWatcher());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int needle = 1;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());
    QCOMPARE(hitFiles(ProjectIndex::search(dir.path(), QStringLiteral("needle"))),
             QStringList{QStringLiteral("a.cpp")});

    QVERIFY(
        !writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int needle = 2;\n")).isEmpty());
    ProjectIndex::Search found;
    for (int i = 0; i < 100 && found.matches.size() < 2; ++i) {
        QTest::qWait(20);
        found = ProjectIndex::search(dir.path(), QStringLiteral("needle"));
    }
    QCOMPARE(found.matches.size(), 2);
    QVERIFY(hitFiles(found).contains(QStringLiteral("a.cpp")));
    QVERIFY(hitFiles(found).contains(QStringLiteral("b.cpp")));

    ProjectIndex::detachWatcher();
    ProjectIndex::invalidate();
    QVERIFY(!ProjectIndex::watching());
}

// Правка на месте: событие файла (а не каталога) тоже помечает индекс, поэтому
// новое слово в изменённом файле находится без invalidate. Без события старые
// триграммы просто не пустили бы файл в кандидаты.
void TestProjectIndex::searchSeesInPlaceEditFromWatcher()
{
    QVERIFY(ProjectIndex::attachWatcher());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int needle = 1;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());
    QCOMPARE(hitFiles(ProjectIndex::search(dir.path(), QStringLiteral("needle"))),
             QStringList{QStringLiteral("a.cpp")});

    // Синтетический стенд: слово, которого в старом тексте нет ни в одной
    // триграмме — только пересборка индекса позволит его найти.
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int foxbat = 7;\n")).isEmpty());
    ProjectIndex::Search found;
    for (int i = 0; i < 100 && found.matches.isEmpty(); ++i) {
        QTest::qWait(20);
        found = ProjectIndex::search(dir.path(), QStringLiteral("foxbat"));
    }
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("a.cpp")});

    ProjectIndex::detachWatcher();
    ProjectIndex::invalidate();
}

// Фоновый путь (search_text в пуле потоков) ставит наблюдения отложенно:
// между обходом дерева и addPaths есть окно, в котором правка не даёт события.
// Пока пакет не применён, индекс не имеет права считать себя свежим из-за
// наблюдения — работает только запасной TTL. Иначе событие в этом окне терялось
// бы молча: триграммы старого текста не пустили бы файл в кандидаты, и с диска
// он бы уже не читался.
void TestProjectIndex::searchDoesNotTrustUnappliedWatches()
{
    QVERIFY(ProjectIndex::attachWatcher());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int needle = 1;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());
    // Короткий TTL: три секунды в тесте ждать незачем, но все ветки та же.
    ProjectIndex::setTtlMs(50);

    // Обход из чужого потока: addPaths уходит в очередь UI-потока, а он занят
    // ожиданием — события дерева ещё не работают.
    QThread *worker =
        QThread::create([&dir] { ProjectIndex::search(dir.path(), QStringLiteral("needle")); });
    worker->start();
    QVERIFY(worker->wait(10000));
    delete worker;

    // TTL уже истёк, но очередь событий не разбираем: обновление наблюдений
    // должно остаться невидимым для индекса (msleep, а не qWait).
    QThread::msleep(80);
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int foxbat = 7;\n")).isEmpty());
    // Наблюдение пока не покрывает дерево — поиск обязан перечитать список.
    QCOMPARE(hitFiles(ProjectIndex::search(dir.path(), QStringLiteral("foxbat"))),
             QStringList{QStringLiteral("a.cpp")});

    ProjectIndex::setTtlMs(0);
    ProjectIndex::detachWatcher();
    ProjectIndex::invalidate();
}

// Потолки inotify: когда файлов в индексе больше, чем можно наблюдать, индекс
// говорит watchCapped, и за такой корень отвечает ещё и TTL — иначе правка
// в непокрытой части дерева давала бы устаревшие совпадения.
void TestProjectIndex::watcherCapsAreVisible()
{
    QVERIFY(ProjectIndex::attachWatcher());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const int count = ProjectIndex::kMaxWatchedFiles + 1;
    for (int i = 0; i < count; ++i) {
        const QString name = QStringLiteral("f%1.cpp").arg(i, 5, 10, QLatin1Char('0'));
        QVERIFY(!writeFile(dir, name, QByteArrayLiteral("int marker;\n")).isEmpty());
    }
    ProjectIndex::invalidate(dir.path());
    QVERIFY(!ProjectIndex::search(dir.path(), QStringLiteral("marker")).matches.isEmpty());

    const ProjectIndex::Stats stats = ProjectIndex::stats(dir.path());
    QVERIFY(stats.watching);
    QVERIFY(stats.watchCapped);

    ProjectIndex::detachWatcher();
    ProjectIndex::invalidate();
}

// Бюджет текста не покрыл список — файлы уходят в сегмент постингов на диске,
// и запрос, которого в них нет, не читает их вовсе. Раньше каждый поиск читал
// с диска всё, что не влезло в память.
void TestProjectIndex::segmentCoversFilesOutsideBudget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    qputenv("CHUI_INDEX_CACHE", QFile::encodeName(cache.path()));
    QVERIFY(!writeFile(dir, QStringLiteral("a_memory.cpp"), QByteArrayLiteral("int alpha = 1;\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("b_disk.cpp"), QByteArrayLiteral("int beta = 2;\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("c_disk.cpp"), QByteArrayLiteral("int gamma = 3;\n"))
                 .isEmpty());

    // Бюджет меньше любого файла: ни один не попадает в память, все три живут
    // постингами на диске — так тест не зависит от порядка обхода дерева.
    ProjectIndex::setTextBudget(1);
    ProjectIndex::invalidate(dir.path());
    const int builds = ProjectIndex::segmentBuildCount();
    ProjectIndex::Search found = ProjectIndex::search(dir.path(), QStringLiteral("alpha"));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("a_memory.cpp")});
    QCOMPARE(found.fromDisk, 1); // текст прочитан по постингам, а не перебором
    const ProjectIndex::Stats stats = ProjectIndex::stats(dir.path());
    QVERIFY(!stats.covered);
    QCOMPARE(stats.indexed, 0);
    QVERIFY(stats.segment);
    QCOMPARE(stats.segmentFiles, 3);
    QCOMPARE(ProjectIndex::segmentBuildCount(), builds + 1);

    // Совпадение в любом файле списка находится.
    found = ProjectIndex::search(dir.path(), QStringLiteral("gamma"));
    QCOMPARE(hitFiles(found), QStringList{QStringLiteral("c_disk.cpp")});
    QCOMPARE(found.fromDisk, 1);

    // А запрос, которого нет ни в одном файле сегмента, не читает с диска
    // ничего: постинги говорят, что триграммы нет.
    found = ProjectIndex::search(dir.path(), QStringLiteral("zzzqqq"));
    QVERIFY(found.matches.isEmpty());
    QCOMPARE(found.fromDisk, 0);

    ProjectIndex::setTextBudget(0);
    ProjectIndex::invalidate();
    qunsetenv("CHUI_INDEX_CACHE");
}

// Сегмент переживает сброс индекса и перезапуск: подпись списка файлов (путь,
// размер, mtime) та же — постинги с диска годятся, файлы повторно не читаются.
void TestProjectIndex::segmentSurvivesIndexReset()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    qputenv("CHUI_INDEX_CACHE", QFile::encodeName(cache.path()));
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int alpha = 1;\n")).isEmpty());
    QVERIFY(
        !writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int beta = 2;\n")).isEmpty());
    QVERIFY(
        !writeFile(dir, QStringLiteral("c.cpp"), QByteArrayLiteral("int gamma = 3;\n")).isEmpty());

    ProjectIndex::setTextBudget(1);
    ProjectIndex::invalidate(dir.path());
    const int builds = ProjectIndex::segmentBuildCount();
    QCOMPARE(hitFiles(ProjectIndex::search(dir.path(), QStringLiteral("alpha"))),
             QStringList{QStringLiteral("a.cpp")});
    QCOMPARE(ProjectIndex::segmentBuildCount(), builds + 1);

    // Сброс кэша — как новый запуск: сегмент поднимается с диска, а не
    // пересобирается чтением всех файлов.
    ProjectIndex::invalidate(dir.path());
    QCOMPARE(hitFiles(ProjectIndex::search(dir.path(), QStringLiteral("gamma"))),
             QStringList{QStringLiteral("c.cpp")});
    QCOMPARE(ProjectIndex::segmentBuildCount(), builds + 1);

    // Файл изменился — подпись списка другая, старый сегмент не годится.
    QVERIFY(
        !writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int beta = 22;\n")).isEmpty());
    ProjectIndex::invalidate(dir.path());
    QCOMPARE(hitFiles(ProjectIndex::search(dir.path(), QStringLiteral("gamma"))),
             QStringList{QStringLiteral("c.cpp")});
    QCOMPARE(ProjectIndex::segmentBuildCount(), builds + 2);

    ProjectIndex::setTextBudget(0);
    ProjectIndex::invalidate();
    qunsetenv("CHUI_INDEX_CACHE");
}

// Замер на большом дереве — то, что P4 в TASKS.md ждёт от настоящего
// репозитория: корня в 100 тыс. файлов в системе нет (крупнейшее —
// /usr/include на 8,3 тыс. по `find -type f`), поэтому дерево готовит
// tests/tools/make-big-tree.py, а путь приходит в CHUI_INDEX_BIG. Без
// переменной проверок нет: обычному прогону сто тысяч файлов не нужны.
//
//   python3 tests/tools/make-big-tree.py /tmp/chui-big-tree
//   CHUI_INDEX_BIG=/tmp/chui-big-tree ./build/tests/chui_tests bigTreeMeasurements
//
// (аргумент — имя слота без класса: main зовёт qExec на каждый класс, и
// «класс::слот» остальные классы сочли бы несуществующей функцией).
//
// Здесь три вопроса P4 и меряются: во что упирается сегмент постингов,
// сколько каталогов отваливается от потолка наблюдений (и что тогда стоит
// TTL 3 с) и что делает фильтр по литералам на дереве, где один файл больше
// потолка индексации. Цифры печатаются, а проверки держат только то, что не
// зависит от скорости диска: найденное находится, сегмент собирается один раз.
void TestProjectIndex::bigTreeMeasurements()
{
    const QString root = qEnvironmentVariable("CHUI_INDEX_BIG");
    if (root.isEmpty())
        QSKIP("замер на большом дереве выключен: нужен CHUI_INDEX_BIG=<корень>");
    QVERIFY2(QFileInfo(root).isDir(), qPrintable(root));

    // Кэш сегмента — свой: мерить надо этот корень, а не чужой файл с диска.
    QTemporaryDir cache;
    QVERIFY(cache.isValid());
    qputenv("CHUI_INDEX_CACHE", QFile::encodeName(cache.path()));
    QVERIFY(ProjectIndex::attachWatcher());

    // ── холодный обход: список путей, подпись (stat на каждый файл), память,
    //    сегмент постингов — всё это один scanLocked ──
    QElapsedTimer clock;
    clock.start();
    ProjectIndex::invalidate(root);
    bool truncated = true;
    const QStringList files = ProjectIndex::files(root, &truncated);
    const qint64 coldMs = clock.elapsed();
    QVERIFY(!truncated);
    QVERIFY(files.size() >= 100000);

    const ProjectIndex::Stats stats = ProjectIndex::stats(root);
    qint64 segmentBytes = 0;
    for (QDirIterator walk(cache.path(), QDir::Files, QDirIterator::Subdirectories);
         walk.hasNext();) {
        walk.next();
        segmentBytes += walk.fileInfo().size();
    }
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] список: файлов %1, холодный обход %2 мс")
                             .arg(files.size())
                             .arg(coldMs);
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] память: индексировано %1, текст %2 КБ, "
                                        "триграмм %3, покрыт целиком %4")
                             .arg(stats.indexed)
                             .arg(stats.bytes / 1024)
                             .arg(stats.postings)
                             .arg(stats.covered);
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] сегмент: есть %1, файлов в нём %2 из %3, "
                                        "на диске %4 КБ")
                             .arg(stats.segment)
                             .arg(stats.segmentFiles)
                             .arg(files.size())
                             .arg(segmentBytes / 1024);
    QVERIFY(stats.segment);

    // Сегмент покрыл не весь список — значит упёрлись в потолок пар
    // (kMaxSegmentPairs), и файлы за покрытием читаются с диска на каждом
    // поиске. На однородном дереве потолок не достигается, на дереве с
    // разными словами в файлах — достигается, и проверки ниже это учитывают.
    const bool segmentCapped = stats.segmentFiles < files.size();
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] потолок пар достигнут: %1")
                             .arg(segmentCapped ? QStringLiteral("да") : QStringLiteral("нет"));

    // ── наблюдение: сколько каталогов попало под потолки ──
    int dirs = 0;
    for (QDirIterator walk(root, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
         walk.hasNext();) {
        walk.next();
        ++dirs;
    }
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] наблюдение: каталогов в дереве %1 (потолок "
                                        "%2), файлов в памяти %3 (потолок %4), "
                                        "watchCapped %5, каталогов отвалилось %6")
                             .arg(dirs)
                             .arg(ProjectIndex::kMaxWatchedDirs)
                             .arg(stats.indexed)
                             .arg(ProjectIndex::kMaxWatchedFiles)
                             .arg(stats.watchCapped)
                             .arg(qMax(0, dirs - ProjectIndex::kMaxWatchedDirs));
    QVERIFY(stats.watching);

    // ── подстрочный поиск: в пределах TTL снимок свежий, файлы не читаются ──
    clock.restart();
    const ProjectIndex::Search warm =
        ProjectIndex::search(root, QStringLiteral("marker17"), QString(), 1);
    const qint64 warmMs = clock.elapsed();
    QVERIFY(!warm.matches.isEmpty());

    // Крупный файл на мегабайт: в память он не попадает никогда (потолок
    // индексации 512 КБ), живёт только постингами сегмента. Покрыт список
    // целиком — он отбирается постингами и читается один раз; за потолком пар
    // его читают вместе со всем остатком списка (это и видно по счётчику).
    clock.restart();
    const ProjectIndex::Search far =
        ProjectIndex::search(root, QStringLiteral("только_в_конце_большого"), QString(), 1);
    const qint64 farMs = clock.elapsed();
    QVERIFY(!far.matches.isEmpty());
    QCOMPARE(far.indexed, 0);
    if (!segmentCapped)
        QCOMPARE(far.fromDisk, 1);
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] поиск: в памяти %1 мс (из индекса %2, с диска "
                                        "%3), крупный файл (только сегмент) %4 мс (из индекса "
                                        "%5, с диска %6)")
                             .arg(warmMs)
                             .arg(warm.indexed)
                             .arg(warm.fromDisk)
                             .arg(farMs)
                             .arg(far.indexed)
                             .arg(far.fromDisk);

    // ── TTL вместо событий: снимок не покрыт целиком, поэтому через 3 с
    //    первый же поиск обходит дерево заново ──
    QTest::qWait(ProjectIndex::ttlMs() + 100);
    clock.restart();
    const ProjectIndex::Search afterTtl =
        ProjectIndex::search(root, QStringLiteral("marker17"), QString(), 1);
    const qint64 rescanMs = clock.elapsed();
    QVERIFY(!afterTtl.matches.isEmpty());
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] после TTL %1 мс: пересборка %2 мс (снимок "
                                        "считался устаревшим, события дерево не покрыли)")
                             .arg(ProjectIndex::ttlMs())
                             .arg(rescanMs);

    // ── правка и пересборка: как после git checkout — подпись списка другая,
    //    старый сегмент не годится и собирается заново ──
    QFile edited(QDir(root).absoluteFilePath(QStringLiteral("m00/pkg0000/unit000001.cpp")));
    QVERIFY(edited.open(QIODevice::Append));
    QVERIFY(edited.write("int правка_после_checkout = 1;\n") > 0);
    edited.close();
    const int buildsBefore = ProjectIndex::segmentBuildCount();
    ProjectIndex::invalidate(root);
    clock.restart();
    const ProjectIndex::Search rebuilt =
        ProjectIndex::search(root, QStringLiteral("правка_после_checkout"), QString(), 1);
    const qint64 rebuildMs = clock.elapsed();
    QVERIFY(!rebuilt.matches.isEmpty());
    QCOMPARE(ProjectIndex::segmentBuildCount(), buildsBefore + 1);
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] пересборка после правки: %1 мс (сегмент "
                                        "собран заново: подпись списка изменилась)")
                             .arg(rebuildMs);

    // ── регулярка: с обязательным литералом и без ──
    clock.restart();
    const ProjectIndex::Search withLiteral = ProjectIndex::searchRegex(
        root, QRegularExpression(QStringLiteral("marker(\\d+)\\s*=\\s*17")), QString(), 1);
    const qint64 literalMs = clock.elapsed();
    QVERIFY(!withLiteral.matches.isEmpty());

    // Шаблон без единого литерала: фильтру зацепиться не за что, и с диска
    // читается всё, что не влезло в память.
    clock.restart();
    const ProjectIndex::Search bare = ProjectIndex::searchRegex(
        root, QRegularExpression(QStringLiteral("\\d{2}\\s*=\\s*\\d{2};")), QString(), 1);
    const qint64 bareMs = clock.elapsed();
    QVERIFY(!bare.matches.isEmpty());

    // Крупный файл: он больше потолка индексации (512 КБ), но меньше потолка
    // сегмента — значит отбирается постингами, а читается один раз (мегабайт,
    // и только потом регулярка по нему).
    clock.restart();
    const ProjectIndex::Search bigFile = ProjectIndex::searchRegex(
        root, QRegularExpression(QStringLiteral("big_line_\\d+\\s*=\\s*\\d+;")), QString(), 1);
    const qint64 bigMs = clock.elapsed();
    QVERIFY(!bigFile.matches.isEmpty());
    qInfo().noquote() << QStringLiteral("[ЗАМЕР] регулярка: с литералом %1 мс (фильтр отсёк "
                                        "%2, с диска %3), без литерала %4 мс (отсёк %5, "
                                        "с диска %6), крупный файл по литералу %7 мс (с "
                                        "диска %8)")
                             .arg(literalMs)
                             .arg(withLiteral.filtered)
                             .arg(withLiteral.fromDisk)
                             .arg(bareMs)
                             .arg(bare.filtered)
                             .arg(bare.fromDisk)
                             .arg(bigMs)
                             .arg(bigFile.fromDisk);

    ProjectIndex::detachWatcher();
    ProjectIndex::invalidate();
    qunsetenv("CHUI_INDEX_CACHE");
}

// Палитра файлов (Ctrl+P и подсказка «@» в чате): список берётся у индекса
// проекта — один обход на проект, а не обход дерева на каждое нажатие.
class TestFileTree : public QObject
{
    Q_OBJECT

private slots:
    void listFilesFromIndex();
    void noisyDirsAreHidden();
    void gitignoreHidesOnlyItsOwnPath();
    void createBaseIsParentOfFile();
    void removedItemComesBackFromTrash();
    void removedBatchComesBackFromTrash();
    void movePathsTransfersAndSignals();
    void copyPathsLeavesSource();
    void localDropPathsSkipForeignUrls();
    void externalDropCopiesIntoProject();
    void transferRefusalsKeepEverything();
    void movedBatchComesBackWithUndo();
    void copyLeavesUndoAlone();
    void removedBatchSkipsNested();
    void namesCannotWalkOut();
    void refreshDropsIndex();
};

// Перенос пачки в другой каталог: файлы уезжают, о переезде узнаёт контроллер
// (itemRenamed — по нему переезжают открытые вкладки).
void TestFileTree::movePathsTransfersAndSignals()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/sub")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("lib")));
    const QString first = root + QStringLiteral("/src/a.cpp");
    const QString second = root + QStringLiteral("/src/b.cpp");
    for (const QString &path : {first, second}) {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("int x;\n");
    }

    FileTreeModel model;
    model.setRootPath(root);
    QSignalSpy renamed(&model, &FileTreeModel::itemRenamed);

    QCOMPARE(model.movePaths({first, second}, root + QStringLiteral("/lib")), 2);
    QVERIFY(!QFileInfo::exists(first));
    QVERIFY(!QFileInfo::exists(second));
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/lib/a.cpp")));
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/lib/b.cpp")));
    // Вкладки переезжают по этому сигналу: без него они смотрели бы в никуда.
    QCOMPARE(renamed.count(), 2);
    QCOMPARE(renamed.at(0).at(0).toString(), first);
    QCOMPARE(renamed.at(0).at(1).toString(), root + QStringLiteral("/lib/a.cpp"));

    // Папка переносится со всем содержимым.
    QCOMPARE(model.movePaths({root + QStringLiteral("/src")}, root + QStringLiteral("/lib")), 1);
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/lib/src/sub")));
}

// Копия оставляет источник на месте и не трогает вкладки: путь прежний жив.
void TestFileTree::copyPathsLeavesSource()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/sub")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("lib")));
    const QString file = root + QStringLiteral("/src/a.cpp");
    const QString inner = root + QStringLiteral("/src/sub/b.txt");
    for (const QString &path : {file, inner}) {
        QFile created(path);
        QVERIFY(created.open(QIODevice::WriteOnly));
        created.write("hello");
    }

    FileTreeModel model;
    model.setRootPath(root);
    QSignalSpy created(&model, &FileTreeModel::itemCreated);

    QCOMPARE(model.copyPaths({root + QStringLiteral("/src")}, root + QStringLiteral("/lib")), 1);
    QVERIFY(QFileInfo::exists(file));
    QVERIFY(QFileInfo::exists(inner));
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/lib/src/a.cpp")));
    // Содержимое копируется, а не только имя.
    QFile copied(root + QStringLiteral("/lib/src/sub/b.txt"));
    QVERIFY(copied.open(QIODevice::ReadOnly));
    QCOMPARE(copied.readAll(), QByteArray("hello"));
    QCOMPARE(created.count(), 1);
}

// Бросок извне: QML DragEvent отдаёт url, а модели нужны локальные пути —
// только существующие и без повторов. http и пропавший файл — не наш бросок.
void TestFileTree::localDropPathsSkipForeignUrls()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    const QString file = root + QStringLiteral("/dropped.txt");
    {
        QFile created(file);
        QVERIFY(created.open(QIODevice::WriteOnly));
        created.write("x");
    }

    FileTreeModel model;
    model.setRootPath(root);
    const QVariantList urls = {
        QUrl::fromLocalFile(file), QUrl::fromLocalFile(root + QStringLiteral("/gone.txt")),
        QUrl(QStringLiteral("https://example.com/a.txt")), QUrl::fromLocalFile(file)};
    // Дубль того же url — один путь: второй заход занял бы имя сам себе.
    QCOMPARE(model.localDropPaths(urls), QStringList{file});
    // Строка из старого смоука/C++ — тоже url (file:///...).
    QCOMPARE(model.localDropPaths({QVariant(QUrl::fromLocalFile(file).toString())}),
             QStringList{file});
    QVERIFY(model.localDropPaths({QUrl(QStringLiteral("https://example.com/a.txt"))}).isEmpty());
}

// Файлы из системного менеджера копируются в папку проекта (не переносятся):
// источник остаётся на месте, копия — в цели, и пути копий — тому, кто их
// открывает (explorer.autoOpenDroppedFile).
void TestFileTree::externalDropCopiesIntoProject()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    const QString project = root + QStringLiteral("/project");
    QVERIFY(QDir(project).mkpath(QStringLiteral("lib")));
    // Файл вне проекта — как будто его притащили из проводника ОС.
    const QString outside = root + QStringLiteral("/outside.cpp");
    {
        QFile created(outside);
        QVERIFY(created.open(QIODevice::WriteOnly));
        created.write("int x;\n");
    }

    FileTreeModel model;
    model.setRootPath(project);
    QSignalSpy created(&model, &FileTreeModel::itemCreated);

    const QStringList copied = model.importPaths({outside}, project + QStringLiteral("/lib"));
    QCOMPARE(copied, QStringList{project + QStringLiteral("/lib/outside.cpp")});
    QVERIFY(QFileInfo::exists(outside)); // источник цел — это копия, а не перенос
    QVERIFY(QFileInfo::exists(project + QStringLiteral("/lib/outside.cpp")));
    // Открытые вкладки и индекс проекта узнают о новом файле тем же сигналом,
    // что и при копии строк дерева.
    QCOMPARE(created.count(), 1);
    QCOMPARE(created.at(0).at(0).toString(), copied.first());
    // Копия отмены не обещает — как и Ctrl-бросок строк.
    QCOMPARE(model.undoCount(), 0);

    // Занятое имя — отказ всей пачке: ни копий, ни пустой тишины, причина
    // словами уходит в operationFailed.
    QSignalSpy failed(&model, &FileTreeModel::operationFailed);
    QVERIFY(model.importPaths({outside}, project + QStringLiteral("/lib")).isEmpty());
    QCOMPARE(failed.count(), 1);
    QVERIFY(failed.at(0).at(0).toString().contains(QStringLiteral("Уже существует")));

    // Папка извне копируется целиком — как обычная копия.
    const QString externalDir = root + QStringLiteral("/incoming");
    QVERIFY(QDir(externalDir).mkpath(QStringLiteral("nested")));
    {
        QFile inner(externalDir + QStringLiteral("/nested/a.txt"));
        QVERIFY(inner.open(QIODevice::WriteOnly));
        inner.write("a");
    }
    QCOMPARE(model.importPaths({externalDir}, project),
             QStringList{project + QStringLiteral("/incoming")});
    QVERIFY(QFileInfo::exists(project + QStringLiteral("/incoming/nested/a.txt")));
    QVERIFY(QFileInfo::exists(externalDir + QStringLiteral("/nested/a.txt")));
}

// Всё, что мешает переносу, проверяется ДО первой операции: пачка либо
// проходит целиком, либо не начинается.
void TestFileTree::transferRefusalsKeepEverything()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("a/nested")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("b")));
    const QString file = root + QStringLiteral("/a/a.cpp");
    {
        QFile created(file);
        QVERIFY(created.open(QIODevice::WriteOnly));
    }
    {
        // Занятое имя в цели.
        QFile taken(root + QStringLiteral("/b/a.cpp"));
        QVERIFY(taken.open(QIODevice::WriteOnly));
    }

    FileTreeModel model;
    model.setRootPath(root);
    QCOMPARE(model.transferRefusal({file}, root + QStringLiteral("/b")),
             QStringLiteral("Уже существует: a.cpp"));
    // Папка внутрь самой себя.
    QVERIFY(model.transferRefusal({root + QStringLiteral("/a")}, root + QStringLiteral("/a/nested"))
                .contains(QStringLiteral("внутрь себя")));
    // Строка уже лежит в этой папке.
    QVERIFY(model.transferRefusal({file}, root + QStringLiteral("/a"))
                .contains(QStringLiteral("уже лежит")));
    // Пропавший файл — отказ всей пачке, а не половина выполненной работы.
    QVERIFY(!model
                 .transferRefusal({file, root + QStringLiteral("/a/gone.cpp")},
                                  root + QStringLiteral("/b"))
                 .isEmpty());
    QCOMPARE(
        model.movePaths({file, root + QStringLiteral("/a/gone.cpp")}, root + QStringLiteral("/b")),
        0);
    QVERIFY(QFileInfo::exists(file));

    // Дубль той же строки в пачке — одна работа: без этого второй заход упирался
    // бы в имя, которое занял первый, и вся пачка откатывалась.
    QVERIFY(QDir(root).mkpath(QStringLiteral("c")));
    QCOMPARE(model.movePaths({file, file}, root + QStringLiteral("/c")), 1);
    QVERIFY(!QFileInfo::exists(file));
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/c/a.cpp")));
    QVERIFY(model.undoLast());
    QVERIFY(QFileInfo::exists(file));

    // Папка и файл внутри неё в одной пачке: файл едет вместе с папкой и
    // отдельно не переносится (его старого пути после первого переноса нет).
    QCOMPARE(model.movePaths({root + QStringLiteral("/a"), root + QStringLiteral("/a/a.cpp")},
                             root + QStringLiteral("/b")),
             1);
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/b/a/a.cpp")));
}

// Удачный перенос возвращается тем же «Вернуть»: пачка едет назад одной
// записью, а второй откат уже нечего делать.
void TestFileTree::movedBatchComesBackWithUndo()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("lib")));

    QStringList paths;
    for (const QString &name : {QStringLiteral("a.cpp"), QStringLiteral("b.cpp")}) {
        const QString path = root + QStringLiteral("/src/") + name;
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("int x;\n");
        paths.append(path);
    }

    FileTreeModel model;
    model.setRootPath(root);
    const QString target = root + QStringLiteral("/lib");
    QCOMPARE(model.movePaths(paths, target), 2);
    QCOMPARE(model.undoKind(), QStringLiteral("move"));
    QCOMPARE(model.undoCount(), 2);
    QCOMPARE(model.undoPath(), paths.first());

    // Откат — обратный перенос: вкладки узнают о нём тем же сигналом
    // переименования (new -> old), что и при прямом переезде.
    QSignalSpy renamed(&model, &FileTreeModel::itemRenamed);
    QVERIFY(model.undoLast());
    QCOMPARE(renamed.count(), 2);
    QCOMPARE(renamed.at(0).at(0).toString(), target + QStringLiteral("/a.cpp"));
    QCOMPARE(renamed.at(0).at(1).toString(), paths.first());
    for (const QString &path : paths) {
        QVERIFY(QFileInfo::exists(path));
        QVERIFY(!QFileInfo::exists(target + QLatin1Char('/') + QFileInfo(path).fileName()));
    }
    QCOMPARE(model.undoCount(), 0);
    QVERIFY(model.undoKind().isEmpty());
    QVERIFY(!model.undoLast());

    // Занятое место отмену не ломает втихую: возврат говорит о неудаче, а
    // запись одноразовая — второй раз то же действие не откатывается.
    QCOMPARE(model.movePaths({paths.first()}, target), 1);
    QFile taken(paths.first());
    QVERIFY(taken.open(QIODevice::WriteOnly));
    QSignalSpy failed(&model, &FileTreeModel::operationFailed);
    QVERIFY(!model.undoLast());
    QCOMPARE(failed.count(), 1);
    QVERIFY(failed.at(0).at(0).toString().contains(QStringLiteral("a.cpp")));
    QVERIFY(QFileInfo::exists(target + QStringLiteral("/a.cpp")));
}

// Копия отмены не обещает и чужую запись не портит: «Вернуть» остаётся про
// прежнее действие.
void TestFileTree::copyLeavesUndoAlone()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("lib")));
    const QString moved = root + QStringLiteral("/src/moved.cpp");
    const QString copied = root + QStringLiteral("/src/copied.cpp");
    for (const QString &path : {moved, copied}) {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
    }

    FileTreeModel model;
    model.setRootPath(root);
    const QString target = root + QStringLiteral("/lib");

    // Копия без прежней записи — отменять нечего.
    QCOMPARE(model.copyPaths({copied}, target), 1);
    QCOMPARE(model.undoCount(), 0);
    QVERIFY(model.undoKind().isEmpty());

    // После переноса запись про перенос, и копия её не заменяет.
    QCOMPARE(model.movePaths({moved}, target), 1);
    QCOMPARE(model.undoKind(), QStringLiteral("move"));
    QVERIFY(QFile::remove(target + QStringLiteral("/copied.cpp")));
    QCOMPARE(model.copyPaths({copied}, target), 1);
    QCOMPARE(model.undoKind(), QStringLiteral("move"));
    QCOMPARE(model.undoPath(), moved);

    QVERIFY(model.undoLast());
    QVERIFY(QFileInfo::exists(moved));
    // Копия переносом не считается и откатом не убирается.
    QVERIFY(QFileInfo::exists(target + QStringLiteral("/copied.cpp")));
}

// Удаление пачки: файл внутри выбранной папки и повтор строки — не отдельная
// работа. Раньше второй заход шёл по уже исчезнувшему пути, и человек видел
// «Не удалось переместить в корзину: a.txt» на своё же удаление.
void TestFileTree::removedBatchSkipsNested()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/sub")));
    const QString folder = root + QStringLiteral("/src");
    const QString inner = folder + QStringLiteral("/sub/a.txt");
    {
        QFile file(inner);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("text\n");
    }

    FileTreeModel model;
    model.setRootPath(root);
    QSignalSpy failed(&model, &FileTreeModel::operationFailed);
    QSignalSpy removed(&model, &FileTreeModel::itemRemoved);

    // Папка, файл внутри неё и папка ещё раз — в корзину уходит одна строка.
    QCOMPARE(model.removePaths({folder, inner, folder}), 1);
    QCOMPARE(failed.count(), 0);
    QVERIFY(!QFileInfo::exists(folder));
    QCOMPARE(removed.count(), 1);
    QCOMPARE(model.undoCount(), 1);

    // «Вернуть» возвращает папку со всем, что в ней было.
    QVERIFY(model.undoLast());
    QVERIFY(QFileInfo::exists(inner));
}

// «Обновить» в шапке панели: перечитывает корень и сбрасывает индекс путей —
// новый файл виден палитре и поиску сразу, а не после TTL.
void TestFileTree::refreshDropsIndex()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int x;\n")).isEmpty());

    // Свой TTL: тест меряет не время, а сброс индекса.
    ProjectIndex::setTtlMs(60000);
    FileTreeModel model;
    model.setRootPath(root);
    QCOMPARE(model.listFiles(QString(), 50).size(), 1);

    // Файл появился мимо модели (сеть, чужой процесс): индекс помнит прошлый
    // обход и до сброса его не видит.
    QVERIFY(!writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("int y;\n")).isEmpty());
    QCOMPARE(model.listFiles(QString(), 50).size(), 1);
    model.refresh();
    QCOMPARE(model.listFiles(QString(), 50).size(), 2);
    ProjectIndex::setTtlMs(0);
}

// Имя — это имя, а не путь: «sub/x» создал бы файл в подкаталоге, «../x» —
// вообще за пределами выбранной папки, и оба молча.
void TestFileTree::namesCannotWalkOut()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/sub")));
    const QString file = writeFile(dir, QStringLiteral("src/a.cpp"), QByteArrayLiteral("int x;\n"));
    QVERIFY(!file.isEmpty());

    FileTreeModel model;
    model.setRootPath(root);
    QSignalSpy failed(&model, &FileTreeModel::operationFailed);
    const QModelIndex parent = model.indexForPath(root + QStringLiteral("/src"));
    QVERIFY(parent.isValid());

    model.createFile(parent, QStringLiteral("sub/b.cpp"));
    model.createFolder(parent, QStringLiteral("../outside"));
    model.createFile(parent, QStringLiteral(".."));
    QCOMPARE(failed.count(), 3);
    QVERIFY(!QFileInfo::exists(root + QStringLiteral("/src/sub/b.cpp")));
    QVERIFY(!QFileInfo::exists(root + QStringLiteral("/outside")));

    // Переименование тем же правилом: строка остаётся на месте, причина — словами.
    failed.clear();
    const QModelIndex item = model.indexForPath(file);
    QVERIFY(item.isValid());
    model.rename(item, QStringLiteral("sub/b.cpp"));
    QCOMPARE(failed.count(), 1);
    QVERIFY(QFileInfo::exists(file));
    QVERIFY(!QFileInfo::exists(root + QStringLiteral("/src/sub/b.cpp")));

    // Обычное имя проходит: правило не запрещает работу.
    model.rename(item, QStringLiteral("b.cpp"));
    QCOMPARE(failed.count(), 1);
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/src/b.cpp")));
}

// Состояние дерева: ключ — корень проекта, поэтому открытие второго проекта не
// стирает раскрытие первого; файла нет — это не ошибка.
class TestTreeState : public QObject
{
    Q_OBJECT

private slots:
    void roundTripKeepsProjectsApart();
    void writesAndReadsFile();
    void refusesForeignVersion();
    void capsProjectsAndExpanded();
};

void TestTreeState::roundTripKeepsProjectsApart()
{
    TreeRestoreState first;
    // Вложенные пути идут после родителя, хотя записаны в другом порядке:
    // раскрывать надо сверху вниз, иначе строки ребёнка ещё нет.
    first.expanded = {QStringLiteral("/p/src/editor"), QStringLiteral("/p/src"),
                      QStringLiteral("/p/src")};
    first.selected = QStringLiteral("/p/src/main.cpp");
    first.scrollRow = 12;

    TreeRestoreState second;
    second.selected = QStringLiteral("/q/README.md");

    QHash<QString, TreeRestoreState> projects;
    projects.insert(QStringLiteral("/p"), first);
    projects.insert(QStringLiteral("/q"), second);

    QHash<QString, TreeRestoreState> parsed;
    QString error;
    QVERIFY(TreeState::fromJson(TreeState::toJson(projects), &parsed, &error));
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(parsed.size(), 2);
    const TreeRestoreState kept = parsed.value(QStringLiteral("/p"));
    // Дубль раскрытия убран, порядок — от короткого к длинному.
    QCOMPARE(kept.expanded,
             (QStringList{QStringLiteral("/p/src"), QStringLiteral("/p/src/editor")}));
    QCOMPARE(kept.selected, QStringLiteral("/p/src/main.cpp"));
    QCOMPARE(kept.scrollRow, 12);
    QCOMPARE(parsed.value(QStringLiteral("/q")).selected, QStringLiteral("/q/README.md"));
}

void TestTreeState::writesAndReadsFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("tree.json"));
    qputenv("CHUI_TREE_JSON", path.toUtf8());

    TreeRestoreState state;
    state.expanded = {QStringLiteral("/p/src")};
    state.selected = QStringLiteral("/p/src/main.cpp");
    QVERIFY(TreeState::save(QStringLiteral("/p"), state));

    TreeRestoreState other;
    other.selected = QStringLiteral("/q/a.txt");
    QVERIFY(TreeState::save(QStringLiteral("/q"), other));

    TreeRestoreState read;
    QVERIFY(TreeState::load(QStringLiteral("/p"), &read));
    QCOMPARE(read.selected, QStringLiteral("/p/src/main.cpp"));
    QCOMPARE(read.expanded, QStringList{QStringLiteral("/p/src")});
    // Второе сохранение не потеряло первое.
    QVERIFY(TreeState::load(QStringLiteral("/q"), &read));
    QCOMPARE(read.selected, QStringLiteral("/q/a.txt"));

    // Незнакомый корень — состояния нет, и это не ошибка.
    TreeRestoreState missing;
    QString error;
    QCOMPARE(TreeState::load(QStringLiteral("/nowhere"), &missing, &error), false);
    QVERIFY(error.isEmpty());
    qunsetenv("CHUI_TREE_JSON");
}

void TestTreeState::refusesForeignVersion()
{
    QHash<QString, TreeRestoreState> projects;
    QString error;
    QCOMPARE(
        TreeState::fromJson(QStringLiteral("{\"version\":99,\"projects\":{}}"), &projects, &error),
        false);
    QVERIFY(error.contains(QStringLiteral("99")));
    QCOMPARE(TreeState::fromJson(QStringLiteral("не json"), &projects, &error), false);
    QVERIFY(!error.isEmpty());
}

void TestTreeState::capsProjectsAndExpanded()
{
    QHash<QString, TreeRestoreState> projects;
    for (int i = 0; i < TreeState::kMaxProjects + 2; ++i) {
        TreeRestoreState state;
        state.selected = QStringLiteral("/p%1/a.txt").arg(i);
        // Свежие — позже: по этой метке давние и вытесняются.
        state.used = 1000 + i;
        projects.insert(QStringLiteral("/p%1").arg(i), state);
    }
    QHash<QString, TreeRestoreState> parsed;
    QVERIFY(TreeState::fromJson(TreeState::toJson(projects), &parsed));
    QCOMPARE(parsed.size(), TreeState::kMaxProjects);
    // Остались последние, первые два ушли.
    QVERIFY(!parsed.contains(QStringLiteral("/p0")));
    QVERIFY(!parsed.contains(QStringLiteral("/p1")));
    QVERIFY(parsed.contains(QStringLiteral("/p%1").arg(TreeState::kMaxProjects + 1)));

    // Раскрытие тоже с потолком: файл не должен расти вместе с деревом.
    TreeRestoreState many;
    for (int i = 0; i < TreeState::kMaxExpanded + 10; ++i)
        many.expanded.append(QStringLiteral("/p/dir%1").arg(i));
    QHash<QString, TreeRestoreState> one;
    one.insert(QStringLiteral("/p"), many);
    QVERIFY(TreeState::fromJson(TreeState::toJson(one), &parsed));
    QCOMPARE(parsed.value(QStringLiteral("/p")).expanded.size(), TreeState::kMaxExpanded);
}

// ── Git-статус рабочего дерева ───────────────────────────────────────────────
// Разбор `git status --porcelain=v1 -z` — чистая функция, поэтому проверяется
// без репозитория: пути в -z не экранируются, у переименования СЛЕДУЮЩАЯ
// запись — старый путь (фантом в дереве недопустим), а у каталогов статуса
// нет вовсе — пометку «внутри есть изменения» дорисовываем сами.
class TestGitStatus : public QObject
{
    Q_OBJECT

private slots:
    void porcelainParse();
    void summaryText();
    void liveRepository();
    void treeModelShowsStatus();
    void gitDirAndWorktree();
    void watcherNoticesGitCommands();
    void treeModelSeesExternalGit();
    void configCommandsDoNotRun();
};

void TestGitStatus::porcelainParse()
{
    const QByteArray porcelain = QByteArrayLiteral(" M src/a.cpp\0"
                                                   "?? new.txt\0"
                                                   "R  src/new_name.cpp\0src/old_name.cpp\0"
                                                   "A  staged.h\0"
                                                   "UU src/conflict.cpp\0"
                                                   "D  gone.txt\0"
                                                   " M src/deep/nested/c.cpp\0");
    const QHash<QString, QString> statuses = GitStatus::parse(porcelain, QStringLiteral("/proj/"));

    QCOMPARE(statuses.value(QStringLiteral("/proj/src/a.cpp")), QStringLiteral("M"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/new.txt")), QStringLiteral("?"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/src/new_name.cpp")), QStringLiteral("R"));
    // Старый путь переименования — не файл: разбери его как запись, в дереве
    // появилась бы строка-фантом.
    QVERIFY(!statuses.contains(QStringLiteral("/proj/src/old_name.cpp")));
    QCOMPARE(statuses.value(QStringLiteral("/proj/staged.h")), QStringLiteral("A"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/src/conflict.cpp")), QStringLiteral("U"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/gone.txt")), QStringLiteral("D"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/src/deep/nested/c.cpp")), QStringLiteral("M"));

    // Каталоги: svёрнутое дерево иначе ничего бы не показало.
    QCOMPARE(statuses.value(QStringLiteral("/proj/src")), QStringLiteral("*"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/src/deep")), QStringLiteral("*"));
    QCOMPARE(statuses.value(QStringLiteral("/proj/src/deep/nested")), QStringLiteral("*"));
    QVERIFY(!statuses.contains(QStringLiteral("/proj")));
    QCOMPARE(statuses.size(), 10);

    // Пустой вывод — « не репозиторий»/«чисто»: подсвечивать нечего.
    QVERIFY(GitStatus::parse(QByteArray(), QStringLiteral("/proj")).isEmpty());
}

void TestGitStatus::summaryText()
{
    const QHash<QString, QString> statuses = GitStatus::parse(
        QByteArrayLiteral(" M a.cpp\0 M b.cpp\0?? c.txt\0D  d.h\0"), QStringLiteral("/p"));
    QCOMPARE(GitStatus::summary(statuses),
             QStringLiteral("изменено 2 · удалено 1 · не отслеживается 1"));
    // Каталоги в счёт не идут: они лишь повторяют изменения своих файлов.
    QVERIFY(GitStatus::summary(
                GitStatus::parse(QByteArrayLiteral(" M src/a.cpp\0"), QStringLiteral("/p")))
                .contains(QStringLiteral("изменено 1")));
    QVERIFY(GitStatus::summary({}).isEmpty());
}

// Живой репозиторий во временном каталоге: проверяется сам вызов git и
// превращение относительных путей в абсолютные (делегат сверяет их с деревом).
void TestGitStatus::liveRepository()
{
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        QSKIP("git не установлен");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(runGit(dir.path(), {QStringLiteral("init"), QStringLiteral("-q")}));
    // Чистый репозиторий: git молчит — и дерево ничего не подсвечивает.
    QVERIFY(GitStatus::read(dir.path()).isEmpty());

    const QString tracked = dir.path() + QStringLiteral("/tracked.txt");
    {
        QFile file(tracked);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("one\n");
    }
    QVERIFY(runGit(dir.path(), {QStringLiteral("add"), QStringLiteral("tracked.txt")}));
    QVERIFY(runGit(dir.path(),
                   {QStringLiteral("-c"), QStringLiteral("user.email=t@t"), QStringLiteral("-c"),
                    QStringLiteral("user.name=t"), QStringLiteral("commit"), QStringLiteral("-qm"),
                    QStringLiteral("init")}));
    QVERIFY(GitStatus::read(dir.path()).isEmpty());

    {
        QFile file(tracked);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("two\n");
    }
    QFile untracked(dir.path() + QStringLiteral("/new.txt"));
    QVERIFY(untracked.open(QIODevice::WriteOnly));
    untracked.close();

    const QHash<QString, QString> statuses = GitStatus::read(dir.path());
    QCOMPARE(statuses.value(tracked), QStringLiteral("M"));
    QCOMPARE(statuses.value(dir.path() + QStringLiteral("/new.txt")), QStringLiteral("?"));
    QVERIFY(GitStatus::summary(statuses).contains(QStringLiteral("изменено 1")));
}

// Проводник: ответ git приходит из рабочего потока, а строка дерева берёт
// статус через rowInfo — значит счётчик обновлений обязан вырасти.
void TestGitStatus::treeModelShowsStatus()
{
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        QSKIP("git не установлен");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(runGit(dir.path(), {QStringLiteral("init"), QStringLiteral("-q")}));
    const QString fresh = dir.path() + QStringLiteral("/fresh.txt");
    {
        QFile file(fresh);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
    }

    FileTreeModel model;
    model.setRootPath(dir.path());
    model.refreshGitStatus();
    QTRY_VERIFY_WITH_TIMEOUT(
        model.rowInfoByPath(fresh).value(QStringLiteral("gitStatus")).toString() ==
            QLatin1String("?"),
        15000);
    // Сам корень в дереве не рисуется (это rootIndex), поэтому его git не
    // помечает: у строки-корня пометки нет, пометки — у файлов и папок внутри.
    QCOMPARE(model.rowInfoByPath(dir.path()).value(QStringLiteral("gitStatus")).toString(),
             QString());
    QVERIFY(model.gitSummary().contains(QStringLiteral("не отслеживается")));
    QVERIFY(model.gitRevision() > 0);

    // Делегат дерева берёт строку РОЛЯМИ модели, а не через TreeView.index(row):
    // индекс вида в момент перестройки дерева (layoutChanged от QFileSystemModel)
    // указывал не на ту строку, и проводник показывал чужой каталог.
    const QList<QByteArray> roles = model.roleNames().values();
    QVERIFY(roles.contains(QByteArrayLiteral("gitStatus")));
    QVERIFY(roles.contains(QByteArrayLiteral("isDir")));
    QVERIFY(roles.contains(QByteArrayLiteral("sizeText")));

    QTRY_VERIFY_WITH_TIMEOUT(model.indexForPath(fresh).isValid(), 15000);
    const QModelIndex freshRow = model.indexForPath(fresh);
    QCOMPARE(model.data(freshRow, FileTreeModel::GitStatusRole).toString(), QStringLiteral("?"));
    QCOMPARE(model.data(freshRow, FileTreeModel::IsDirRole).toBool(), false);
    QVERIFY(!model.data(freshRow, FileTreeModel::SizeTextRole).toString().isEmpty());
}

// `.git` бывает и файлом (worktree, подмодуль), а его отсутствие — это не
// «наблюдать не за чем»: за корнем всё равно надо смотреть, иначе `git init`
// в открытой папке останется незамеченным.
void TestGitStatus::gitDirAndWorktree()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(GitStatus::gitDir(dir.path()).isEmpty());

    const QString worktree = dir.path() + QStringLiteral("/wt");
    QVERIFY(QDir().mkpath(worktree));
    const QString dotGitPath = worktree + QStringLiteral("/.git");

    // Абсолютный gitdir: так его пишет `git worktree add` для внешнего пути.
    {
        QFile dotGit(dotGitPath);
        QVERIFY(dotGit.open(QIODevice::WriteOnly));
        dotGit.write("gitdir: " + (dir.path() + QStringLiteral("/main/.git")).toUtf8() + "\n");
    }
    QCOMPARE(GitStatus::gitDir(worktree),
             QDir::cleanPath(dir.path() + QStringLiteral("/main/.git")));

    // Относительный — путь считается от корня проекта, а не от cwd.
    {
        QFile dotGit(dotGitPath);
        QVERIFY(dotGit.open(QIODevice::WriteOnly | QIODevice::Truncate));
        dotGit.write("gitdir: ../main/.git\n");
    }
    QCOMPARE(GitStatus::gitDir(worktree),
             QDir::cleanPath(worktree + QStringLiteral("/../main/.git")));

    // Мусор в файле — не репозиторий: любой .git подряд брать нельзя.
    {
        QFile dotGit(dotGitPath);
        QVERIFY(dotGit.open(QIODevice::WriteOnly | QIODevice::Truncate));
        dotGit.write("nonsense\n");
    }
    QVERIFY(GitStatus::gitDir(worktree).isEmpty());
}

// Внешние команды git не проходят через модель: `git add` переписывает индекс,
// коммит — ссылку ветки. Наблюдение за .git обязано это заметить, иначе
// проводник показывал бы состояние на момент открытия проекта.
void TestGitStatus::watcherNoticesGitCommands()
{
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        QSKIP("git не установлен");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(runGit(dir.path(), {QStringLiteral("init"), QStringLiteral("-q")}));
    const QString git = dir.path() + QStringLiteral("/.git");

    GitStatus::Watcher watcher;
    // Хвостовой слэш нормализуется: иначе сравнение путей в модели расходится.
    watcher.setRoot(dir.path() + QLatin1Char('/'));
    QCOMPARE(watcher.root(), QDir::cleanPath(dir.path()));
    QVERIFY(watcher.watchedPaths().contains(git));
    QVERIFY(watcher.watchedPaths().contains(git + QStringLiteral("/HEAD")));

    const QString tracked = dir.path() + QStringLiteral("/tracked.txt");
    {
        QFile file(tracked);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("one\n");
    }

    // Событие о правке, сделанной ДО подписки, ждать нечего: spy создаётся
    // сразу после setRoot и до команд — а они идут после.
    QSignalSpy changed(&watcher, &GitStatus::Watcher::changed);
    QVERIFY(runGit(dir.path(), {QStringLiteral("add"), QStringLiteral("tracked.txt")}));
    QTRY_VERIFY_WITH_TIMEOUT(changed.count() > 0, 15000);

    // git переписывает индекс переименованием (tmp + rename), а наблюдение за
    // переименованным файлом QFileSystemWatcher снимает: если его не
    // переустановить, вторая команда пройдёт мимо.
    const int afterAdd = changed.count();
    QVERIFY(runGit(dir.path(),
                   {QStringLiteral("-c"), QStringLiteral("user.email=t@t"), QStringLiteral("-c"),
                    QStringLiteral("user.name=t"), QStringLiteral("commit"), QStringLiteral("-qm"),
                    QStringLiteral("init")}));
    QTRY_VERIFY_WITH_TIMEOUT(changed.count() > afterAdd, 15000);

    // Репозиторий, созданный в уже открытой папке: пока его не было, следили
    // за корнем — и появление .git тоже обязано дойти до вызывающего.
    QTemporaryDir plain;
    QVERIFY(plain.isValid());
    GitStatus::Watcher late;
    late.setRoot(plain.path());
    QCOMPARE(late.watchedPaths(), QStringList{QDir::cleanPath(plain.path())});
    QSignalSpy lateSpy(&late, &GitStatus::Watcher::changed);
    QVERIFY(runGit(plain.path(), {QStringLiteral("init"), QStringLiteral("-q")}));
    QTRY_VERIFY_WITH_TIMEOUT(lateSpy.count() > 0, 15000);
}

// Связка целиком: `git add` из терминала меняет строку под фильтром без
// единого действия в дереве.
void TestGitStatus::treeModelSeesExternalGit()
{
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        QSKIP("git не установлен");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(runGit(dir.path(), {QStringLiteral("init"), QStringLiteral("-q")}));

    FileTreeModel model;
    model.setRootPath(dir.path());
    QTRY_VERIFY_WITH_TIMEOUT(model.gitRevision() > 0, 15000);
    QVERIFY(model.gitSummary().isEmpty()); // репозиторий пуст — подсвечивать нечего

    const QString staged = dir.path() + QStringLiteral("/staged.txt");
    {
        QFile file(staged);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
    }
    QVERIFY(runGit(dir.path(), {QStringLiteral("add"), QStringLiteral("staged.txt")}));
    QTRY_VERIFY_WITH_TIMEOUT(model.gitSummary().contains(QStringLiteral("новых 1")), 15000);
}

// .git/config приезжает вместе с чужим архивом: core.fsmonitor — это команда,
// которую git запустит при чтении статуса. Свой вызов её не выполняет.
void TestGitStatus::configCommandsDoNotRun()
{
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        QSKIP("git не установлен");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(runGit(dir.path(), {QStringLiteral("init"), QStringLiteral("-q")}));

    QTemporaryDir side;
    QVERIFY(side.isValid());
    const QString marker = side.filePath(QStringLiteral("ran.txt"));
    const QString hook = side.filePath(QStringLiteral("hook.sh"));
    {
        QFile file(hook);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("#!/bin/sh\n: > '" + QFile::encodeName(marker) + "'\nexit 0\n");
    }
    QVERIFY(QFile::setPermissions(hook, QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                            QFileDevice::ExeOwner));
    QVERIFY(runGit(dir.path(), {QStringLiteral("config"), QStringLiteral("core.fsmonitor"), hook}));
    QVERIFY(runGit(dir.path(), {QStringLiteral("config"), QStringLiteral("core.pager"), hook}));

    // Репозиторий чист — и хук из конфига не запускался.
    QVERIFY(GitStatus::read(dir.path()).isEmpty());
    QVERIFY(!QFile::exists(marker));
}

// ── Замена по файлам проекта ─────────────────────────────────────────────────
// Самое опасное место панели поиска: массовая правка файлов. Проверяется во
// временном каталоге — кодировки (BOM, CRLF, чужой charset), «целое слово»
// с кириллицей, защита несохранённых правок и то, что между показом плана и
// записью файл мог измениться.
class TestProjectReplace : public QObject
{
    Q_OBJECT

private slots:
    void caseAndWholeWord();
    void planCountsAndPreview();
    void applyKeepsEncoding();
    void planSkipsUnsafeFiles();
    void planCanonicalPaths();
    void applyNoticesChangedFile();
    void undoRefusesLaterChanges();
    void regexWithCaptures();
};

namespace {

QString writeFileText(const QString &dir, const QString &name, const QByteArray &bytes)
{
    const QString path = dir + QLatin1Char('/') + name;
    QFile file(path);
    if (file.open(QIODevice::WriteOnly))
        file.write(bytes);
    return path;
}

} // namespace

void TestProjectReplace::caseAndWholeWord()
{
    ProjectReplace::Options plain;
    QCOMPARE(
        ProjectReplace::countMatches(QStringLiteral("Foo foo FOO"), QStringLiteral("foo"), plain),
        3);
    // Кириллица сравнивается средствами QString: в байтах регистр не смешать.
    QCOMPARE(ProjectReplace::countMatches(QStringLiteral("Найти найти НАЙТИ"),
                                          QStringLiteral("найти"), plain),
             3);

    ProjectReplace::Options strict;
    strict.caseSensitive = true;
    QCOMPARE(
        ProjectReplace::countMatches(QStringLiteral("Foo foo FOO"), QStringLiteral("foo"), strict),
        1);

    // Целое слово: внутри concat и рядом с подчёркиванием — не совпадение.
    ProjectReplace::Options word;
    word.wholeWord = true;
    QCOMPARE(ProjectReplace::countMatches(QStringLiteral("cat concat cat_x (cat)"),
                                          QStringLiteral("cat"), word),
             2);
    QCOMPARE(ProjectReplace::countMatches(QStringLiteral("кот котик (кот)"), QStringLiteral("кот"),
                                          word),
             2);
}

// Регулярка: needle — шаблон, а в replacement работают захваты. Литерал с
// обратным слэшем по-прежнему никак не толкуется — это отдельный режим.
void TestProjectReplace::regexWithCaptures()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFileText(dir.path(), QStringLiteral("calls.txt"),
                      QByteArrayLiteral("log(one, 1)\nsave(two, 2)\nlog(three, 3)\n"));

    ProjectReplace::Options options;
    options.regex = true;
    QCOMPARE(ProjectReplace::countMatches(QStringLiteral("log(one, 1) log(three, 3)"),
                                          QStringLiteral("log\\((\\w+), (\\d)\\)"), options),
             2);

    const ProjectReplace::Plan plan =
        ProjectReplace::plan(dir.path(), {path}, QStringLiteral("log\\((\\w+), (\\d)\\)"),
                             QStringLiteral("write(\\2, \\1)"), options);
    QCOMPARE(plan.files.size(), 1);
    QCOMPARE(plan.total, 2);
    QCOMPARE(plan.files.first().before, QStringLiteral("log(one, 1)"));
    QCOMPARE(plan.files.first().after, QStringLiteral("write(1, one)"));

    const ProjectReplace::Report report = ProjectReplace::apply(plan);
    QCOMPARE(report.files, 1);
    QCOMPARE(report.replaced, 2);
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()),
             QStringLiteral("write(1, one)\nsave(two, 2)\nwrite(3, three)\n"));

    // «Целое слово» у регулярки — те же границы: \blog() совпадает, xlog — нет.
    ProjectReplace::Options word;
    word.regex = true;
    word.wholeWord = true;
    QCOMPARE(
        ProjectReplace::countMatches(QStringLiteral("log xlog log2"), QStringLiteral("log"), word),
        1);
    // Битый шаблон — ни одного совпадения, а не ошибка на весь проект.
    QCOMPARE(
        ProjectReplace::countMatches(QStringLiteral("log(1)"), QStringLiteral("log("), options), 0);
}

void TestProjectReplace::planCountsAndPreview()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = writeFileText(dir.path(), QStringLiteral("a.txt"),
                                        QByteArrayLiteral("one two\nthree two\n"));
    const QString second =
        writeFileText(dir.path(), QStringLiteral("b.txt"), QByteArrayLiteral("two\n"));

    ProjectReplace::Options options;
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        dir.path(), {first, second}, QStringLiteral("two"), QStringLiteral("2"), options);

    QCOMPARE(plan.files.size(), 2);
    QCOMPARE(plan.total, 3);
    // Путь от корня — так файл показывает панель; путь абсолютный — для записи.
    QCOMPARE(plan.files.at(0).file, QStringLiteral("a.txt"));
    QCOMPARE(plan.files.at(0).path, first);
    QCOMPARE(plan.files.at(0).count, 2);
    QCOMPARE(plan.files.at(0).line, 1);
    QCOMPARE(plan.files.at(0).before, QStringLiteral("one two"));
    QCOMPARE(plan.files.at(0).after, QStringLiteral("one 2"));
    QCOMPARE(plan.files.at(1).line, 1);

    // Один и тот же путь дважды (разные строки результата) — один файл плана.
    const ProjectReplace::Plan once = ProjectReplace::plan(
        dir.path(), {first, first}, QStringLiteral("two"), QStringLiteral("2"), options);
    QCOMPARE(once.files.size(), 1);
}

void TestProjectReplace::applyKeepsEncoding()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // BOM и CRLF — часть файла: после замены они обязаны остаться на месте.
    const QString path = writeFileText(dir.path(), QStringLiteral("crlf.txt"),
                                       QByteArray("\xEF\xBB\xBF"
                                                  "line one\r\nline two\r\n"));

    ProjectReplace::Options options;
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        dir.path(), {path}, QStringLiteral("two"), QStringLiteral("2"), options);
    QCOMPARE(plan.total, 1);

    const ProjectReplace::Report report = ProjectReplace::apply(plan);
    QCOMPARE(report.files, 1);
    QCOMPARE(report.replaced, 1);
    QCOMPARE(report.written, QStringList{path});
    QVERIFY(report.failed.isEmpty());

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray saved = file.readAll();
    QVERIFY(saved.startsWith(QByteArray("\xEF\xBB\xBF")));
    QCOMPARE(saved, QByteArray("\xEF\xBB\xBF"
                               "line one\r\nline 2\r\n"));

    // Откат: снимок хранит байты «до» и отпечаток записанного, поэтому файл
    // возвращается байт в байт — вместе с BOM и CRLF.
    QCOMPARE(report.snapshots.size(), 1);
    QCOMPARE(report.snapshots.first().path, path);
    QVERIFY(report.snapshots.first().before.startsWith(QByteArray("\xEF\xBB\xBF")));

    const ProjectReplace::UndoReport undone = ProjectReplace::undo(report.snapshots);
    QCOMPARE(undone.files, 1);
    QCOMPARE(undone.restored, QStringList{path});
    file.close();
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("\xEF\xBB\xBF"
                                        "line one\r\nline two\r\n"));
}

void TestProjectReplace::planSkipsUnsafeFiles()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString clean =
        writeFileText(dir.path(), QStringLiteral("clean.txt"), QByteArrayLiteral("needle\n"));
    // Длина задана явно: QByteArray(const char*) обрезал бы строку на NUL,
    // и «двоичный» файл оказался бы обычным текстом.
    const QString binary =
        writeFileText(dir.path(), QStringLiteral("bin.dat"), QByteArray("needle\0\x01", 8));
    // Не UTF-8 (битая последовательность cp1251): перекодировать — испортить.
    const QString legacy =
        writeFileText(dir.path(), QStringLiteral("old.txt"), QByteArray("\xC0\xC1 needle"));
    const QString protectedFile =
        writeFileText(dir.path(), QStringLiteral("open.txt"), QByteArrayLiteral("needle\n"));

    ProjectReplace::Options options;
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        dir.path(), {clean, binary, legacy, protectedFile, QStringLiteral("/etc/passwd")},
        QStringLiteral("needle"), QStringLiteral("x"), options, QStringList{protectedFile});

    QCOMPARE(plan.files.size(), 1);
    QCOMPARE(plan.files.first().file, QStringLiteral("clean.txt"));
    QCOMPARE(plan.skipped.size(), 4);
    QVERIFY(plan.skipped.join(QLatin1Char(';')).contains(QStringLiteral("двоичный")));
    QVERIFY(plan.skipped.join(QLatin1Char(';')).contains(QStringLiteral("не UTF-8")));
    QVERIFY(plan.skipped.join(QLatin1Char(';')).contains(QStringLiteral("несохранёнными")));
    QVERIFY(plan.skipped.join(QLatin1Char(';')).contains(QStringLiteral("вне проекта")));
}

// «Внутри проекта» проверяется каноническими путями: ссылка `alias -> outside`,
// лежащая в дереве, иначе прошла бы как обычный каталог, и замена записала бы
// файл за пределами проекта. Обратная сторона — защита открытых вкладок:
// protectedPaths приходят из другого компонента обычными строками, поэтому
// канонизируются обе стороны, и файл, найденный через ссылку внутри дерева,
// узнаётся как тот же самый.
void TestProjectReplace::planCanonicalPaths()
{
    QTemporaryDir dir;
    QTemporaryDir outside;
    QVERIFY(dir.isValid() && outside.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("sub")));
    writeFileText(outside.path(), QStringLiteral("secret.txt"), QByteArrayLiteral("needle\n"));
    const QString real =
        writeFileText(dir.path(), QStringLiteral("sub/real.txt"), QByteArrayLiteral("needle\n"));
    const QString plain =
        writeFileText(dir.path(), QStringLiteral("plain.txt"), QByteArrayLiteral("needle\n"));
    if (!QFile::link(outside.path(), dir.path() + QStringLiteral("/alias")) ||
        !QFile::link(dir.path() + QStringLiteral("/sub"), dir.path() + QStringLiteral("/inner"))) {
        QSKIP("символические ссылки не поддерживаются");
    }

    ProjectReplace::Options options;
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        dir.path(),
        {dir.path() + QStringLiteral("/alias/secret.txt"), // наружу — нельзя
         dir.path() + QStringLiteral("/inner/real.txt"), // тот же файл через ссылку
         plain},                                         // обычный файл проекта
        QStringLiteral("needle"), QStringLiteral("x"), options, QStringList{real});

    QCOMPARE(plan.files.size(), 1);
    QCOMPARE(plan.files.first().file, QStringLiteral("plain.txt"));
    QCOMPARE(plan.skipped.size(), 2);
    QVERIFY(plan.skipped.join(QLatin1Char(';')).contains(QStringLiteral("вне проекта")));
    QVERIFY(plan.skipped.join(QLatin1Char(';')).contains(QStringLiteral("несохранёнными")));

    const ProjectReplace::Report report = ProjectReplace::apply(plan);
    QCOMPARE(report.files, 1);
    // За ссылкой ничего не тронуто: туда писать было нечего.
    QFile secret(outside.path() + QStringLiteral("/secret.txt"));
    QVERIFY(secret.open(QIODevice::ReadOnly));
    QCOMPARE(secret.readAll(), QByteArrayLiteral("needle\n"));
    secret.close();
    QFile protectedOne(real);
    QVERIFY(protectedOne.open(QIODevice::ReadOnly));
    QCOMPARE(protectedOne.readAll(), QByteArrayLiteral("needle\n"));
    protectedOne.close();
    QFile written(plain);
    QVERIFY(written.open(QIODevice::ReadOnly));
    QCOMPARE(written.readAll(), QByteArrayLiteral("x\n"));
}

void TestProjectReplace::applyNoticesChangedFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFileText(dir.path(), QStringLiteral("a.txt"), QByteArrayLiteral("needle\n"));

    ProjectReplace::Options options;
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        dir.path(), {path}, QStringLiteral("needle"), QStringLiteral("x"), options);
    QCOMPARE(plan.total, 1);

    // Между планом и подтверждением файл правили снаружи: записывать старое
    // содержимое нельзя, а совпадений больше нет — честный отказ.
    writeFileText(dir.path(), QStringLiteral("a.txt"), QByteArrayLiteral("changed\n"));
    const ProjectReplace::Report report = ProjectReplace::apply(plan);
    QCOMPARE(report.files, 0);
    QCOMPARE(report.replaced, 0);
    QCOMPARE(report.failed.size(), 1);
    QVERIFY(report.failed.first().contains(QStringLiteral("совпадений больше нет")));

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("changed\n"));
}

// Откат последней замены: файл, который после неё правили (сохранили в
// редакторе, переключили ветку), не трогается — отмена не должна затирать
// работу, сделанную уже после замены.
void TestProjectReplace::undoRefusesLaterChanges()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString changed =
        writeFileText(dir.path(), QStringLiteral("changed.txt"), QByteArrayLiteral("needle\n"));
    const QString busy =
        writeFileText(dir.path(), QStringLiteral("busy.txt"), QByteArrayLiteral("needle\n"));

    ProjectReplace::Options options;
    const ProjectReplace::Plan plan = ProjectReplace::plan(
        dir.path(), {changed, busy}, QStringLiteral("needle"), QStringLiteral("x"), options);
    const ProjectReplace::Report report = ProjectReplace::apply(plan);
    QCOMPARE(report.files, 2);

    // Один файл поправили снаружи, второй открыт с несохранёнными правками:
    // откат обязан промолчать по обоим, а не затереть чужую работу.
    writeFileText(dir.path(), QStringLiteral("changed.txt"), QByteArrayLiteral("x later\n"));
    const ProjectReplace::UndoReport undone =
        ProjectReplace::undo(report.snapshots, QStringList{busy});
    QCOMPARE(undone.files, 0);
    QCOMPARE(undone.skipped.size(), 2);
    QVERIFY(undone.skipped.join(QLatin1Char(';')).contains(QStringLiteral("изменился после")));
    QVERIFY(undone.skipped.join(QLatin1Char(';')).contains(QStringLiteral("несохранёнными")));

    QFile file(changed);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("x later\n"));
    file.close();
    file.setFileName(busy);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("x\n"));
}

// Панель поиска по проекту: модель — тонкая обёртка над ProjectIndex, поэтому
// проверяется то, чего у индекса нет: роли строк и абсолютный путь для перехода
// к совпадению, победа последнего запроса и сброс строк.
class TestProjectSearchModel : public QObject
{
    Q_OBJECT

private slots:
    void reportsRolesAndAbsolutePath();
    void latestQueryWins();
    void clearDropsRowsAndInFlight();
    void scopeAndMasksNarrowSearch();
};

void TestProjectSearchModel::reportsRolesAndAbsolutePath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("sub")));
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int alpha;\nint beta;\n"))
                 .isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("sub/b.cpp"), QByteArrayLiteral("// alpha here\n"))
                 .isEmpty());

    ProjectIndex::invalidate();
    ProjectSearchModel model;
    model.setRootPath(dir.path());
    model.setQuery(QStringLiteral("alpha"));
    model.search();
    QTRY_VERIFY_WITH_TIMEOUT(!model.searching(), 10000);
    QCOMPARE(model.count(), 2);

    // Порядок — как список путей индекса: сначала файл в корне, потом подкаталог.
    const QModelIndex first = model.index(0, 0);
    QCOMPARE(model.data(first, ProjectSearchModel::FileRole).toString(), QStringLiteral("a.cpp"));
    QCOMPARE(model.data(first, ProjectSearchModel::LineRole).toInt(), 1);
    QCOMPARE(model.data(first, ProjectSearchModel::TextRole).toString(),
             QStringLiteral("int alpha;"));
    // Переход к строке идёт от абсолютного пути: относительный openPath() не
    // поймёт — он считает его от рабочего каталога процесса.
    QCOMPARE(model.data(first, ProjectSearchModel::PathRole).toString(),
             QFileInfo(dir.filePath(QStringLiteral("a.cpp"))).absoluteFilePath());

    // rowInfo — та же строка одним словарём (им пользуются клавиши в панели).
    const QVariantMap info = model.rowInfo(1);
    QCOMPARE(info.value(QStringLiteral("file")).toString(), QStringLiteral("sub/b.cpp"));
    QCOMPARE(info.value(QStringLiteral("line")).toInt(), 1);
    QCOMPARE(info.value(QStringLiteral("path")).toString(),
             QFileInfo(dir.filePath(QStringLiteral("sub/b.cpp"))).absoluteFilePath());
    QVERIFY(info.value(QStringLiteral("text")).toString().contains(QStringLiteral("alpha")));

    // Индекс у строки вне диапазона — пусто, а не падение: QML может спросить
    // строку, которую только что срезал лимит.
    QVERIFY(model.rowInfo(99).isEmpty());
    ProjectIndex::invalidate();
}

// Область поиска: папка, «файлы» и «кроме». Раньше поиск шёл от корня и
// фильтров не знал — ни «искать в этой папке», ни масок.
void TestProjectSearchModel::scopeAndMasksNarrowSearch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("src")));
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("docs")));
    QVERIFY(
        !writeFile(dir, QStringLiteral("src/a.cpp"), QByteArrayLiteral("int needle;\n")).isEmpty());
    QVERIFY(
        !writeFile(dir, QStringLiteral("src/a.h"), QByteArrayLiteral("int needle;\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("docs/a.md"), QByteArrayLiteral("needle\n")).isEmpty());

    ProjectIndex::invalidate(dir.path());
    ProjectSearchModel model;
    model.setRootPath(dir.path());
    model.setQuery(QStringLiteral("needle"));

    // Порядок обхода дерева — не часть области поиска: сравниваем как множество.
    const auto files = [&model]() {
        QStringList out;
        for (int row = 0; row < model.count(); ++row)
            out.append(model.rowInfo(row).value(QStringLiteral("file")).toString());
        out.sort();
        return out;
    };

    model.search();
    QTRY_VERIFY_WITH_TIMEOUT(!model.searching(), 10000);
    QCOMPARE(files(), QStringList({QStringLiteral("docs/a.md"), QStringLiteral("src/a.cpp"),
                                   QStringLiteral("src/a.h")}));
    QCOMPARE(model.filtered(), false);

    // Маска «файлы» — одна или несколько через запятую.
    model.setInclude(QStringLiteral("*.cpp"));
    QCOMPARE(model.filtered(), true);
    model.search();
    QTRY_VERIFY_WITH_TIMEOUT(!model.searching(), 10000);
    QCOMPARE(files(), QStringList({QStringLiteral("src/a.cpp")}));

    // Папка сужает до подкаталога — как «Искать в этой папке» из проводника.
    model.setInclude(QString());
    model.setScope(QStringLiteral("docs"));
    model.search();
    QTRY_VERIFY_WITH_TIMEOUT(!model.searching(), 10000);
    QCOMPARE(files(), QStringList({QStringLiteral("docs/a.md")}));

    // Абсолютный путь папки превращается в путь от корня.
    model.setScopePath(dir.filePath(QStringLiteral("src")));
    QCOMPARE(model.scope(), QStringLiteral("src"));

    // «Кроме» сильнее «файлов».
    model.setInclude(QString());
    model.setExclude(QStringLiteral("*.h"));
    model.search();
    QTRY_VERIFY_WITH_TIMEOUT(!model.searching(), 10000);
    QCOMPARE(files(), QStringList({QStringLiteral("src/a.cpp")}));

    // Сброс области — снова весь проект.
    model.clearFilters();
    QCOMPARE(model.filtered(), false);
    model.search();
    QTRY_VERIFY_WITH_TIMEOUT(!model.searching(), 10000);
    QCOMPARE(model.count(), 3);
    ProjectIndex::invalidate();
}

// Запрос, набранный поверх идущего поиска, должен победить: старый ответ
// приходит с другим поколением и в модель не попадает.
void TestProjectSearchModel::latestQueryWins()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int alpha;\nint beta;\n"))
                 .isEmpty());

    ProjectIndex::invalidate();
    ProjectSearchModel model;
    model.setRootPath(dir.path());
    model.setQuery(QStringLiteral("alpha"));
    model.search();
    model.setQuery(QStringLiteral("beta"));
    model.search();

    QTRY_COMPARE_WITH_TIMEOUT(model.count(), 1, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!model.searching(), 10000);
    QCOMPARE(model.data(model.index(0, 0), ProjectSearchModel::TextRole).toString(),
             QStringLiteral("int beta;"));
    ProjectIndex::invalidate();
}

void TestProjectSearchModel::clearDropsRowsAndInFlight()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(!writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int alpha;\n")).isEmpty());

    ProjectIndex::invalidate();
    ProjectSearchModel model;
    model.setRootPath(dir.path());
    model.setQuery(QStringLiteral("alpha"));
    model.search();
    // Сброс до ответа: строки не должны вернуться вместе с ответом.
    model.clear();
    QCOMPARE(model.count(), 0);
    QTRY_VERIFY_WITH_TIMEOUT(!model.searching(), 10000);
    QCOMPARE(model.count(), 0);
    QVERIFY(!model.more());
    QVERIFY(!model.listTruncated());

    // Смена корня — тоже сброс: результаты принадлежат прежнему проекту.
    model.setQuery(QStringLiteral("alpha"));
    model.search();
    QTRY_COMPARE_WITH_TIMEOUT(model.count(), 1, 10000);
    model.setRootPath(QString());
    QCOMPARE(model.count(), 0);
    ProjectIndex::invalidate();
}

// Границы проекта: корень «/» не должен ломать правило «внутри» — иначе на
// машине с проектом в корне замена по панели и файловые инструменты агента
// считали бы чужим всё, а проверка тихо отключалась бы вовсе.
class TestProjectPath : public QObject
{
    Q_OBJECT

private slots:
    void rootOfFilesystemIsInside();
    void siblingWithSamePrefixIsOutside();
    void trailingSlashRootWorks();
    // Путь файла из строки: абсолютный — как есть, относительный — от корня.
    void resolvesPathFromProjectRoot();
    // Путь для показа в панелях: от корня, а файл вне корня — полным.
    void relativePathFromProjectRoot();
};

void TestProjectPath::rootOfFilesystemIsInside()
{
    QCOMPARE(ProjectPath::insideCanonical(QStringLiteral("/"), QStringLiteral("/etc/passwd")),
             true);
    QCOMPARE(ProjectPath::inside(QStringLiteral("/"), QStringLiteral("/etc/passwd")), true);
    // Сам корень — тоже «внутри».
    QCOMPARE(ProjectPath::insideCanonical(QStringLiteral("/"), QStringLiteral("/")), true);
}

void TestProjectPath::siblingWithSamePrefixIsOutside()
{
    QCOMPARE(ProjectPath::insideCanonical(QStringLiteral("/tmp/x"), QStringLiteral("/tmp/xy/a")),
             false);
    QCOMPARE(ProjectPath::insideCanonical(QStringLiteral("/tmp/x"), QStringLiteral("/tmp/x/a")),
             true);
}

void TestProjectPath::trailingSlashRootWorks()
{
    QCOMPARE(ProjectPath::insideCanonical(QStringLiteral("/tmp/x/"), QStringLiteral("/tmp/x/a")),
             true);
    QCOMPARE(ProjectPath::insideCanonical(QString(), QStringLiteral("/tmp/x/a")), false);
}

void TestProjectPath::resolvesPathFromProjectRoot()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = QDir::cleanPath(dir.path());
    // writeFile не создаёт каталогов: подкаталог делаем сами — путь «src/…»
    // и есть тот случай, ради которого функция и нужна.
    QVERIFY(QDir(root).mkpath(QStringLiteral("src")));
    QVERIFY(!writeFile(dir, QStringLiteral("src/main.cpp"), QByteArrayLiteral("int main;\n"))
                 .isEmpty());

    // Относительный — от корня проекта, а не от рабочего каталога программы.
    QCOMPARE(ProjectPath::absolute(root, QStringLiteral("src/main.cpp")),
             QDir(root).absoluteFilePath(QStringLiteral("src/main.cpp")));
    // «.» и «..» внутри относительного пути убираются: один и тот же файл не
    // должен получать два разных имени вкладки.
    QCOMPARE(ProjectPath::absolute(root, QStringLiteral("./src/../src/main.cpp")),
             QDir(root).absoluteFilePath(QStringLiteral("src/main.cpp")));

    // Абсолютный путь вне корня проект не притягивает к себе: файл в /tmp
    // открывается как есть.
    QTemporaryDir outside;
    QVERIFY(outside.isValid());
    const QString foreign =
        writeFile(outside, QStringLiteral("свой.cpp"), QByteArrayLiteral("// чужой\n"));
    QVERIFY(!foreign.isEmpty());
    QCOMPARE(ProjectPath::absolute(root, foreign), QFileInfo(foreign).absoluteFilePath());

    // Пустой корень — от рабочего каталога процесса, как раньше: так открывают
    // файл до того, как проект выбран.
    QCOMPARE(ProjectPath::absolute(QString(), QStringLiteral("notes.txt")),
             QFileInfo(QStringLiteral("notes.txt")).absoluteFilePath());
    // Пустая строка — открывать нечего, а не текущий каталог.
    QVERIFY(ProjectPath::absolute(root, QString()).isEmpty());
    QVERIFY(ProjectPath::absolute(root, QStringLiteral("   ")).isEmpty());
}

void TestProjectPath::relativePathFromProjectRoot()
{
    const QString root = QStringLiteral("/tmp/project");
    // Внутри корня — короткий путь, как он и просится в панели.
    QCOMPARE(ProjectPath::relative(root, QStringLiteral("/tmp/project/src/main.cpp")),
             QStringLiteral("src/main.cpp"));
    // Файл вне корня остаётся полным: «../чужое» в панели не подскажет, где он.
    // Именно на этом расходилась диагностика с «Ссылками» и «Объявлением».
    QCOMPARE(ProjectPath::relative(root, QStringLiteral("/tmp/other/a.cpp")),
             QStringLiteral("/tmp/other/a.cpp"));
    // Сосед с тем же префиксом имени — тоже вне корня.
    QCOMPARE(ProjectPath::relative(root, QStringLiteral("/tmp/project2/a.cpp")),
             QStringLiteral("/tmp/project2/a.cpp"));
    // Корня нет (проект не открыт) — путь как есть.
    QCOMPARE(ProjectPath::relative(QString(), QStringLiteral("/tmp/project/src/main.cpp")),
             QStringLiteral("/tmp/project/src/main.cpp"));
}

// Правила .gitignore: шаблоны, `!`-отрицание, вложенные файлы и совпадение по
// имени — так же, как их видят дерево, индекс, поиск и обзор агента.
class TestIgnoreRules : public QObject
{
    Q_OBJECT

private slots:
    void namesAndMasks();
    void anchoredAndDirOnly();
    void negationAndComments();
    void nestedGitignore();
    void nameCheckForExplorer();
};

namespace {
// Дерево с одним .gitignore: содержимое пишется одной строкой — так виднее,
// какое правило что скрыло.
QSharedPointer<const IgnoreRules> rulesFor(const QTemporaryDir &dir, const QByteArray &content)
{
    if (writeFile(dir, QStringLiteral(".gitignore"), content).isEmpty())
        return {};
    return IgnoreRules::load(dir.path());
}
} // namespace

void TestIgnoreRules::namesAndMasks()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSharedPointer<const IgnoreRules> rules =
        rulesFor(dir, QByteArrayLiteral("venv\ndist\n*.log\nbuild\n"));
    QVERIFY(rules);
    QVERIFY(!rules->isEmpty());
    QCOMPARE(rules->patternCount(), 4);

    // Имя без слэша действует на ЛЮБОМ уровне — так же у git.
    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("venv")), true));
    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("src/venv")), true));
    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("src/venv/lib/python3")), false));
    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("build/out.o")), false));
    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("npm-debug.log")), false));
    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("src/app.log")), false));

    // Не подходящее ни под одно правило остаётся видимым.
    QVERIFY(!rules->ignores(dir.filePath(QStringLiteral("src/main.cpp")), false));
    QVERIFY(!rules->ignores(dir.filePath(QStringLiteral("src/main.cpp")), true));
    // Путь вне корня правилами не судится.
    QVERIFY(!rules->ignores(QStringLiteral("/etc/passwd"), false));
}

void TestIgnoreRules::anchoredAndDirOnly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSharedPointer<const IgnoreRules> rules =
        rulesFor(dir, QByteArrayLiteral("/top.log\ndocs/*.md\ncache/\n"));
    QVERIFY(rules);

    // Ведущий слэш — только от корня проекта.
    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("top.log")), false));
    QVERIFY(!rules->ignores(dir.filePath(QStringLiteral("src/top.log")), false));

    // Слэш внутри — путь от каталога своего .gitignore, «*» его не пересекает.
    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("docs/a.md")), false));
    QVERIFY(!rules->ignores(dir.filePath(QStringLiteral("docs/deep/a.md")), false));
    QVERIFY(!rules->ignores(dir.filePath(QStringLiteral("src/docs/a.md")), false));

    // Завершающий слэш — «только каталоги».
    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("cache")), true));
    QVERIFY(!rules->ignores(dir.filePath(QStringLiteral("cache")), false));
    // Но файл внутри скрытого каталога скрыт по самому каталогу.
    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("cache/data.bin")), false));
}

void TestIgnoreRules::negationAndComments()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSharedPointer<const IgnoreRules> rules =
        rulesFor(dir, QByteArrayLiteral("# комментарий\n*.tmp\n!keep.tmp\n\n  \n"));
    QVERIFY(rules);
    // Комментарий, пустые строки и пробелы правилами не считаются.
    QCOMPARE(rules->patternCount(), 2);

    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("a.tmp")), false));
    // Отрицание возвращает файл — последнее совпадение решает.
    QVERIFY(!rules->ignores(dir.filePath(QStringLiteral("keep.tmp")), false));
}

void TestIgnoreRules::nestedGitignore()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = QDir::cleanPath(dir.path());
    QVERIFY(QDir(root).mkpath(QStringLiteral("sub")));
    QVERIFY(!writeFile(dir, QStringLiteral(".gitignore"), QByteArrayLiteral("*.o\n")).isEmpty());
    // Вложенный файл правил: «здесь» — это каталог sub, а не корень.
    QVERIFY(!writeFile(dir, QStringLiteral("sub/.gitignore"), QByteArrayLiteral("local.txt\n"))
                 .isEmpty());

    const QSharedPointer<const IgnoreRules> rules = IgnoreRules::load(root);
    QVERIFY(rules);
    QCOMPARE(rules->patternCount(), 2);

    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("a.o")), false));
    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("sub/a.o")), false));
    QVERIFY(rules->ignores(dir.filePath(QStringLiteral("sub/local.txt")), false));
    // Правило вложенного файла живёт только в своём каталоге.
    QVERIFY(!rules->ignores(dir.filePath(QStringLiteral("local.txt")), false));
    // Сам .gitignore не скрыт: его правят руками.
    QVERIFY(!rules->ignores(dir.filePath(QStringLiteral(".gitignore")), false));
}

void TestIgnoreRules::nameCheckForExplorer()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSharedPointer<const IgnoreRules> rules =
        rulesFor(dir, QByteArrayLiteral("venv\ntarget\n*.log\n!keep.log\ndocs/*.md\n"));
    QVERIFY(rules);

    // Проводник знает только имя строки — маски и имена без слэша работают.
    QVERIFY(rules->ignoresName(QStringLiteral("venv")));
    QVERIFY(rules->ignoresName(QStringLiteral("target")));
    QVERIFY(rules->ignoresName(QStringLiteral("debug.log")));
    QVERIFY(!rules->ignoresName(QStringLiteral("keep.log")));
    QVERIFY(!rules->ignoresName(QStringLiteral("main.cpp")));
    // Правило со слэшем имени не знает: его судит индекс, где есть путь.
    QVERIFY(!rules->ignoresName(QStringLiteral("a.md")));
}

// «Показать в дереве» (Alt+F1): раскрытие файла в дереве проекта. Решение —
// какие папки раскрывать, что делать с фильтром и что сказать, если файла в
// дереве нет, — принимает модель (FileTreeModel::revealPlan); вид только
// раскрывает и прокручивает. Поэтому и проверяется без окна — кроме самого
// раскрытия, которое меряется строками настоящего TreeView.
class TestRevealInTree : public QObject
{
    Q_OBJECT

private slots:
    void planWalksAncestors();
    void treeHonorsGitignore();
    void outsideRootSaysSo();
    void filterIsReported();
    void panelRevealsAndSelects();
    void panelListensToTreeEvents();
    void panelKeepsMultiSelection();
    void panelFollowsRenameAndRemove();
};

void TestRevealInTree::planWalksAncestors()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/app")));
    const QString path =
        writeFile(dir, QStringLiteral("src/app/Main.cpp"), QByteArrayLiteral("// код\n"));
    QVERIFY(!path.isEmpty());

    FileTreeModel tree;
    tree.setRootPath(root);

    const QVariantMap plan = tree.revealPlan(path);
    QCOMPARE(plan.value(QStringLiteral("ok")).toBool(), true);
    QCOMPARE(plan.value(QStringLiteral("filtered")).toBool(), false);
    QVERIFY(plan.value(QStringLiteral("reason")).toString().isEmpty());
    // Путь отдаётся абсолютным: вкладка вправе звать с относительным.
    QCOMPARE(plan.value(QStringLiteral("path")).toString(), QFileInfo(path).absoluteFilePath());
    // Родители — от первого уровня проекта вниз, без самого корня: он и есть
    // rootIndex дерева, раскрывать его нечего.
    QCOMPARE(plan.value(QStringLiteral("ancestors")).toStringList(),
             QStringList({root + QStringLiteral("/src"), root + QStringLiteral("/src/app")}));

    // Файл у корня: раскрывать нечего, но план годен.
    const QString top = writeFile(dir, QStringLiteral("README.md"), QByteArrayLiteral("ok\n"));
    QVERIFY(!top.isEmpty());
    const QVariantMap topPlan = tree.revealPlan(top);
    QCOMPARE(topPlan.value(QStringLiteral("ok")).toBool(), true);
    QVERIFY(topPlan.value(QStringLiteral("ancestors")).toStringList().isEmpty());
}

// .gitignore проекта скрывает строки и в дереве, а не только в индексе и
// поиске: иначе venv, dist и target оставались бы в проводнике.
void TestRevealInTree::treeHonorsGitignore()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("venv/lib")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("src")));
    QVERIFY(!writeFile(dir, QStringLiteral(".gitignore"), QByteArrayLiteral("venv\n")).isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("src/main.cpp"), QByteArrayLiteral("// \n")).isEmpty());
    QVERIFY(
        !writeFile(dir, QStringLiteral("venv/lib/gen.cpp"), QByteArrayLiteral("// \n")).isEmpty());

    FileTreeModel tree;
    tree.setRootPath(root);
    // QFileSystemModel грузит каталоги в фоне: ждём, пока появится обычная папка.
    QTRY_VERIFY(tree.indexForPath(root + QStringLiteral("/src")).isValid());
    // Скрытый правилами каталог строки не получает — как будто его нет.
    QCOMPARE(tree.indexForPath(root + QStringLiteral("/venv")).isValid(), false);

    // Правило убрали — «Обновить» возвращает каталог: снимок правил собирается
    // заново, а не живёт до смены проекта.
    QVERIFY(!writeFile(dir, QStringLiteral(".gitignore"), QByteArray()).isEmpty());
    tree.refresh();
    QTRY_VERIFY(tree.indexForPath(root + QStringLiteral("/venv")).isValid());
}

void TestRevealInTree::outsideRootSaysSo()
{
    QTemporaryDir project;
    QTemporaryDir elsewhere;
    QVERIFY(project.isValid());
    QVERIFY(elsewhere.isValid());
    QVERIFY(QDir(project.path()).mkpath(QStringLiteral("src")));
    const QString path =
        writeFile(elsewhere, QStringLiteral("чужой.cpp"), QByteArrayLiteral("// не проекта\n"));
    QVERIFY(!path.isEmpty());

    FileTreeModel tree;
    tree.setRootPath(project.path());

    // Файл вне корня: в дереве такого узла нет и не будет — говорим словами.
    const QVariantMap plan = tree.revealPlan(path);
    QCOMPARE(plan.value(QStringLiteral("ok")).toBool(), false);
    QVERIFY(plan.value(QStringLiteral("reason")).toString().contains(QStringLiteral("вне корня")));
    QVERIFY(plan.value(QStringLiteral("ancestors")).toStringList().isEmpty());

    // Нечего раскрывать и по другим причинам: пустой путь и файла нет на диске.
    QVERIFY(!tree.revealPlan(QString()).value(QStringLiteral("reason")).toString().isEmpty());
    QVERIFY(tree.revealPlan(project.filePath(QStringLiteral("нет.cpp")))
                .value(QStringLiteral("reason"))
                .toString()
                .contains(QStringLiteral("нет на диске")));

    // Проект не открыт — тоже причина, а не пустой экран без объяснений.
    FileTreeModel empty;
    QVERIFY(empty.revealPlan(path)
                .value(QStringLiteral("reason"))
                .toString()
                .contains(QStringLiteral("Проект не открыт")));
}

void TestRevealInTree::filterIsReported()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/app")));
    const QString path =
        writeFile(dir, QStringLiteral("src/app/Main.cpp"), QByteArrayLiteral("// код\n"));
    QVERIFY(!path.isEmpty());

    FileTreeModel tree;
    tree.setRootPath(root);

    // Без фильтра строку видно — план обычный.
    QVERIFY(tree.indexForPath(path).isValid());
    QCOMPARE(tree.revealPlan(path).value(QStringLiteral("filtered")).toBool(), false);

    // Фильтр спрятал строку: путь в корне есть, а прокси-индекса нет.
    tree.setFilterText(QStringLiteral("совсем-другое-имя"));
    QVERIFY(!tree.indexForPath(path).isValid());
    const QVariantMap hidden = tree.revealPlan(path);
    QCOMPARE(hidden.value(QStringLiteral("ok")).toBool(), true);
    QCOMPARE(hidden.value(QStringLiteral("filtered")).toBool(), true);

    // Сняли фильтр — раскрывать снова есть по чему.
    tree.setFilterText(QString());
    QVERIFY(tree.indexForPath(path).isValid());
    QCOMPARE(tree.revealPlan(path).value(QStringLiteral("filtered")).toBool(), false);
}

void TestRevealInTree::panelRevealsAndSelects()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/app")));
    const QString path =
        writeFile(dir, QStringLiteral("src/app/Main.cpp"), QByteArrayLiteral("// код\n"));
    QVERIFY(!path.isEmpty());

    QTemporaryDir elsewhere;
    QVERIFY(elsewhere.isValid());
    const QString alien =
        writeFile(elsewhere, QStringLiteral("чужой.cpp"), QByteArrayLiteral("// не проекта\n"));
    QVERIFY(!alien.isEmpty());

    FileTreeModel tree;
    tree.setRootPath(root);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 400; height: 400\n"
                                        "    visible: true\n"
                                        "    ProjectPanel { id: panel }\n"
                                        "    property alias panelAlias: panel\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> window(component.create());
    QVERIFY2(window, qUtf8Printable(component.errorString()));

    QObject *panel = window->property("panelAlias").value<QObject *>();
    QVERIFY(panel);
    // Дерево и фильтр — настоящие: панель подсунута без контроллера.
    panel->setProperty("treeModel", QVariant::fromValue(static_cast<QObject *>(&tree)));
    // Срок жизни подсказки — свои, чтобы не ждать шесть секунд.
    panel->setProperty("noteTimeout", 150);
    QObject *view = panel->findChild<QObject *>(QStringLiteral("treeView"));
    QVERIFY2(view, "в панели нет дерева");

    // Каталоги грузятся в фоне: строки в дереве появляются не сразу.
    QTRY_VERIFY(view->property("rows").toInt() > 0);
    const int collapsed = view->property("rows").toInt();

    QVariant answer;
    QVERIFY(QMetaObject::invokeMethod(panel, "revealPath", Q_RETURN_ARG(QVariant, answer),
                                      Q_ARG(QVariant, QVariant(path))));
    QCOMPARE(answer.toString(), QString());
    QCOMPARE(panel->property("selectedPath").toString(), path);
    QCOMPARE(panel->property("note").toString(), QString());
    // Родители раскрыты: видимых строк стало больше, чем до раскрытия.
    QTRY_VERIFY(view->property("rows").toInt() > collapsed);

    // Фильтр спрятал строку: панель сама снимает его и раскрывает заново —
    // иначе «показать в дереве» молча не сделало бы ничего.
    tree.setFilterText(QStringLiteral("совсем-другое-имя"));
    QVERIFY(!tree.indexForPath(path).isValid());
    QVERIFY(QMetaObject::invokeMethod(panel, "revealPath", Q_RETURN_ARG(QVariant, answer),
                                      Q_ARG(QVariant, QVariant(path))));
    QCOMPARE(answer.toString(), QString());
    QVERIFY(tree.filterText().isEmpty());

    // Файл вне корня: причина возвращается и попадает в подсказку панели,
    // а выбор остаётся на прежнем файле.
    QVERIFY(QMetaObject::invokeMethod(panel, "revealPath", Q_RETURN_ARG(QVariant, answer),
                                      Q_ARG(QVariant, QVariant(alien))));
    QVERIFY(answer.toString().contains(QStringLiteral("вне корня")));
    QCOMPARE(panel->property("note").toString(), answer.toString());
    QCOMPARE(panel->property("selectedPath").toString(), path);

    // Подсказка — не вечная: гаснет по таймеру.
    QTRY_VERIFY_WITH_TIMEOUT(panel->property("note").toString().isEmpty(), 2000);
}

// Панель слушает модель: ошибки файловых операций видны, а смена проекта
// снимает выбор строки (иначе «Переименовать» ушло бы в чужой каталог).
void TestRevealInTree::panelListensToTreeEvents()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src")));
    const QString path = writeFile(dir, QStringLiteral("src/main.cpp"), QByteArrayLiteral("// \n"));
    QVERIFY(!path.isEmpty());

    FileTreeModel tree;
    tree.setRootPath(root);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 400; height: 400\n"
                                        "    visible: true\n"
                                        "    ProjectPanel { id: panel }\n"
                                        "    property alias panelAlias: panel\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> window(component.create());
    QVERIFY2(window, qUtf8Printable(component.errorString()));
    QObject *panel = window->property("panelAlias").value<QObject *>();
    QVERIFY(panel);
    panel->setProperty("treeModel", QVariant::fromValue(static_cast<QObject *>(&tree)));
    panel->setProperty("noteTimeout", 5000);

    QVariant answer;
    QVERIFY(QMetaObject::invokeMethod(panel, "revealPath", Q_RETURN_ARG(QVariant, answer),
                                      Q_ARG(QVariant, QVariant(path))));
    QCOMPARE(panel->property("selectedPath").toString(), path);

    // Ошибка операции: «Уже существует» доходит до подсказки панели, а не
    // уходит в никуда.
    QVERIFY(QDir(root + QStringLiteral("/src")).mkdir(QStringLiteral("main.cpp")) == false);
    const QModelIndex srcDir = tree.indexForPath(root + QStringLiteral("/src"));
    QVERIFY(srcDir.isValid());
    tree.createFile(srcDir, QStringLiteral("main.cpp"));
    QVERIFY2(panel->property("note").toString().contains(QStringLiteral("Уже существует")),
             qUtf8Printable(panel->property("note").toString()));

    // Смена проекта: выбор снят, путь прежнего проекта больше не висит.
    QTemporaryDir other;
    QVERIFY(other.isValid());
    tree.setRootPath(other.path());
    QTRY_COMPARE(panel->property("selectedPath").toString(), QString());
}

// Мультивыбор: Ctrl добавляет строку к выбору, повторный Ctrl — убирает.
// Источник — panel.selectedPaths, по нему же работают копирование и удаление.
void TestRevealInTree::panelKeepsMultiSelection()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    const QString first = writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("// a\n"));
    const QString second = writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("// b\n"));
    QVERIFY(!first.isEmpty() && !second.isEmpty());

    FileTreeModel tree;
    tree.setRootPath(root);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 400; height: 400\n"
                                        "    visible: true\n"
                                        "    ProjectPanel { id: panel }\n"
                                        "    property alias panelAlias: panel\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> window(component.create());
    QVERIFY2(window, qUtf8Printable(component.errorString()));
    QObject *panel = window->property("panelAlias").value<QObject *>();
    QVERIFY(panel);
    panel->setProperty("treeModel", QVariant::fromValue(static_cast<QObject *>(&tree)));

    const auto select = [panel](int modifiers, const QString &path) {
        QVariant ignored;
        return QMetaObject::invokeMethod(panel, "selectRow", Q_RETURN_ARG(QVariant, ignored),
                                         Q_ARG(QVariant, QVariant(modifiers)),
                                         Q_ARG(QVariant, QVariant(path)),
                                         Q_ARG(QVariant, QVariant(false)));
    };

    QVERIFY(select(0, first));
    QCOMPARE(panel->property("selectedPath").toString(), first);
    QCOMPARE(panel->property("selectionCount").toInt(), 1);

    // Ctrl — добавляет, не сбрасывая прежнюю строку.
    QVERIFY(select(int(Qt::ControlModifier), second));
    QCOMPARE(panel->property("selectionCount").toInt(), 2);
    QCOMPARE(panel->property("selectedPath").toString(), second);

    // Повторный Ctrl по той же строке — снимает её из выбора.
    QVERIFY(select(int(Qt::ControlModifier), second));
    QCOMPARE(panel->property("selectionCount").toInt(), 1);
    QCOMPARE(panel->property("selectedPath").toString(), first);

    // Обычный щелчок снова оставляет одну строку.
    QVERIFY(select(int(Qt::ControlModifier), second));
    QVERIFY(select(0, first));
    QCOMPARE(panel->property("selectionCount").toInt(), 1);

    // Признак папки относится к ТЕКУЩЕЙ строке. После Ctrl-снятия текущей
    // становится другая строка, и её isDir надо спросить у модели, а не брать
    // у снятой: иначе «Новый файл» ложится не в ту папку.
    QVERIFY(QDir(root).mkpath(QStringLiteral("sub")));
    const QString folder = root + QStringLiteral("/sub");
    const auto selectWith = [panel](int modifiers, const QString &path, bool isDir) {
        QVariant ignored;
        return QMetaObject::invokeMethod(panel, "selectRow", Q_RETURN_ARG(QVariant, ignored),
                                         Q_ARG(QVariant, QVariant(modifiers)),
                                         Q_ARG(QVariant, QVariant(path)),
                                         Q_ARG(QVariant, QVariant(isDir)));
    };
    QVERIFY(selectWith(0, folder, true));
    QCOMPARE(panel->property("selectedPath").toString(), folder);
    QCOMPARE(panel->property("selectedIsDir").toBool(), true);
    QVERIFY(selectWith(int(Qt::ControlModifier), first, false));
    QCOMPARE(panel->property("selectedPath").toString(), first);
    QCOMPARE(panel->property("selectedIsDir").toBool(), false);
    // Снимаем файл — текущей снова становится папка, и признак — её.
    QVERIFY(selectWith(int(Qt::ControlModifier), first, false));
    QCOMPARE(panel->property("selectedPath").toString(), folder);
    QCOMPARE(panel->property("selectedIsDir").toBool(), true);
}

// Строка переехала или исчезла — выбор едет за ней. Раньше выбранный путь
// оставался прежним, и F2 после переименования говорила «строка скрыта
// фильтром» (или ругалась на уже удалённый файл).
void TestRevealInTree::panelFollowsRenameAndRemove()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    const QString original = writeFile(dir, QStringLiteral("old.cpp"), QByteArrayLiteral("// \n"));
    QVERIFY(!original.isEmpty());

    FileTreeModel tree;
    tree.setRootPath(root);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 400; height: 400\n"
                                        "    visible: true\n"
                                        "    ProjectPanel { id: panel }\n"
                                        "    property alias panelAlias: panel\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> window(component.create());
    QVERIFY2(window, qUtf8Printable(component.errorString()));
    QObject *panel = window->property("panelAlias").value<QObject *>();
    QVERIFY(panel);
    panel->setProperty("treeModel", QVariant::fromValue(static_cast<QObject *>(&tree)));

    QVariant ignored;
    QVERIFY(QMetaObject::invokeMethod(
        panel, "selectRow", Q_RETURN_ARG(QVariant, ignored), Q_ARG(QVariant, QVariant(0)),
        Q_ARG(QVariant, QVariant(original)), Q_ARG(QVariant, QVariant(false))));
    QCOMPARE(panel->property("selectedPath").toString(), original);

    // Переименование мимо панели (F2 в модели): выбор едет за строкой.
    const QModelIndex item = tree.indexForPath(original);
    QVERIFY(item.isValid());
    tree.rename(item, QStringLiteral("new.cpp"));
    const QString renamed = root + QStringLiteral("/new.cpp");
    QVERIFY(QFileInfo::exists(renamed));
    QCOMPARE(panel->property("selectedPath").toString(), renamed);
    QCOMPARE(panel->property("selectionCount").toInt(), 1);
    QCOMPARE(panel->property("selectionAnchor").toString(), renamed);

    // Удаление выбранной строки: выбор пуст, а не указывает в никуда.
    QCOMPARE(tree.removePaths({renamed}), 1);
    QCOMPARE(panel->property("selectedPath").toString(), QString());
    QCOMPARE(panel->property("selectionCount").toInt(), 0);
    QCOMPARE(panel->property("selectedIsDir").toBool(), false);
}


void TestFileTree::listFilesFromIndex()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/editor")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("qml")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("build/CMakeFiles")));
    const auto write = [](const QString &path, const QByteArray &bytes) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly))
            return false;
        file.write(bytes);
        return true;
    };
    QVERIFY(write(root + QStringLiteral("/src/editor/CodeEditorItem.cpp"), "// код\n"));
    QVERIFY(write(root + QStringLiteral("/src/main.cpp"), "int main() {}\n"));
    // Двоичный или не текстовый по расширению файл: индексу он не нужен,
    // а палитре — нужен (человек вправе его открыть).
    QVERIFY(write(root + QStringLiteral("/qml/icon.svg"), "<svg/>\n"));
    QVERIFY(write(root + QStringLiteral("/build/CMakeFiles/generated.cpp"), "int x;\n"));

    FileTreeModel model;
    model.setRootPath(root);

    // Потолок списка соблюдается.
    QCOMPARE(model.listFiles(QString(), 2).size(), 2);

    // Подстрока без учёта регистра: «editoritem» находит CodeEditorItem.cpp.
    const QVariantList rows = model.listFiles(QStringLiteral("editoritem"), 10);
    QCOMPARE(rows.size(), 1);
    const QVariantMap row = rows.value(0).toMap();
    QCOMPARE(row.value(QStringLiteral("relPath")).toString(),
             QStringLiteral("src/editor/CodeEditorItem.cpp"));
    QCOMPARE(row.value(QStringLiteral("name")).toString(), QStringLiteral("CodeEditorItem.cpp"));
    QCOMPARE(row.value(QStringLiteral("dir")).toString(), QStringLiteral("src/editor"));
    QCOMPARE(row.value(QStringLiteral("path")).toString(),
             root + QStringLiteral("/src/editor/CodeEditorItem.cpp"));

    // build/ в палитру не попадает, а .svg — попадает: индекс хранит только
    // текст, список для палитры снимается тем же обходом без отбора.
    QStringList relPaths;
    const QVariantList all = model.listFiles(QString(), 100);
    for (const QVariant &value : all)
        relPaths.append(value.toMap().value(QStringLiteral("relPath")).toString());
    QVERIFY(relPaths.contains(QStringLiteral("qml/icon.svg")));
    QVERIFY(!relPaths.contains(QStringLiteral("build/CMakeFiles/generated.cpp")));
}

// Шумные каталоги в дереве не показываются, и список у них тот же, что у
// поиска и агента (ProjectPath::noisyNames).
void TestFileTree::noisyDirsAreHidden()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("build/deep")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("node_modules/pkg")));
    const auto write = [](const QString &path) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly);
    };
    QVERIFY(write(root + QStringLiteral("/src/main.cpp")));
    QVERIFY(write(root + QStringLiteral("/build/deep/generated.cpp")));
    QVERIFY(write(root + QStringLiteral("/node_modules/pkg/index.js")));

    FileTreeModel model;
    model.setRootPath(root);

    // Свой файл виден (с учётом фоновой загрузки каталогов).
    QTRY_VERIFY(model.indexForPath(root + QStringLiteral("/src/main.cpp")).isValid());
    QTRY_VERIFY(model.indexForPath(root + QStringLiteral("/src")).isValid());
    // Шумные — нет, и без всякого фильтра.
    QVERIFY(!model.indexForPath(root + QStringLiteral("/build")).isValid());
    QVERIFY(!model.indexForPath(root + QStringLiteral("/node_modules")).isValid());
    QVERIFY(!model.indexForPath(root + QStringLiteral("/build/deep/generated.cpp")).isValid());

    // «Показать в дереве» говорит причину, а не молчит.
    const QVariantMap plan = model.revealPlan(root + QStringLiteral("/build/deep/generated.cpp"));
    QCOMPARE(plan.value(QStringLiteral("ok")).toBool(), false);
    QVERIFY(plan.value(QStringLiteral("reason")).toString().contains(QStringLiteral("служебный")) ||
            plan.value(QStringLiteral("reason")).toString().contains(QStringLiteral("Служебный")));
}

// Правила .gitignore дерево применяет по пути, а не по одному имени: иначе «*»
// из logs/.gitignore или «*.json» из data/.gitignore накрывали бы весь проект —
// проводник показывал половину.
void TestFileTree::gitignoreHidesOnlyItsOwnPath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("logs")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("data")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("assets")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("dist")));
    const auto write = [](const QString &path, const QByteArray &bytes) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly))
            return false;
        file.write(bytes);
        return true;
    };
    QVERIFY(write(root + QStringLiteral("/.gitignore"),
                  QByteArrayLiteral("*.log\n!keep.log\ndist/\n")));
    // Такой файл ставят в каталог, содержимое которого не нужно git'у: раньше
    // его «*» прятал от проводника весь остальной проект.
    QVERIFY(
        write(root + QStringLiteral("/logs/.gitignore"), QByteArrayLiteral("*\n!.gitignore\n")));
    QVERIFY(write(root + QStringLiteral("/data/.gitignore"), QByteArrayLiteral("*.json\n")));

    QVERIFY(write(root + QStringLiteral("/src/main.cpp"), QByteArrayLiteral("int main() {}\n")));
    QVERIFY(write(root + QStringLiteral("/src/debug.log"), QByteArrayLiteral("шум\n")));
    QVERIFY(write(root + QStringLiteral("/src/keep.log"), QByteArrayLiteral("нужен\n")));
    QVERIFY(write(root + QStringLiteral("/data/config.json"), QByteArrayLiteral("{}\n")));
    QVERIFY(write(root + QStringLiteral("/assets/logo.png"), QByteArrayLiteral("png\n")));
    QVERIFY(write(root + QStringLiteral("/dist/bundle.js"), QByteArrayLiteral("js\n")));

    FileTreeModel model;
    model.setRootPath(root);

    // Проект виден целиком: файл из logs/.gitignore не накрывает чужой каталог.
    QTRY_VERIFY(model.indexForPath(root + QStringLiteral("/src/main.cpp")).isValid());
    QTRY_VERIFY(model.indexForPath(root + QStringLiteral("/src/keep.log")).isValid());
    QTRY_VERIFY(model.indexForPath(root + QStringLiteral("/assets/logo.png")).isValid());
    QTRY_VERIFY(model.indexForPath(root + QStringLiteral("/data")).isValid());

    // Скрыто ровно то, что скрыл бы git на этом самом месте.
    QVERIFY(!model.indexForPath(root + QStringLiteral("/src/debug.log")).isValid());
    QVERIFY(!model.indexForPath(root + QStringLiteral("/data/config.json")).isValid());
    QVERIFY(!model.indexForPath(root + QStringLiteral("/dist")).isValid());
    QVERIFY(!model.indexForPath(root + QStringLiteral("/dist/bundle.js")).isValid());
}

// «Новая папка/файл» рядом с выбранным: у файла это его каталог, у папки —
// она сама.
void TestFileTree::createBaseIsParentOfFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/app")));
    const QString file = root + QStringLiteral("/src/app/Main.cpp");
    {
        QFile created(file);
        QVERIFY(created.open(QIODevice::WriteOnly));
    }

    FileTreeModel model;
    model.setRootPath(root);
    QCOMPARE(model.parentPathOf(file), root + QStringLiteral("/src/app"));
    QCOMPARE(model.parentPathOf(root + QStringLiteral("/src/app")),
             root + QStringLiteral("/src/app"));
    // Пусто — корень проекта: диалогу без выбора есть куда положить имя.
    QCOMPARE(model.parentPathOf(QString()), root);
}

// Удаление умеет вернуть: файл уходит в корзину, а не стирается.
void TestFileTree::removedItemComesBackFromTrash()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    const QString path = root + QStringLiteral("/doomed.txt");
    {
        QFile created(path);
        QVERIFY(created.open(QIODevice::WriteOnly));
        created.write("text");
    }

    FileTreeModel model;
    model.setRootPath(root);
    const QModelIndex index = model.indexForPath(path);
    QVERIFY(index.isValid());

    QVERIFY(model.removeItem(index));
    QVERIFY(!QFileInfo::exists(path));
    QCOMPARE(model.undoPath(), path);
    QCOMPARE(model.undoKind(), QStringLiteral("remove"));

    // Откат возвращает файл на место, и второго отката уже нет.
    QVERIFY(model.undoLast());
    QVERIFY(QFileInfo::exists(path));
    QVERIFY(model.undoPath().isEmpty());
    QVERIFY(model.undoKind().isEmpty());
    QVERIFY(!model.undoLast());
}

// Пачка удаляется одним действием и возвращается тоже одним: «Вернуть»
// после мультивыбора не оставляет половину строк в корзине.
void TestFileTree::removedBatchComesBackFromTrash()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QStringList paths;
    for (const QString &name : {QStringLiteral("a.txt"), QStringLiteral("b.txt")}) {
        const QString path = root + QLatin1Char('/') + name;
        QFile created(path);
        QVERIFY(created.open(QIODevice::WriteOnly));
        paths.append(path);
    }

    FileTreeModel model;
    model.setRootPath(root);
    QCOMPARE(model.removePaths(paths), 2);
    QCOMPARE(model.undoCount(), 2);
    for (const QString &path : paths)
        QVERIFY(!QFileInfo::exists(path));

    QVERIFY(model.undoLast());
    for (const QString &path : paths)
        QVERIFY(QFileInfo::exists(path));
    QCOMPARE(model.undoCount(), 0);
}

// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestProjectIndex(int argc, char **argv)
{
    TestProjectIndex test;
    return QTest::qExec(&test, argc, argv);
}

int runTestFileTree(int argc, char **argv)
{
    TestFileTree test;
    return QTest::qExec(&test, argc, argv);
}

int runTestTreeState(int argc, char **argv)
{
    TestTreeState test;
    return QTest::qExec(&test, argc, argv);
}

int runTestGitStatus(int argc, char **argv)
{
    TestGitStatus test;
    return QTest::qExec(&test, argc, argv);
}

int runTestProjectReplace(int argc, char **argv)
{
    TestProjectReplace test;
    return QTest::qExec(&test, argc, argv);
}

int runTestProjectSearchModel(int argc, char **argv)
{
    TestProjectSearchModel test;
    return QTest::qExec(&test, argc, argv);
}

int runTestProjectPath(int argc, char **argv)
{
    TestProjectPath test;
    return QTest::qExec(&test, argc, argv);
}

int runTestIgnoreRules(int argc, char **argv)
{
    TestIgnoreRules test;
    return QTest::qExec(&test, argc, argv);
}

int runTestRevealInTree(int argc, char **argv)
{
    TestRevealInTree test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "ProjectTests.moc"
