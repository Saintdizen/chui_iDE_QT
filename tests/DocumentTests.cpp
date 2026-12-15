// Документы: чтение и запись файла, снимок сессии (hot exit), модель вкладок,
// форматирование выделения, правки сервера в буфер, настройки редактора и
// «вкладка против диска».

#include "TestCommon.h"
#include "TestSupport.h"

using namespace test_support;

// Открытие и запись файла: байты, которых пользователь не менял (BOM, CRLF),
// должны пережить Ctrl+S, а не-текст — не открываться вовсе.
class TestDocumentIO : public QObject
{
    Q_OBJECT

private slots:
    void keepsBomAndCrlf();
    void reloadOnlyWhenChanged();
    void refusesBinary();
    void refusesHugeFile();
    // Уборка перед записью: хвостовые пробелы и перевод строки в конце файла.
    void cleanupBeforeSaveFollowsSettings();
    // Вид записи из статусбара: CRLF и BOM меняют только то, как файл ляжет
    // на диск, а вкладку делают изменённой.
    void switchesEolAndBom();
    // Подсветка (в том числе токены дерева разбора) не делает вкладку
    // изменённой: иначе каждый открытый .h показывал бы точку и попадал в снимок
    // сессии как несохранённый.
    void highlightDoesNotDirtyDocument();
};

void TestDocumentIO::keepsBomAndCrlf()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original("\xEF\xBB\xBFint a;\r\nint b;\r\n");
    const QString path = writeFile(dir, QStringLiteral("a.cpp"), original);
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QString error;
    QVERIFY2(document.load(path, &error), qPrintable(error));
    // В буфере — обычный перевод строки и без BOM.
    QCOMPARE(document.contents(), QStringLiteral("int a;\nint b;\n"));

    QVERIFY2(document.save(&error), qPrintable(error));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
}

void TestDocumentIO::reloadOnlyWhenChanged()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n"));
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QVERIFY(document.load(path));
    // Своё же сохранение и простое событие файла не должны перечитывать буфер.
    QCOMPARE(document.reloadIfChanged(), false);

    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("two\r\n")).isEmpty());
    QString error;
    QVERIFY2(document.reloadIfChanged(&error), qPrintable(error));
    QCOMPARE(document.contents(), QStringLiteral("two\n"));
    QVERIFY(!document.isModified());
    // Повторно перечитывать нечего.
    QCOMPARE(document.reloadIfChanged(), false);
}

void TestDocumentIO::refusesBinary()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("data.bin"), QByteArray("abc\0def", 7));
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QString error;
    QCOMPARE(document.load(path, &error), false);
    QVERIFY(error.contains(QStringLiteral("двоичн")));
}

void TestDocumentIO::refusesHugeFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeSparseFile(dir, QStringLiteral("huge.txt"), 16 * 1024 * 1024 + 1);
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QString error;
    QCOMPARE(document.load(path, &error), false);
    QVERIFY2(error.contains(QStringLiteral("потолк")), qPrintable(error));
}

void TestDocumentIO::cleanupBeforeSaveFollowsSettings()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Файл настроек — во временный каталог: уборку задаёт именно editor.ini.
    const QByteArray savedIni = qgetenv("CHUI_EDITOR_INI");
    qputenv("CHUI_EDITOR_INI", QFile::encodeName(dir.path() + QStringLiteral("/editor.ini")));

    EditorSettings settings;
    settings.trimTrailingWhitespace = true;
    settings.insertFinalNewline = true;
    QVERIFY(settings.save());

    const QString path =
        writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("int a;   \nint b;\t\nint c;"));
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QVERIFY(document.load(path));
    QVERIFY(document.save());
    // Буфер и диск — одно и то же: уборка не должна оставлять дифф на ровном месте.
    QCOMPARE(document.contents(), QStringLiteral("int a;\nint b;\nint c;\n"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int a;\nint b;\nint c;\n"));
    file.close();

    // Вся уборка — один шаг отмены: Ctrl+Z возвращает текст до сохранения.
    document.textDocument()->undo();
    QCOMPARE(document.contents(), QStringLiteral("int a;   \nint b;\t\nint c;"));

    // Настройки выключены — Ctrl+S пишет текст как есть (прежнее поведение).
    settings.trimTrailingWhitespace = false;
    settings.insertFinalNewline = false;
    QVERIFY(settings.save());
    QVERIFY(document.save());
    QFile again(path);
    QVERIFY(again.open(QIODevice::ReadOnly));
    QCOMPARE(again.readAll(), QByteArrayLiteral("int a;   \nint b;\t\nint c;"));
    again.close();

    qputenv("CHUI_EDITOR_INI", savedIni);
}

void TestDocumentIO::switchesEolAndBom()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("int a;\n"));
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QVERIFY(document.load(path));
    // Открыт LF без BOM — именно это покажет статусбар.
    QCOMPARE(document.hasCrlf(), false);
    QCOMPARE(document.hasBom(), false);
    QVERIFY(!document.isModified());

    // Переключение меняет только запись: в буфере те же переводы строк,
    // зато вкладка грязная — иначе Ctrl+S не переписал бы файл.
    QVERIFY(document.setCrlf(true));
    QCOMPARE(document.contents(), QStringLiteral("int a;\n"));
    QVERIFY(document.isModified());
    QVERIFY(document.textDocument()->isModified());
    // Повторно — менять нечего; статусбар скажет об этом прямо.
    QCOMPARE(document.setCrlf(true), false);

    QVERIFY(document.save());
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("int a;\r\n"));
    file.close();
    QVERIFY(!document.isModified());
    QVERIFY(document.hasCrlf());
    // Флаг пережил запись: перечитывать файл ради этого не пришлось.
    QCOMPARE(document.contents(), QStringLiteral("int a;\n"));

    // BOM — то же самое: буквы те же, байты другие.
    QVERIFY(document.setBom(true));
    QVERIFY(document.isModified());
    QVERIFY(document.save());
    QFile withBom(path);
    QVERIFY(withBom.open(QIODevice::ReadOnly));
    QCOMPARE(withBom.readAll(), QByteArray("\xEF\xBB\xBFint a;\r\n"));
    withBom.close();

    // И обратно в LF без BOM: тем же путём, без перечитывания файла.
    QVERIFY(document.setCrlf(false));
    QVERIFY(document.setBom(false));
    QVERIFY(document.save());
    QFile plain(path);
    QVERIFY(plain.open(QIODevice::ReadOnly));
    QCOMPARE(plain.readAll(), QByteArrayLiteral("int a;\n"));
}

void TestDocumentIO::highlightDoesNotDirtyDocument()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // .h — расширение с грамматикой: разбор идёт и ставит токены подсветки.
    const QString path = writeFile(dir, QStringLiteral("a.h"),
                                   QByteArrayLiteral("#include <QString>\nstruct A { int x; };\n"));
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QVERIFY(document.load(path));
    QVERIFY(!document.isModified());
    // Пауза разбора — 150 мс; после неё подсветка уже разложена по документу.
    QTest::qWait(400);
    QVERIFY2(!document.isModified(), "подсветка пометила вкладку изменённой");
    QVERIFY(!document.textDocument()->isModified());
}

// Снимок сессии (hot exit): какие вкладки были открыты, у каких остались
// несохранённые правки и как эти правки лягут на диск. Формат, потолки, запись
// файла и восстановление документа проверяются без окна и без контроллера.
class TestSessionSnapshot : public QObject
{
    Q_OBJECT

private slots:
    void keepsTabsAndUnsavedBuffers();
    void dropsBuffersThatDoNotFit();
    void refusesBrokenAndForeignSnapshots();
    void writesAndReadsFile();
    void restoresDocumentFromSnapshot();
};

void TestSessionSnapshot::keepsTabsAndUnsavedBuffers()
{
    // Текст в снимок попадает только там, где его больше нигде нет: у вкладки
    // без файла и у изменённой. Чистая восстанавливается чтением с диска.
    QCOMPARE(SessionSnapshot::needsText(QString(), false), true);
    QCOMPARE(SessionSnapshot::needsText(QStringLiteral("/tmp/a.cpp"), true), true);
    QCOMPARE(SessionSnapshot::needsText(QStringLiteral("/tmp/a.cpp"), false), false);

    SessionSnapshot::Session session;
    session.projectPath = QStringLiteral("/проект");
    SessionSnapshot::Entry clean;
    clean.path = QStringLiteral("/проект/a.cpp");
    clean.crlf = true;
    clean.line = 12;
    clean.column = 4;
    session.entries.append(clean);

    SessionSnapshot::Entry edited;
    edited.path = QStringLiteral("/проект/b.cpp");
    edited.text = QStringLiteral("int a;\nint b;  \n");
    edited.hasText = true;
    edited.modified = true;
    edited.bom = true;
    edited.crlf = true;
    edited.line = 3;
    session.entries.append(edited);

    SessionSnapshot::Entry untitled;
    untitled.displayName = QStringLiteral("Без имени 2");
    untitled.text = QStringLiteral("заметка");
    untitled.hasText = true;
    untitled.modified = true;
    session.entries.append(untitled);
    session.activeIndex = 1;

    SessionSnapshot::Session parsed;
    QString error;
    QVERIFY2(SessionSnapshot::fromJson(SessionSnapshot::toJson(session), &parsed, &error),
             qPrintable(error));
    QCOMPARE(parsed.projectPath, session.projectPath);
    QCOMPARE(parsed.activeIndex, 1);
    QCOMPARE(parsed.entries.size(), 3);
    QCOMPARE(parsed.droppedEntries, 0);
    // Чистая вкладка: текста нет, а вид записи и место каретки — есть.
    QCOMPARE(parsed.entries.at(0).hasText, false);
    QCOMPARE(parsed.entries.at(0).crlf, true);
    QCOMPARE(parsed.entries.at(0).bom, false);
    QCOMPARE(parsed.entries.at(0).line, 12);
    QCOMPARE(parsed.entries.at(0).column, 4);
    // Изменённая: текст целиком и все флаги — иначе восстановление потеряло бы
    // и правки, и вид записи.
    QCOMPARE(parsed.entries.at(1).text, edited.text);
    QCOMPARE(parsed.entries.at(1).modified, true);
    QCOMPARE(parsed.entries.at(1).bom, true);
    QCOMPARE(parsed.entries.at(1).crlf, true);
    QCOMPARE(parsed.entries.at(1).line, 3);
    // Вкладка без файла: имя и текст — всё, что у неё есть.
    QCOMPARE(parsed.entries.at(2).path, QString());
    QCOMPARE(parsed.entries.at(2).displayName, QStringLiteral("Без имени 2"));
    QCOMPARE(parsed.entries.at(2).text, QStringLiteral("заметка"));
}

void TestSessionSnapshot::dropsBuffersThatDoNotFit()
{
    SessionSnapshot::Session session;
    for (int i = 0; i < 4; ++i) {
        SessionSnapshot::Entry entry;
        entry.path = QStringLiteral("/проект/файл%1.cpp").arg(i);
        entry.text = QStringLiteral("0123456789");
        entry.hasText = true;
        entry.modified = true;
        session.entries.append(entry);
    }

    SessionLimits limits;
    limits.maxEntries = 3;     // четвёртая вкладка не влезает
    limits.maxTextBytes = 10;  // ровно один буфер
    limits.maxTotalBytes = 15; // второй уже не влезает
    SessionSnapshot::Session parsed;
    QVERIFY(SessionSnapshot::fromJson(SessionSnapshot::toJson(session, limits), &parsed));
    // Вкладка за потолком не теряется молча: число сказано отдельно.
    QCOMPARE(parsed.entries.size(), 3);
    QCOMPARE(parsed.droppedEntries, 1);
    // Первый буфер влез, остальные — нет: вкладка остаётся, текст помечен.
    QCOMPARE(parsed.entries.at(0).hasText, true);
    QCOMPARE(parsed.entries.at(0).text, QStringLiteral("0123456789"));
    QCOMPARE(parsed.entries.at(0).textDropped, false);
    QCOMPARE(parsed.entries.at(1).hasText, false);
    QCOMPARE(parsed.entries.at(1).textDropped, true);
    QCOMPARE(parsed.entries.at(2).textDropped, true);
}

void TestSessionSnapshot::refusesBrokenAndForeignSnapshots()
{
    SessionSnapshot::Session parsed;
    QString error;
    // Пусто и мусор — не снимок.
    QCOMPARE(SessionSnapshot::fromJson(QString(), &parsed, &error), false);
    QVERIFY(!error.isEmpty());
    error.clear();
    QCOMPARE(SessionSnapshot::fromJson(QStringLiteral("{не json"), &parsed, &error), false);
    QVERIFY(!error.isEmpty());
    // Снимок другой версии не разбирается: лучше не восстановить вкладки, чем
    // восстановить их неправильно.
    error.clear();
    QCOMPARE(SessionSnapshot::fromJson(QStringLiteral("{\"version\": 99, \"entries\": []}"),
                                       &parsed, &error),
             false);
    QVERIFY2(error.contains(QStringLiteral("версии")), qPrintable(error));

    // Строка без пути, имени и текста — не вкладка, а след испорченного файла.
    QVERIFY(SessionSnapshot::fromJson(
        QStringLiteral(
            "{\"version\": 1, \"active\": 7, \"entries\": [{}, {\"path\": \"/a.cpp\"}]}"),
        &parsed));
    QCOMPARE(parsed.entries.size(), 1);
    QCOMPARE(parsed.entries.at(0).path, QStringLiteral("/a.cpp"));
    // Активная вкладка за пределами списка: открываем первую, а не ничего.
    QCOMPARE(parsed.activeIndex, 0);
}

void TestSessionSnapshot::writesAndReadsFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray saved = qgetenv("CHUI_SESSION_JSON");
    qputenv("CHUI_SESSION_JSON", QFile::encodeName(dir.path() + QStringLiteral("/session.json")));

    // Снимка нет — это не ошибка: восстанавливать просто нечего.
    SessionSnapshot::Session session;
    QString error;
    QCOMPARE(SessionSnapshot::load(&session, &error), false);
    QVERIFY(error.isEmpty());

    session.projectPath = QStringLiteral("/проект");
    SessionSnapshot::Entry entry;
    entry.path = QStringLiteral("/tmp/a.cpp");
    entry.text = QStringLiteral("строка\n");
    entry.hasText = true;
    entry.modified = true;
    entry.crlf = true;
    session.entries.append(entry);
    session.activeIndex = 0;
    QVERIFY2(SessionSnapshot::save(session, &error), qPrintable(error));

    SessionSnapshot::Session read;
    QVERIFY2(SessionSnapshot::load(&read, &error), qPrintable(error));
    QCOMPARE(read.entries.size(), 1);
    QCOMPARE(read.entries.at(0).text, QStringLiteral("строка\n"));
    QCOMPARE(read.entries.at(0).crlf, true);
    QCOMPARE(read.activeIndex, 0);

    // Файл есть, но испорчен — это уже ошибка с причиной: приложение покажет её
    // и уберёт файл, иначе ошибка повторялась бы на каждом старте.
    QFile file(SessionSnapshot::filePath());
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write("{");
    file.close();
    error.clear();
    QCOMPARE(SessionSnapshot::load(&read, &error), false);
    QVERIFY2(!error.isEmpty(), "испорченный снимок должен объяснить себя");

    qputenv("CHUI_SESSION_JSON", saved);
}

void TestSessionSnapshot::restoresDocumentFromSnapshot()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // На диске — старое содержимое и LF: читать его восстановление не должно.
    const QString path = writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("старое\n"));
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    document.restoreFromSnapshot(path, QString(), QStringLiteral("новое\nвторое\n"), true, true,
                                 true);
    QCOMPARE(document.contents(), QStringLiteral("новое\nвторое\n"));
    // Вид записи — из снимка: без этих флагов Ctrl+S переписал бы файл в LF.
    QCOMPARE(document.hasBom(), true);
    QCOMPARE(document.hasCrlf(), true);
    QVERIFY(document.isModified());
    QVERIFY(document.textDocument()->isModified());
    QCOMPARE(document.fileName(), QStringLiteral("a.cpp"));

    QVERIFY(document.save());
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(),
             QByteArray("\xEF\xBB\xBF") + QStringLiteral("новое\r\nвторое\r\n").toUtf8());
    file.close();
    QVERIFY(!document.isModified());

    // Вкладка без файла: имя из снимка, путь пустой, «изменена» — как в снимке.
    CodeDocument untitled;
    untitled.restoreFromSnapshot(QString(), QStringLiteral("Без имени 4"), QStringLiteral("x"),
                                 false, false, true);
    QCOMPARE(untitled.filePath(), QString());
    QCOMPARE(untitled.fileName(), QStringLiteral("Без имени 4"));
    QCOMPARE(untitled.contents(), QStringLiteral("x"));
    QVERIFY(untitled.isModified());
}

// Порядок вкладок с клавиатуры: Ctrl+Tab идёт по истории активаций (MRU), а
// Ctrl+1..9 — по номеру в полосе. История живёт в модели вкладок, поэтому
// проверяется без окна и без контроллера.
class TestDocumentModel : public QObject
{
    Q_OBJECT

private slots:
    void mruCycleFollowsActivationOrder();
    void stripClickRestartsCycle();
    void closeDropsDocumentFromHistory();
    void moveRowKeepsActiveDocument();
    // Сводное число несохранённых вкладок: его видит отметка в проводнике.
    void modifiedCountFollowsFlags();
};

namespace {
// Три документа на стеке: модели нужны только адреса строк, а текст — чтобы
// у вкладок были имена.
struct TabDocs
{
    CodeDocument first;
    CodeDocument second;
    CodeDocument third;

    TabDocs()
    {
        first.setFileContent(QStringLiteral("/p/first.cpp"), QStringLiteral("// 1\n"));
        second.setFileContent(QStringLiteral("/p/second.cpp"), QStringLiteral("// 2\n"));
        third.setFileContent(QStringLiteral("/p/third.cpp"), QStringLiteral("// 3\n"));
    }
};
} // namespace

void TestDocumentModel::mruCycleFollowsActivationOrder()
{
    TabDocs docs;
    DocumentModel model;
    model.append(&docs.first);
    model.append(&docs.second);
    model.append(&docs.third);

    // Работали сначала в первой, потом во второй. По полосе сосед второй —
    // третья, а Ctrl+Tab должен вести туда, откуда пришли, — в первую.
    model.setActiveIndex(0);
    model.noteActivated(&docs.first);
    model.setActiveIndex(1);
    model.noteActivated(&docs.second);
    QCOMPARE(model.nextMruRow(1), 0);

    // Пришли в первую — обход продолжился, а не вернулся во вторую.
    model.setActiveIndex(0);
    model.noteActivated(&docs.first, true);
    QCOMPARE(model.nextMruRow(1), 2);

    // И назад: с третьей — в первую.
    model.setActiveIndex(2);
    model.noteActivated(&docs.third, true);
    QCOMPARE(model.nextMruRow(-1), 0);

    // Одна вкладка — переключать нечего.
    DocumentModel single;
    single.append(&docs.first);
    single.setActiveIndex(0);
    single.noteActivated(&docs.first);
    QCOMPARE(single.nextMruRow(1), -1);
}

void TestDocumentModel::stripClickRestartsCycle()
{
    TabDocs docs;
    DocumentModel model;
    model.append(&docs.first);
    model.append(&docs.second);
    model.append(&docs.third);

    model.setActiveIndex(2);
    model.noteActivated(&docs.third);
    model.setActiveIndex(0);
    model.noteActivated(&docs.first);
    QVERIFY(model.nextMruRow(1) >= 0);

    // Щелчок по вкладке: порядок обхода начат заново — следующий шаг снова
    // самый недавний, а не продолжение прежнего снимка.
    model.setActiveIndex(1);
    model.noteActivated(&docs.second);
    QCOMPARE(model.nextMruRow(1), 0);
}

void TestDocumentModel::closeDropsDocumentFromHistory()
{
    TabDocs docs;
    DocumentModel model;
    model.append(&docs.first);
    model.append(&docs.second);
    model.append(&docs.third);

    model.setActiveIndex(0);
    model.noteActivated(&docs.first);
    model.setActiveIndex(1);
    model.noteActivated(&docs.second);

    // Закрыли первую (историю обхода тоже): строка не должна указывать в неё.
    model.takeDocument(0);
    QCOMPARE(model.count(), 2);
    const int row = model.nextMruRow(1);
    QCOMPARE(row, 1);
    QVERIFY(model.documentAt(row) == &docs.third);
}

void TestDocumentModel::moveRowKeepsActiveDocument()
{
    TabDocs docs;
    DocumentModel model;
    model.append(&docs.first);
    model.append(&docs.second);
    model.append(&docs.third);
    // Активна вторая — при перетаскивании она должна остаться активной, а не
    // «передать» подсветку соседке, которая встала на её номер.
    model.setActiveIndex(1);

    QVERIFY(model.moveRow(1, 2));
    QVERIFY(model.documentAt(2) == &docs.second);
    QVERIFY(model.documentAt(1) == &docs.third);
    QCOMPARE(model.activeIndex(), 2);

    // Назад, в начало полосы.
    QVERIFY(model.moveRow(2, 0));
    QVERIFY(model.documentAt(0) == &docs.second);
    QCOMPARE(model.activeIndex(), 0);

    // Тот же номер и номера вне полосы — не перестановка.
    QVERIFY(!model.moveRow(0, 0));
    QVERIFY(!model.moveRow(-1, 0));
    QVERIFY(!model.moveRow(0, 3));
}

void TestDocumentModel::modifiedCountFollowsFlags()
{
    TabDocs docs;
    DocumentModel model;
    QSignalSpy spy(&model, &DocumentModel::modifiedCountChanged);
    QCOMPARE(model.modifiedCount(), 0);

    // Вкладка приходит уже правленной — снимок сессии или восстановленный буфер.
    docs.third.setModified(true);
    model.append(&docs.first);
    model.append(&docs.second);
    model.append(&docs.third);
    QCOMPARE(model.modifiedCount(), 1);

    docs.first.setModified(true);
    QCOMPARE(model.modifiedCount(), 2);

    // Сохранили одну — минус одна.
    docs.third.setModified(false);
    QCOMPARE(model.modifiedCount(), 1);

    // Сигнал — только на смену числа: лишний пересчёт не дёргает QML.
    const int before = spy.count();
    docs.first.setModified(true);
    model.moveRow(0, 2);
    QCOMPARE(model.modifiedCount(), 1);
    QCOMPARE(spy.count(), before);

    // Закрыли несохранённую вкладку (после перестановки она последняя —
    // закрываем по адресу, а не по старому номеру).
    QVERIFY(model.documentAt(2) == &docs.first);
    model.takeDocument(2);
    QCOMPARE(model.modifiedCount(), 0);

    docs.second.setModified(true);
    QCOMPARE(model.modifiedCount(), 1);
    // После закрытия всех вкладок отметка гаснет, а не висит.
    model.clear();
    QCOMPARE(model.modifiedCount(), 0);
}

// Вкладка против диска: построчный дифф (LineDiff) и модель окна
// (DiskDiffModel). Проверяется то, что иначе видно только глазами: номера
// строк обеих сторон, склейка участков и честные числа по всему файлу.
class TestDiskDiff : public QObject
{
    Q_OBJECT

private slots:
    void identicalTextHasNoRows();
    void oneHunkShowsBothSides();
    void closeChangesMergeAndDistantDoNot();
    void insertAndDeleteOnly();
    void deletionHeaderNamesDiskLines();
    void rowsAreCappedButCountsAreWhole();
    // Глубина рекурсии patience не растёт с размером файла.
    void deepRecursionIsCapped();
    void modelStatesSpeakForThemselves();
    void crlfAndBomReadLikeBuffer();
    void revertBringsBackDiskText();
    void sheetShowsRowsAndAsksToRevert();
};

void TestDiskDiff::identicalTextHasNoRows()
{
    const LineDiff::Result same =
        LineDiff::compare(QStringLiteral("a\nb\n"), QStringLiteral("a\nb\n"));
    QVERIFY(same.identical);
    // Совпадение — это ответ, а не пустой список без объяснения.
    QCOMPARE(int(same.rows.size()), 0);
    QCOMPARE(same.added, 0);
    QCOMPARE(same.removed, 0);
    QCOMPARE(same.hunks, 0);
}

void TestDiskDiff::oneHunkShowsBothSides()
{
    // Изменена одна строка в середине: участок — правка плюс три строки вокруг.
    const QString disk = QStringLiteral("a\nb\nc\nd\ne\nf\ng\nh\ni\n");
    const QString buffer = QStringLiteral("a\nb\nc\nd\nE\nf\ng\nh\ni\n");
    const LineDiff::Result result = LineDiff::compare(disk, buffer);

    QVERIFY(!result.identical);
    QCOMPARE(result.added, 1);
    QCOMPARE(result.removed, 1);
    QCOMPARE(result.hunks, 1);

    // Заголовок — по вкладке: читают её.
    QCOMPARE(result.rows.first().kind, LineDiff::Kind::Hunk);
    QCOMPARE(result.rows.first().text, QStringLiteral("@@ во вкладке 2–8"));
    // 1 заголовок + контекст со 2-й по 4-ю + правка + контекст с 6-й по 8-ю.
    QCOMPARE(int(result.rows.size()), 9);

    // Первая строка участка — контекст: номера обеих сторон идут вместе.
    QCOMPARE(result.rows.at(1).kind, LineDiff::Kind::Context);
    QCOMPARE(result.rows.at(1).text, QStringLiteral("b"));
    QCOMPARE(result.rows.at(1).oldLine, 2);
    QCOMPARE(result.rows.at(1).newLine, 2);

    // Удалённая строка есть только на диске, добавленная — только во вкладке.
    int removedRow = -1;
    int addedRow = -1;
    for (int i = 0; i < int(result.rows.size()); ++i) {
        if (result.rows.at(i).kind == LineDiff::Kind::Removed)
            removedRow = i;
        if (result.rows.at(i).kind == LineDiff::Kind::Added)
            addedRow = i;
    }
    QVERIFY(removedRow >= 0 && addedRow >= 0);
    QCOMPARE(result.rows.at(removedRow).text, QStringLiteral("e"));
    QCOMPARE(result.rows.at(removedRow).oldLine, 5);
    QCOMPARE(result.rows.at(removedRow).newLine, 0);
    QCOMPARE(result.rows.at(addedRow).text, QStringLiteral("E"));
    QCOMPARE(result.rows.at(addedRow).oldLine, 0);
    QCOMPARE(result.rows.at(addedRow).newLine, 5);
}

void TestDiskDiff::closeChangesMergeAndDistantDoNot()
{
    // Две правки через пять строк — один участок: контексты по три строки
    // смыкаются, а два заголовка подряд с парой строк между ними читать нечего.
    const LineDiff::Result merged = LineDiff::compare(QStringLiteral("a\nb\nc\nd\ne\nf\ng\n"),
                                                      QStringLiteral("A\nb\nc\nd\ne\nf\nG\n"));
    QCOMPARE(merged.hunks, 1);
    QCOMPARE(merged.added, 2);
    QCOMPARE(merged.removed, 2);

    // Те же две правки через десять строк — два участка.
    const LineDiff::Result far =
        LineDiff::compare(QStringLiteral("1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n13\n14\n"),
                          QStringLiteral("one\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n13\nlast\n"));
    QCOMPARE(far.hunks, 2);
}

void TestDiskDiff::insertAndDeleteOnly()
{
    // Добавили строку: перевод строки в конце файла — не отдельная правка.
    const LineDiff::Result added =
        LineDiff::compare(QStringLiteral("a\nb\n"), QStringLiteral("a\nb\nc\n"));
    QCOMPARE(added.removed, 0);
    QCOMPARE(added.added, 1);

    // Удалили строку: она есть только на диске.
    const LineDiff::Result removed =
        LineDiff::compare(QStringLiteral("a\nb\nc\n"), QStringLiteral("a\nc\n"));
    QCOMPARE(removed.removed, 1);
    QCOMPARE(removed.added, 0);
    bool seesDiskLine = false;
    for (const LineDiff::Row &row : removed.rows) {
        if (row.kind != LineDiff::Kind::Removed)
            continue;
        QCOMPARE(row.text, QStringLiteral("b"));
        QCOMPARE(row.oldLine, 2);
        seesDiskLine = true;
    }
    QVERIFY(seesDiskLine);
}

void TestDiskDiff::deletionHeaderNamesDiskLines()
{
    // Без контекста во вкладке строк нет вовсе: заголовок говорит, что номер —
    // с диска, иначе «во вкладке 0» выглядело бы ошибкой.
    const LineDiff::Result result =
        LineDiff::compare(QStringLiteral("a\nb\nc\n"), QStringLiteral("a\nc\n"), 0);
    QCOMPARE(result.hunks, 1);
    QCOMPARE(result.rows.first().kind, LineDiff::Kind::Hunk);
    QCOMPARE(result.rows.first().text, QStringLiteral("@@ на диске 2 (строки удалены)"));
}

void TestDiskDiff::rowsAreCappedButCountsAreWhole()
{
    // Файл, где разошлась каждая строка: строк в окне — потолок, а числа
    // добавленных и удалённых — по всему файлу, а не по видимой части.
    QStringList disk;
    QStringList buffer;
    for (int i = 0; i < 2000; ++i) {
        disk.append(QStringLiteral("old line %1").arg(i));
        buffer.append(QStringLiteral("new line %1").arg(i));
    }
    const LineDiff::Result result =
        LineDiff::compare(disk.join(QLatin1Char('\n')), buffer.join(QLatin1Char('\n')));
    QCOMPARE(result.added, 2000);
    QCOMPARE(result.removed, 2000);
    QCOMPARE(int(result.rows.size()), LineDiff::kMaxRows + 1);
    QCOMPARE(result.rows.last().kind, LineDiff::Kind::Note);
    QVERIFY(result.rows.last().text.contains(QStringLiteral("ещё")));
}

// Глубина рекурсии patience не должна зависеть от размера файла: при одном
// якоре она уходит в остаток почти того же размера, и на перемешанном файле
// кадров набирается ~N/2 — 100 тыс. строк давали переполнение стека, а не
// медленный дифф. Сверху — потолок, глубже участок считается изменённым
// целиком: дифф грубее, но живой.
void TestDiskDiff::deepRecursionIsCapped()
{
    const int count = 30000;
    QStringList disk;
    disk.reserve(count);
    for (int i = 0; i < count; ++i)
        disk.append(QStringLiteral("line %1").arg(i));
    // Ровно обратный порядок: пары совпавших строк идут «навстречу», самая
    // длинная возрастающая подпоследовательность из них — одна строка, и она
    // отрезает от участка ещё одну. Без потолка это N кадров рекурсии и N
    // проходов по участку — то есть падение по стеку и минуты счёта.
    QStringList buffer;
    buffer.reserve(count);
    for (int i = count - 1; i >= 0; --i)
        buffer.append(disk.at(i));

    const LineDiff::Result result =
        LineDiff::compare(disk.join(QLatin1Char('\n')), buffer.join(QLatin1Char('\n')));

    // Глубже потолка участок считается изменённым целиком: совпавших строк
    // немного, но числа честные — по всему файлу, а не по видимой части.
    QCOMPARE(result.added, result.removed);
    QVERIFY(result.added >= count - 500);
    QVERIFY(!result.identical);
    QVERIFY(!result.rows.isEmpty());
}

void TestDiskDiff::modelStatesSpeakForThemselves()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("code.cpp"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("int a = 1;\nint b = 2;\n");
    file.close();

    DiskDiffModel model;
    // Ничего не сравнивали — об этом сказано словами.
    QCOMPARE(model.state(), DiskDiffModel::Empty);
    QVERIFY(model.note().contains(QStringLiteral("активной вкладки")));

    // Вкладка без файла: на диске его нет по определению.
    model.compare(QString(), QStringLiteral("text"));
    QCOMPARE(model.state(), DiskDiffModel::Untitled);
    QCOMPARE(model.count(), 0);
    QCOMPARE(model.canRevert(), false);
    QVERIFY(model.note().contains(QStringLiteral("без файла")));

    // Путь есть, файла нет: вкладку не сохраняли или файл удалили.
    model.compare(dir.filePath(QStringLiteral("gone.cpp")), QStringLiteral("text"));
    QCOMPARE(model.state(), DiskDiffModel::Missing);
    QCOMPARE(model.canRevert(), false);
    QVERIFY(model.note().contains(QStringLiteral("на диске нет")));

    // Текст совпал: правки нет, возвращать нечего.
    model.compare(path, QStringLiteral("int a = 1;\nint b = 2;\n"));
    QCOMPARE(model.state(), DiskDiffModel::Same);
    QCOMPARE(model.count(), 0);
    QCOMPARE(model.canRevert(), false);

    // Разошлись — есть строки, числа и что возвращать.
    model.compare(path, QStringLiteral("int a = 1;\nint b = 3;\n"));
    QCOMPARE(model.state(), DiskDiffModel::Differs);
    QVERIFY(model.count() > 0);
    QCOMPARE(model.added(), 1);
    QCOMPARE(model.removed(), 1);
    QCOMPARE(model.canRevert(), true);
    QCOMPARE(model.rowAt(0).value(QStringLiteral("kind")).toString(), QStringLiteral("hunk"));
    QCOMPARE(model.rowAt(900).isEmpty(), true);

    // Роли отдают те же поля, что rowAt: делегат читает те же данные.
    QCOMPARE(model.index(0).data(DiskDiffModel::TextRole).toString(),
             model.rowAt(0).value(QStringLiteral("text")).toString());

    model.clear();
    QCOMPARE(model.state(), DiskDiffModel::Empty);
}

void TestDiskDiff::crlfAndBomReadLikeBuffer()
{
    // Файл на диске с BOM и CRLF, буфер — обычный текст: сравнивать надо
    // нормализованное, иначе одинаковый файл выглядел бы разным целиком.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("crlf.txt"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("\xEF\xBB\xBF"
               "one\r\ntwo\r\n");
    file.close();

    QString text;
    bool bom = false;
    bool crlf = false;
    QString error;
    QVERIFY2(CodeDocument::readDiskText(path, &text, &bom, &crlf, &error), qUtf8Printable(error));
    QCOMPARE(text, QStringLiteral("one\ntwo\n"));
    QCOMPARE(bom, true);
    QCOMPARE(crlf, true);

    // И само окно это видит: текст буфера совпадает с диском после нормализации.
    DiskDiffModel model;
    model.compare(path, QStringLiteral("one\ntwo\n"));
    QCOMPARE(model.state(), DiskDiffModel::Same);
}

void TestDiskDiff::revertBringsBackDiskText()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("doc.txt"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("one\ntwo\n");
    file.close();

    CodeDocument document;
    QString error;
    QVERIFY2(document.load(path, &error), qUtf8Printable(error));

    // Правка в буфере, как из редактора: документ становится изменённым.
    QTextCursor cursor(document.textDocument());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(QStringLiteral("three"));
    QVERIFY(document.isModified());

    DiskDiffModel model;
    model.compare(document.filePath(), document.contents());
    QCOMPARE(model.state(), DiskDiffModel::Differs);
    QVERIFY(model.canRevert());

    // Возврат к диску — тот же load, что у контроллера (revertToDisk).
    QVERIFY2(document.load(path, &error), qUtf8Printable(error));
    QCOMPARE(document.isModified(), false);
    model.compare(document.filePath(), document.contents());
    QCOMPARE(model.state(), DiskDiffModel::Same);
    QCOMPARE(model.count(), 0);
}

void TestDiskDiff::sheetShowsRowsAndAsksToRevert()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("code.cpp"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("one\ntwo\nthree\n");
    file.close();

    DiskDiffModel model;
    model.compare(path, QStringLiteral("one\nTWO\nthree\n"));
    // Заголовок участка, контекст по краям и сама правка («-» и «+»).
    QCOMPARE(model.count(), 6);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 900; height: 600\n"
                                        "    visible: true\n"
                                        "    DiskDiffSheet { id: sheet }\n"
                                        "    property alias sheetAlias: sheet\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> window(component.create());
    QVERIFY2(window, qUtf8Printable(component.errorString()));

    QObject *sheet = window->property("sheetAlias").value<QObject *>();
    QVERIFY(sheet);
    sheet->setProperty("model", QVariant::fromValue(static_cast<QObject *>(&model)));

    // Путь и заметка — данные модели, а не текст в разметке.
    QCOMPARE(sheet->property("hasDiff").toBool(), true);
    auto *pathLabel = sheet->findChild<QObject *>(QStringLiteral("diskDiffPath"));
    QVERIFY2(pathLabel, "в окне нет строки пути");
    QCOMPARE(pathLabel->property("text").toString(), path);
    auto *noteLabel = sheet->findChild<QObject *>(QStringLiteral("diskDiffNote"));
    QVERIFY2(noteLabel, "в окне нет подписи состояния");
    QCOMPARE(noteLabel->property("text").toString(), model.note());

    // Кнопка возврата — только когда есть что возвращать.
    auto *revert = sheet->findChild<QObject *>(QStringLiteral("diskDiffRevert"));
    QVERIFY2(revert, "в окне нет кнопки возврата");
    QCOMPARE(revert->property("enabled").toBool(), true);

    QSignalSpy requested(sheet, SIGNAL(revertRequested()));
    QVERIFY(requested.isValid());
    // Кнопка жмётся сигналом clicked — так же, как мышью; сам возврат делает
    // Main.qml (у модели нет ни вкладок, ни редактора).
    QMetaObject::invokeMethod(revert, "clicked");
    QCOMPARE(requested.count(), 1);

    // Совпало — кнопка гаснет, а список пуст и объясняет почему.
    model.compare(path, QStringLiteral("one\ntwo\nthree\n"));
    QCOMPARE(revert->property("enabled").toBool(), false);
    QCOMPARE(sheet->property("hasDiff").toBool(), false);
    auto *empty = sheet->findChild<QObject *>(QStringLiteral("diskDiffEmpty"));
    QVERIFY2(empty, "в окне нет подписи пустого списка");
    QCOMPARE(empty->property("text").toString(), model.note());
}

// Правка агента прямо в редакторе: участки против снимка FileHistory,
// приёмка по кускам и «было/стало» (EditReviewModel). Проверяется то, что
// иначе видно только глазами: номера строк участков, откат одного куска и
// память о принятом.
class TestEditReview : public QObject
{
    Q_OBJECT

private slots:
    void hunksAgainstSnapshot();
    void acceptDropsMarksAndStepsOn();
    void revertOneHunkLeavesOthers();
    void revertPureDeletionPutsLinesBack();
    void revertAllReturnsWholeBuffer();
    void beforeAfterSpeaksBothSides();
    void reloadFromDiskRebuildsHunks();
    void closingClearsEverything();
};

namespace {

// Документ на диске и в буфере: путь, текст и загруженный CodeDocument.
struct ReviewFixture
{
    QTemporaryDir dir;
    QString path;
    CodeDocument document;
};

bool makeFixture(ReviewFixture &fixture, const QByteArray &text)
{
    if (!fixture.dir.isValid())
        return false;
    fixture.path = writeFile(fixture.dir, QStringLiteral("a.cpp"), text);
    if (fixture.path.isEmpty())
        return false;
    if (!fixture.document.load(fixture.path, nullptr))
        return false;
    // Документ после загрузки чист — так же, как сразу после правки агента
    // (вкладка перечитала файл сама).
    return true;
}

} // namespace

void TestEditReview::hunksAgainstSnapshot()
{
    ReviewFixture fixture;
    // Агент заменил «two» на «TWO» и убрал «four» — два участка.
    QVERIFY(makeFixture(fixture, QByteArrayLiteral("one\nTWO\nthree\n")));

    EditReviewModel model;
    model.openFor(&fixture.document, QStringLiteral("a.cpp"),
                  QStringLiteral("one\ntwo\nthree\nfour\n"));
    QVERIFY(model.active());
    QCOMPARE(model.hunkCount(), 2);
    QCOMPARE(model.pendingCount(), 2);
    QCOMPARE(model.currentIndex(), 0);
    QCOMPARE(model.currentLine(), 2);
    QCOMPARE(model.document(), &fixture.document);

    // Первый участок — замена второй строки: старые и новые строки видны.
    const QVariantMap first = model.current();
    QCOMPARE(first.value(QStringLiteral("oldFirst")).toInt(), 2);
    QCOMPARE(first.value(QStringLiteral("newFirst")).toInt(), 2);
    QCOMPARE(first.value(QStringLiteral("oldText")).toString(), QStringLiteral("two"));
    QCOMPARE(first.value(QStringLiteral("newText")).toString(), QStringLiteral("TWO"));

    // Метки для редактора: строка 2 зелёная, место удаления — строка 4 красная.
    const QVariantList marks = model.marks();
    QCOMPARE(int(marks.size()), 2);
    const QVariantMap mark0 = marks.at(0).toMap();
    QCOMPARE(mark0.value(QStringLiteral("firstLine")).toInt(), 2);
    QCOMPARE(mark0.value(QStringLiteral("lastLine")).toInt(), 2);
    QCOMPARE(mark0.value(QStringLiteral("kind")).toString(), QStringLiteral("added"));
    const QVariantMap mark1 = marks.at(1).toMap();
    QCOMPARE(mark1.value(QStringLiteral("firstLine")).toInt(), 4);
    QCOMPARE(mark1.value(QStringLiteral("kind")).toString(), QStringLiteral("removed"));
}

void TestEditReview::acceptDropsMarksAndStepsOn()
{
    ReviewFixture fixture;
    QVERIFY(makeFixture(fixture, QByteArrayLiteral("one\nTWO\nthree\n")));

    EditReviewModel model;
    model.openFor(&fixture.document, QStringLiteral("a.cpp"),
                  QStringLiteral("one\ntwo\nthree\nfour\n"));
    QVERIFY(model.accept(0).isEmpty());
    // Принятый участок остаётся в списке, но решать по нему больше нечего,
    // и подсветка его гаснет.
    QCOMPARE(model.hunkCount(), 2);
    QCOMPARE(model.pendingCount(), 1);
    QCOMPARE(model.currentIndex(), 1);
    QCOMPARE(int(model.marks().size()), 1);
    QCOMPARE(model.current().value(QStringLiteral("state")).toString(), QStringLiteral("pending"));
    // Буфер после «оставить» не трогается: в файле уже то, что записал агент.
    QCOMPARE(fixture.document.contents(), QStringLiteral("one\nTWO\nthree\n"));
}

void TestEditReview::revertOneHunkLeavesOthers()
{
    ReviewFixture fixture;
    QVERIFY(makeFixture(fixture, QByteArrayLiteral("one\nTWO\nthree\n")));

    EditReviewModel model;
    model.openFor(&fixture.document, QStringLiteral("a.cpp"),
                  QStringLiteral("one\ntwo\nthree\nfour\n"));
    QVERIFY(model.revert(0).isEmpty());
    // Первый кусок вернулся, второй остался — и это уже правка буфера.
    QCOMPARE(fixture.document.contents(), QStringLiteral("one\ntwo\nthree\n"));
    QVERIFY(fixture.document.isModified());
    QCOMPARE(model.hunkCount(), 1);
    QCOMPARE(model.currentIndex(), 0);
}

void TestEditReview::revertPureDeletionPutsLinesBack()
{
    ReviewFixture fixture;
    QVERIFY(makeFixture(fixture, QByteArrayLiteral("one\nTWO\nthree\n")));

    EditReviewModel model;
    model.openFor(&fixture.document, QStringLiteral("a.cpp"),
                  QStringLiteral("one\ntwo\nthree\nfour\n"));
    // Второй участок — чистого удаления: новых строк нет, возвращаем на место.
    QVERIFY(model.revert(1).isEmpty());
    QCOMPARE(fixture.document.contents(), QStringLiteral("one\nTWO\nthree\nfour\n"));
    QCOMPARE(model.hunkCount(), 1);
}

void TestEditReview::revertAllReturnsWholeBuffer()
{
    ReviewFixture fixture;
    QVERIFY(makeFixture(fixture, QByteArrayLiteral("one\nTWO\nthree\n")));

    EditReviewModel model;
    model.openFor(&fixture.document, QStringLiteral("a.cpp"),
                  QStringLiteral("one\ntwo\nthree\nfour\n"));
    QVERIFY(model.revertAll().contains(QStringLiteral("вернул")));
    QCOMPARE(fixture.document.contents(), QStringLiteral("one\ntwo\nthree\nfour\n"));
    QVERIFY(!model.active());
    QCOMPARE(int(model.marks().size()), 0);
}

void TestEditReview::beforeAfterSpeaksBothSides()
{
    ReviewFixture fixture;
    QVERIFY(makeFixture(fixture, QByteArrayLiteral("one\nTWO\nthree\n")));

    EditReviewModel model;
    model.openFor(&fixture.document, QStringLiteral("a.cpp"),
                  QStringLiteral("one\ntwo\nthree\nfour\n"));
    QVERIFY(!model.showBefore());
    QVERIFY(model.toggleBefore());
    QVERIFY(model.showBefore());
    model.setShowBefore(false);
    QVERIFY(!model.showBefore());
    // Обе стороны участка есть у модели — плашка не лезет в снимок сама.
    const QVariantMap hunk = model.current();
    QCOMPARE(hunk.value(QStringLiteral("oldText")).toString(), QStringLiteral("two"));
    QCOMPARE(hunk.value(QStringLiteral("newText")).toString(), QStringLiteral("TWO"));
    // Переход по участкам: второй — удаление, у него нового текста нет.
    QVERIFY(model.next());
    QCOMPARE(model.currentIndex(), 1);
    QCOMPARE(model.current().value(QStringLiteral("newText")).toString(), QString());
    QCOMPARE(model.current().value(QStringLiteral("oldText")).toString(), QStringLiteral("four"));
    QVERIFY(model.prev());
    QCOMPARE(model.currentIndex(), 0);
}

// Правка агента ложится на диск мимо буфера: вкладка узнаёт о ней не правкой
// (contentsEdited), а перечитыванием с диска (contentsReloaded). Обзор,
// открытый до этого перечитывания, обязан пересчитаться — иначе плашка не
// появится вовсе (найдено живым взглядом: драйвер правит файл через
// edit_file, вкладка перечитывает его следом, а участков нет).
void TestEditReview::reloadFromDiskRebuildsHunks()
{
    ReviewFixture fixture;
    QVERIFY(makeFixture(fixture, QByteArrayLiteral("one\ntwo\nthree\n")));

    // Файл уже нов, а в документе ещё старое: обзору пока нечего показать.
    EditReviewModel model;
    model.openFor(&fixture.document, QStringLiteral("a.cpp"), QStringLiteral("one\ntwo\nthree\n"));
    QVERIFY(!model.active());

    // Вкладка перечитала файл: тот же текст, что записал агент.
    QVERIFY(!writeFile(fixture.dir, QStringLiteral("a.cpp"), QByteArrayLiteral("one\nTWO\nthree\n"))
                 .isEmpty());
    QVERIFY(fixture.document.reloadIfChanged(nullptr));
    // Пересчёт — по паузе после правки буфера (250 мс).
    QTRY_VERIFY_WITH_TIMEOUT(model.active(), 2000);
    QCOMPARE(model.hunkCount(), 1);
    QCOMPARE(model.current().value(QStringLiteral("oldText")).toString(), QStringLiteral("two"));
    QCOMPARE(model.current().value(QStringLiteral("newText")).toString(), QStringLiteral("TWO"));
}

void TestEditReview::closingClearsEverything()
{
    ReviewFixture fixture;
    QVERIFY(makeFixture(fixture, QByteArrayLiteral("one\nTWO\nthree\n")));

    EditReviewModel model;
    model.openFor(&fixture.document, QStringLiteral("a.cpp"),
                  QStringLiteral("one\ntwo\nthree\nfour\n"));
    QVERIFY(model.active());
    model.close();
    QVERIFY(!model.active());
    QCOMPARE(model.hunkCount(), 0);
    QCOMPARE(int(model.marks().size()), 0);
    QVERIFY(model.path().isEmpty());
    // Закрытый обзор больше не смотрит в документ.
    QCOMPARE(model.document(), nullptr);
}

// Буфер правок (MultiBuffer): совпадения поиска и «Проблем» — куски файлов в
// одной вкладке. Проверяется то, что иначе видно только глазами: какие строки
// попали в участок, что запись ложится в нужные файлы и строки, и что
// испорченный буфер или изменившийся диск не затираются.
class TestMultiBuffer : public QObject
{
    Q_OBJECT

private slots:
    void collectsExcerptsAroundHits();
    void mergesNearbyHitsIntoOneExcerpt();
    void savesEditsToFiles();
    void addsLinesAndKeepsLaterExcerptInPlace();
    void refusesEditedHeaders();
    void refusesStaleDisk();
    void cleanBufferWritesNothing();
    void emptyHitsLeaveBufferInactive();
    void keepsBomAndCrlf();
};

void TestMultiBuffer::collectsExcerptsAroundHits()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString a = writeFile(dir, QStringLiteral("a.cpp"),
                                QByteArrayLiteral("l1\nl2\nl3\nl4\nl5\nl6\nl7\nl8\nl9\n"));
    const QString b = writeFile(dir, QStringLiteral("b.cpp"), QByteArrayLiteral("x1\nx2\nx3\n"));
    QVERIFY(!a.isEmpty() && !b.isEmpty());

    MultiBufferModel model;
    model.open(dir.path(), QStringLiteral("Поиск"), {{a, 4}, {b, 2}});
    QVERIFY(model.active());
    QCOMPARE(model.excerptCount(), 2);
    const QString text = model.document()->contents();
    // Окно вокруг четвёртой строки — строки 2..6: с заголовком и без строк,
    // которые в окно не влезли.
    QVERIFY(text.contains(QStringLiteral("── a.cpp:2 ──\nl2\nl3\nl4\nl5\nl6\n")));
    QVERIFY(!text.contains(QStringLiteral("l1")));
    QVERIFY(!text.contains(QStringLiteral("l7")));
    QVERIFY(text.contains(QStringLiteral("── b.cpp:1 ──\nx1\nx2\nx3\n")));
    // Пояснение — первой строкой буфера, чтобы человек видел, что заголовки
    // трогать нельзя, ещё до первой правки.
    QVERIFY(text.startsWith(QStringLiteral("# Буфер правок")));
}

void TestMultiBuffer::mergesNearbyHitsIntoOneExcerpt()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString a = writeFile(dir, QStringLiteral("a.cpp"),
                                QByteArrayLiteral("l1\nl2\nl3\nl4\nl5\nl6\nl7\nl8\nl9\nl10\n"));
    QVERIFY(!a.isEmpty());

    MultiBufferModel model;
    model.open(dir.path(), QStringLiteral("Поиск"), {{a, 3}, {a, 5}});
    // Окна [1..5] и [3..7] пересекаются — один участок, а не два заголовка на
    // один кусок файла.
    QCOMPARE(model.excerptCount(), 1);
    QVERIFY(model.document()->contents().contains(QStringLiteral("── a.cpp:1 ──\nl1\n")));
}

void TestMultiBuffer::savesEditsToFiles()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString a =
        writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("one\ntwo\nthree\nfour\nfive\n"));
    QVERIFY(!a.isEmpty());

    MultiBufferModel model;
    model.open(dir.path(), QStringLiteral("Поиск"), {{a, 2}});
    QVERIFY(model.active());
    QString text = model.document()->contents();
    QVERIFY(text.contains(QStringLiteral("two")));
    text.replace(QStringLiteral("two"), QStringLiteral("TWO"));
    model.document()->setContents(text);

    QStringList written;
    const QString error = model.save(&written);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(written, QStringList{a});
    // Изменилась только вторая строка: остальные и перевод в конце на месте.
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("one\nTWO\nthree\nfour\nfive\n"));
    file.close();
    // После записи вкладка чистая, и второй Ctrl+S писать нечего.
    QVERIFY(!model.document()->isModified());
    const QString again = model.save(&written);
    QVERIFY(again.isEmpty());
    QVERIFY(written.isEmpty());
}

void TestMultiBuffer::addsLinesAndKeepsLaterExcerptInPlace()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QByteArray content;
    for (int i = 1; i <= 20; ++i)
        content += QByteArrayLiteral("r") + QByteArray::number(i) + '\n';
    const QString a = writeFile(dir, QStringLiteral("a.cpp"), content);
    QVERIFY(!a.isEmpty());

    MultiBufferModel model;
    model.open(dir.path(), QStringLiteral("Поиск"), {{a, 2}, {a, 18}});
    QCOMPARE(model.excerptCount(), 2);

    QString text = model.document()->contents();
    // В первый участок добавили строку, во втором заменили строку: второй
    // участок уехал вниз, но правка всё равно должна лечь на r18.
    text.replace(QStringLiteral("\nr1\n"), QStringLiteral("\nr1\nr1b\n"));
    text.replace(QStringLiteral("r18"), QStringLiteral("R18"));
    model.document()->setContents(text);

    QStringList written;
    const QString error = model.save(&written);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(written, QStringList{a});

    QByteArray expected;
    for (int i = 1; i <= 20; ++i) {
        if (i == 2)
            expected += QByteArrayLiteral("r1b\n");
        if (i == 18)
            expected += QByteArrayLiteral("R18\n");
        else
            expected += QByteArrayLiteral("r") + QByteArray::number(i) + '\n';
    }
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), expected);
    // Участки после записи помнят новый текст: ещё одна правка ложится
    // поверх уже записанного, а не поверх старого.
    QCOMPARE(model.excerptCount(), 2);
}

void TestMultiBuffer::refusesEditedHeaders()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString a =
        writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("one\ntwo\nthree\nfour\n"));
    QVERIFY(!a.isEmpty());

    MultiBufferModel model;
    model.open(dir.path(), QStringLiteral("Поиск"), {{a, 2}});
    QString text = model.document()->contents();
    text.replace(QStringLiteral("── a.cpp:1 ──\n"), QString());
    text.replace(QStringLiteral("two"), QStringLiteral("TWO"));
    model.document()->setContents(text);

    QStringList written;
    const QString error = model.save(&written);
    QVERIFY(error.contains(QStringLiteral("заголов")));
    QVERIFY(written.isEmpty());
    // Не записано ничего: файл остался прежним.
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("one\ntwo\nthree\nfour\n"));
}

void TestMultiBuffer::refusesStaleDisk()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString a =
        writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("one\ntwo\nthree\nfour\n"));
    QVERIFY(!a.isEmpty());

    MultiBufferModel model;
    model.open(dir.path(), QStringLiteral("Поиск"), {{a, 2}});
    // Файл изменили снаружи (другой редактор, генератор) уже после сборки
    // буфера: правка легла бы на чужие строки.
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("one\nCHANGED\nthree\nfour\n"))
             .isEmpty());
    QString text = model.document()->contents();
    text.replace(QStringLiteral("two"), QStringLiteral("TWO"));
    model.document()->setContents(text);

    QStringList written;
    const QString error = model.save(&written);
    QVERIFY(error.contains(QStringLiteral("изменился на диске")));
    QVERIFY(written.isEmpty());
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArrayLiteral("one\nCHANGED\nthree\nfour\n"));
}

void TestMultiBuffer::cleanBufferWritesNothing()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString a = writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("one\ntwo\n"));
    QVERIFY(!a.isEmpty());

    MultiBufferModel model;
    model.open(dir.path(), QStringLiteral("Поиск"), {{a, 1}});
    QStringList written;
    const QString error = model.save(&written);
    QVERIFY(error.isEmpty());
    QVERIFY(written.isEmpty());
    QVERIFY(model.note().contains(QStringLiteral("изменений нет")));
    QVERIFY(!model.document()->isModified());
}

void TestMultiBuffer::emptyHitsLeaveBufferInactive()
{
    MultiBufferModel model;
    model.open(QDir::tempPath(), QStringLiteral("Поиск"), {});
    QVERIFY(!model.active());
    QVERIFY(!model.note().isEmpty());
    QVERIFY(model.save().isEmpty());
}

void TestMultiBuffer::keepsBomAndCrlf()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray original("\xEF\xBB\xBFone\r\ntwo\r\nthree\r\n");
    const QString a = writeFile(dir, QStringLiteral("a.cpp"), original);
    QVERIFY(!a.isEmpty());

    MultiBufferModel model;
    model.open(dir.path(), QStringLiteral("Поиск"), {{a, 2}});
    QString text = model.document()->contents();
    text.replace(QStringLiteral("two"), QStringLiteral("TWO"));
    model.document()->setContents(text);

    QStringList written;
    const QString error = model.save(&written);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("\xEF\xBB\xBFone\r\nTWO\r\nthree\r\n"));
}

// «История файла» (Local History): версии файла по времени на том же стеке
// снимков, что у отката правок агента (FileHistory), и окно со списком
// версий и диффом выбранной. Один механизм на два дела — проверяется то, что
// иначе видно только глазами: порядок и происхождение слоёв, обратимость
// восстановления и отказ на изменённом диске.
class TestLocalHistory : public QObject
{
    Q_OBJECT

private slots:
    void recordSaveKeepsVersionAndDedupes();
    void entriesListBothOrigins();
    void restoreVersionIsReversible();
    void restoreVersionRefusesChangedDisk();
    void restoreVersionOfAbsentDeletesFile();
    void modelDiffsVersionAgainstDisk();
    void modelSaysWhyThereIsNoHistory();
    void sheetShowsVersionsAndAsksToRestore();
};

void TestLocalHistory::recordSaveKeepsVersionAndDedupes()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n"));
    QVERIFY(!path.isEmpty());

    // Снимок перед обычным сохранением — слой «save» со временем и размером.
    const QString first = FileHistory::recordSave(dir.path(), path, QByteArrayLiteral("one\n"));
    QVERIFY(!first.isEmpty());
    const QVector<FileHistory::Entry> list =
        FileHistory::entries(dir.path(), QStringLiteral("a.txt"));
    QCOMPARE(list.size(), 1);
    QCOMPARE(list.at(0).id, first);
    QCOMPARE(list.at(0).origin, QStringLiteral("save"));
    QVERIFY(list.at(0).at.isValid());
    QCOMPARE(list.at(0).size, qint64(4));
    QVERIFY(!list.at(0).absent);

    // Повторное сохранение тех же байтов — второй копии нет, возвращается тот же id.
    QCOMPARE(FileHistory::recordSave(dir.path(), path, QByteArrayLiteral("one\n")), first);
    QCOMPARE(FileHistory::entries(dir.path(), QStringLiteral("a.txt")).size(), 1);
}

void TestLocalHistory::entriesListBothOrigins()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n"));
    QVERIFY(!path.isEmpty());

    // Правка агента — слой «agent».
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("a.txt"));
    arguments.insert(QStringLiteral("find"), QStringLiteral("one"));
    arguments.insert(QStringLiteral("replace"), QStringLiteral("two"));
    const FileTools::Result edited =
        FileTools::run(context, QStringLiteral("edit_file"), arguments);
    QVERIFY(edited.ok);

    // Сохранение из редактора — слой «save» поверх того же стека.
    const QString saved = FileHistory::recordSave(dir.path(), path, QByteArrayLiteral("two\n"));
    QVERIFY(!saved.isEmpty());

    const QVector<FileHistory::Entry> list =
        FileHistory::entries(dir.path(), QStringLiteral("a.txt"));
    QCOMPARE(list.size(), 2);
    // Сверху — свежее; происхождение различается, шаг назад идёт по тому же стеку.
    QCOMPARE(list.at(0).origin, QStringLiteral("save"));
    QCOMPARE(list.at(1).origin, QStringLiteral("agent"));
    QCOMPARE(list.at(0).size, qint64(4));
    QCOMPARE(FileHistory::previous(dir.path(), QStringLiteral("a.txt"), saved), edited.snapshotId);
}

void TestLocalHistory::restoreVersionIsReversible()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n"));
    QVERIFY(!path.isEmpty());

    // История: версия «one». На диске уже «two» (сохранение после правки).
    const QString version = FileHistory::recordSave(dir.path(), path, QByteArrayLiteral("one\n"));
    QVERIFY(!version.isEmpty());
    QVERIFY(!writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("two\n")).isEmpty());

    QString absolute;
    QString sha1;
    const QString error = FileHistory::restoreVersion(
        dir.path(), QStringLiteral("a.txt"), version,
        FileHistory::fingerprint(QByteArrayLiteral("two\n")), &absolute, &sha1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(readFileText(path), QStringLiteral("one\n"));

    // Выбранный слой остался, а бывший диск («two») записан в историю — есть
    // куда вернуться.
    const QVector<FileHistory::Entry> list =
        FileHistory::entries(dir.path(), QStringLiteral("a.txt"));
    QCOMPARE(list.size(), 2);
    QCOMPARE(list.at(0).size, qint64(4));
    QVERIFY(list.at(0).id != version);
    QCOMPARE(list.at(1).id, version);
}

void TestLocalHistory::restoreVersionRefusesChangedDisk()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n"));
    QVERIFY(!path.isEmpty());
    const QString version = FileHistory::recordSave(dir.path(), path, QByteArrayLiteral("one\n"));
    QVERIFY(!version.isEmpty());

    // Человек видел один диск, а на диске уже другое — затирать нельзя.
    const QString error =
        FileHistory::restoreVersion(dir.path(), QStringLiteral("a.txt"), version,
                                    FileHistory::fingerprint(QByteArrayLiteral("other\n")));
    QVERIFY(error.contains(QStringLiteral("изменён")));
    QCOMPARE(readFileText(path), QStringLiteral("one\n"));
    QCOMPARE(FileHistory::entries(dir.path(), QStringLiteral("a.txt")).size(), 1);
}

void TestLocalHistory::restoreVersionOfAbsentDeletesFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    // Файл создан агентом: слой «файла не было».
    const FileTools::Context context{dir.path(), QStringLiteral("full")};
    QJsonObject arguments = toolArgs(QStringLiteral("new.txt"));
    arguments.insert(QStringLiteral("content"), QStringLiteral("hello\n"));
    const FileTools::Result created =
        FileTools::run(context, QStringLiteral("write_file"), arguments);
    QVERIFY(created.ok);
    QVERIFY(!created.snapshotId.isEmpty());
    const QString path = dir.filePath(QStringLiteral("new.txt"));
    QVERIFY(QFileInfo::exists(path));
    QVERIFY(FileHistory::entries(dir.path(), QStringLiteral("new.txt")).at(0).absent);

    // Восстановление версии «файла не было» убирает файл и пишет текущее
    // состояние в историю — файл можно вернуть.
    const QString error =
        FileHistory::restoreVersion(dir.path(), QStringLiteral("new.txt"), created.snapshotId,
                                    FileHistory::fingerprint(QByteArrayLiteral("hello\n")));
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(!QFileInfo::exists(path));
    const QVector<FileHistory::Entry> list =
        FileHistory::entries(dir.path(), QStringLiteral("new.txt"));
    QCOMPARE(list.size(), 2);
    QVERIFY(!list.at(0).absent);

    const QString back = FileHistory::restoreVersion(dir.path(), QStringLiteral("new.txt"),
                                                     list.at(0).id, QString());
    QVERIFY2(back.isEmpty(), qPrintable(back));
    QCOMPARE(readFileText(path), QStringLiteral("hello\n"));
}

void TestLocalHistory::modelDiffsVersionAgainstDisk()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\ntwo\n"));
    QVERIFY(!path.isEmpty());

    // Версия «как было» перед сохранением: на диск легла третья строка.
    QVERIFY(!FileHistory::recordSave(dir.path(), path, QByteArrayLiteral("one\ntwo\n")).isEmpty());
    QVERIFY(
        !writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\ntwo\nthree\n")).isEmpty());

    LocalHistoryModel model;
    model.open(dir.path(), path);
    QCOMPARE(model.state(), LocalHistoryModel::Differs);
    QCOMPARE(model.selected(), 0);
    QCOMPARE(model.versions().size(), 1);
    QVERIFY(model.canRestore());

    // «−» — выбранная версия, «+» — файл на диске сейчас: добавлена «three».
    QCOMPARE(model.added(), 1);
    QCOMPARE(model.removed(), 0);
    QCOMPARE(model.hunks(), 1);
    bool sawAdded = false;
    QString hunkText;
    for (int row = 0; row < model.count(); ++row) {
        const QVariantMap info = model.rowAt(row);
        if (info.value(QStringLiteral("kind")).toString() == QLatin1String("added") &&
            info.value(QStringLiteral("text")).toString() == QLatin1String("three"))
            sawAdded = true;
        if (info.value(QStringLiteral("kind")).toString() == QLatin1String("hunk"))
            hunkText = info.value(QStringLiteral("text")).toString();
    }
    QVERIFY(sawAdded);
    // Заголовок участка — словами этого окна: «на диске», а не «во вкладке»:
    // сравниваются выбранная версия и диск, а вкладка тут ни при чём. Номер —
    // по диску (три строки и пустая строка после последнего перевода строки).
    QCOMPARE(hunkText, QStringLiteral("@@ на диске 1–4"));

    // Происхождение и время слоя — в строке списка версий, а не в разметке окна.
    const QVariantMap version = model.versions().at(0).toMap();
    QVERIFY(!version.value(QStringLiteral("label")).toString().isEmpty());
    QVERIFY(version.value(QStringLiteral("originLabel"))
                .toString()
                .contains(QStringLiteral("сохранение")));
    QCOMPARE(version.value(QStringLiteral("selected")).toBool(), true);

    // Восстановление: файл снова в версии, выбранный слой остался, а бывший
    // диск записан в историю — восстановление обратимо.
    const QString versionId = model.selectedId();
    const QString error = FileHistory::restoreVersion(dir.path(), QStringLiteral("a.txt"),
                                                      versionId, model.diskSha1());
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(readFileText(path), QStringLiteral("one\ntwo\n"));
    model.refresh();
    QCOMPARE(model.versions().size(), 2);
    // Выбранная версия теперь совпадает с диском — восстанавливать нечего.
    QCOMPARE(model.selected(), 1);
    QCOMPARE(model.state(), LocalHistoryModel::Same);
    QVERIFY(!model.canRestore());
    // А верхний слой — бывший диск: к нему можно вернуться.
    model.select(0);
    QCOMPARE(model.state(), LocalHistoryModel::Differs);
    QVERIFY(model.canRestore());
    QCOMPARE(model.added(), 0);
    QCOMPARE(model.removed(), 1);
}

void TestLocalHistory::modelSaysWhyThereIsNoHistory()
{
    LocalHistoryModel model;
    // Вкладка без файла: истории у неё нет — и это сказано словами.
    model.open(QString(), QString());
    QCOMPARE(model.state(), LocalHistoryModel::Untitled);
    QVERIFY(!model.note().isEmpty());
    QVERIFY(model.versions().isEmpty());

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.txt"), QByteArrayLiteral("one\n"));
    QVERIFY(!path.isEmpty());
    model.open(dir.path(), path);
    QCOMPARE(model.state(), LocalHistoryModel::NoHistory);
    QVERIFY(!model.note().isEmpty());
    QVERIFY(model.versions().isEmpty());
    QVERIFY(!model.canRestore());
    QCOMPARE(model.count(), 0);

    model.clear();
    QCOMPARE(model.state(), LocalHistoryModel::Empty);
    QVERIFY(model.path().isEmpty());
}

void TestLocalHistory::sheetShowsVersionsAndAsksToRestore()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        writeFile(dir, QStringLiteral("code.cpp"), QByteArrayLiteral("one\ntwo\nthree\n"));
    QVERIFY(!path.isEmpty());
    QVERIFY(!FileHistory::recordSave(dir.path(), path, QByteArrayLiteral("one\ntwo\n")).isEmpty());

    LocalHistoryModel model;
    model.open(dir.path(), path);
    QCOMPARE(model.state(), LocalHistoryModel::Differs);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 900; height: 600\n"
                                        "    visible: true\n"
                                        "    FileHistorySheet { id: sheet }\n"
                                        "    property alias sheetAlias: sheet\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> window(component.create());
    QVERIFY2(window, qUtf8Printable(component.errorString()));

    QObject *sheet = window->property("sheetAlias").value<QObject *>();
    QVERIFY(sheet);
    sheet->setProperty("model", QVariant::fromValue(static_cast<QObject *>(&model)));

    QCOMPARE(sheet->property("hasVersions").toBool(), true);
    QCOMPARE(sheet->property("hasDiff").toBool(), true);

    // Путь и заметка — данные модели, а не текст в разметке.
    auto *pathLabel = sheet->findChild<QObject *>(QStringLiteral("historyPath"));
    QVERIFY2(pathLabel, "в окне нет строки пути");
    QCOMPARE(pathLabel->property("text").toString(), model.relativePath());
    auto *noteLabel = sheet->findChild<QObject *>(QStringLiteral("historyDiffNote"));
    QVERIFY2(noteLabel, "в окне нет подписи диффа");
    QCOMPARE(noteLabel->property("text").toString(), model.note());

    // Кнопка восстановления — только когда есть что восстанавливать.
    auto *restore = sheet->findChild<QObject *>(QStringLiteral("historyRestore"));
    QVERIFY2(restore, "в окне нет кнопки восстановления");
    QCOMPARE(restore->property("enabled").toBool(), true);
    QSignalSpy requested(sheet, SIGNAL(restoreRequested()));
    QVERIFY(requested.isValid());
    // Кнопка жмётся сигналом clicked — сам возврат делает Main.qml.
    QMetaObject::invokeMethod(restore, "clicked");
    QCOMPARE(requested.count(), 1);

    // Версия совпала с диском — кнопка гаснет, дифф пуст и объясняет почему,
    // а список версий остаётся: бывший диск теперь его верхняя строка.
    QVERIFY(FileHistory::restoreVersion(dir.path(), QStringLiteral("code.cpp"), model.selectedId(),
                                        model.diskSha1())
                .isEmpty());
    model.refresh();
    QCOMPARE(restore->property("enabled").toBool(), false);
    QCOMPARE(sheet->property("hasDiff").toBool(), false);
    QCOMPARE(sheet->property("hasVersions").toBool(), true);
    auto *empty = sheet->findChild<QObject *>(QStringLiteral("historyDiffEmpty"));
    QVERIFY2(empty, "в окне нет подписи пустого диффа");
    QCOMPARE(empty->property("text").toString(), model.note());
}

// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestDocumentIO(int argc, char **argv)
{
    TestDocumentIO test;
    return QTest::qExec(&test, argc, argv);
}

int runTestSessionSnapshot(int argc, char **argv)
{
    TestSessionSnapshot test;
    return QTest::qExec(&test, argc, argv);
}

int runTestDocumentModel(int argc, char **argv)
{
    TestDocumentModel test;
    return QTest::qExec(&test, argc, argv);
}

int runTestDiskDiff(int argc, char **argv)
{
    TestDiskDiff test;
    return QTest::qExec(&test, argc, argv);
}

int runTestEditReview(int argc, char **argv)
{
    TestEditReview test;
    return QTest::qExec(&test, argc, argv);
}

int runTestMultiBuffer(int argc, char **argv)
{
    TestMultiBuffer test;
    return QTest::qExec(&test, argc, argv);
}

int runTestLocalHistory(int argc, char **argv)
{
    TestLocalHistory test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "DocumentTests.moc"
