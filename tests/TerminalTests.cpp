// Терминал: разбор потока байт в сетку (VtScreen), история, вкладки, поиск по
// экрану и псевдотерминал с настоящей оболочкой.

#include "TestCommon.h"
#include "TestSupport.h"

using namespace test_support;

// ---------------------------------------------------------------------------
// Терминал: разбор потока байт и сетка экрана
// ---------------------------------------------------------------------------

namespace {

QString screenLine(const VtScreen &screen, int row)
{
    QString text;
    for (int column = 0; column < screen.columns(); ++column) {
        const VtScreen::Cell cell = screen.cellAt(row, column);
        if (cell.wide == 2)
            continue;
        const char32_t codepoint = cell.ch;
        text += QString::fromUcs4(&codepoint, 1);
    }
    while (text.endsWith(QLatin1Char(' ')))
        text.chop(1);
    return text;
}

bool screenContains(const VtScreen &screen, const QString &needle)
{
    for (int row = 0; row < screen.rows(); ++row) {
        if (screenLine(screen, row).contains(needle))
            return true;
    }
    return false;
}

} // namespace

class TestVtScreen : public QObject
{
    Q_OBJECT

private slots:
    void plainTextAndWrap();
    void utf8SplitAcrossChunks();
    void sgrAttributesAndColors();
    void truecolorAndExtendedColors();
    void cursorMovementAndErase();
    void scrollbackKeepsHistory();
    void alternateScreenRestoresMain();
    void decGraphicsForBoxDrawing();
    void deviceStatusReportReplies();
    void oscSetsTitle();
    void wideCharsOccupyTwoCells();
    void eraseAndInsertShiftText();
    void resizeKeepsScrollbackWidth();
    void tabStopsMoveCursor();
    void writeAfterLastColumnWaitsForWrap();
    // REP не печатает больше, чем влезает на экран.
    void repeatIsClampedByScreen();
};

// Обычный текст переносится по границе последней колонки: на конце строки
// курсор остаётся с флагом «перенос отложен», иначе перенос срабатывал бы
// раньше времени и последняя колонка простаивала.
// REP (\e[Nb) повторяет последний напечатанный символ. Параметр приходит из
// вывода процесса, и «\e[999999b» печатал миллион символов с выталкиванием в
// scrollback на одну escape-последовательность — окно залипало на `cat`
// бинарника. Потолок — площадь экрана, как у scrollUp и insertChars.
void TestVtScreen::repeatIsClampedByScreen()
{
    VtScreen screen(8, 3);
    screen.feedText(QStringLiteral("x"));
    screen.feed(QByteArrayLiteral("\x1b[999999b"));

    // Повтор случился: экран заполнен символом, а не остался пустым.
    QCOMPARE(screen.cellAt(0, 0).ch, U'x');
    QCOMPARE(screen.cellAt(0, 7).ch, U'x');
    // И ушло его ровно столько, сколько влезает: история не выросла на
    // сотни тысяч строк (24 ячейки плюс сам символ — это пять строк из трёх).
    QVERIFY(screen.scrollbackCount() <= 8 * 3);
    QVERIFY(screen.cursorRow() >= 0 && screen.cursorRow() < screen.rows());
}

void TestVtScreen::writeAfterLastColumnWaitsForWrap()
{
    VtScreen screen(3, 2);
    screen.feedText(QStringLiteral("abc"));
    QCOMPARE(screen.cursorRow(), 0);
    QCOMPARE(screen.cursorColumn(), 2);

    screen.feedText(QStringLiteral("d"));
    QCOMPARE(screen.cursorRow(), 1);
    QCOMPARE(screen.cursorColumn(), 1);
    QCOMPARE(screenLine(screen, 0), QStringLiteral("abc"));
    QCOMPARE(screenLine(screen, 1), QStringLiteral("d"));
}

void TestVtScreen::plainTextAndWrap()
{
    VtScreen screen(5, 2);
    screen.feedText(QStringLiteral("abcdefg"));
    QCOMPARE(screenLine(screen, 0), QStringLiteral("abcde"));
    QCOMPARE(screenLine(screen, 1), QStringLiteral("fg"));
}

// UTF-8 может разрезаться между двумя read(): парсер обязан помнить
// недописанный кодпоинт, иначе кириллица в выводе превратится в мусор.
void TestVtScreen::utf8SplitAcrossChunks()
{
    VtScreen screen(10, 2);
    const QByteArray encoded = QStringLiteral("ж").toUtf8();
    QCOMPARE(encoded.size(), 2);
    screen.feed(encoded.left(1));
    QCOMPARE(screenLine(screen, 0), QString());
    screen.feed(encoded.mid(1));
    QCOMPARE(screenLine(screen, 0), QStringLiteral("ж"));

    // А ещё ESC внутри недописанной последовательности не должен ломать парсер.
    screen.feed(QByteArray::fromHex("d0"));
    screen.feedText(QStringLiteral("ok"));
    QCOMPARE(screenLine(screen, 0), QStringLiteral("жok"));
}

void TestVtScreen::sgrAttributesAndColors()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("\x1b[1;31mX\x1b[0mY"));

    const VtScreen::Cell bold = screen.cellAt(0, 0);
    QVERIFY(bold.ch == U'X');
    QVERIFY(bold.attrs & VtScreen::AttrBold);
    QCOMPARE(int(bold.fg.kind), int(VtScreen::Color::Indexed));
    QCOMPARE(int(bold.fg.index), 1);

    const VtScreen::Cell plain = screen.cellAt(0, 1);
    QVERIFY(plain.ch == U'Y');
    QCOMPARE(int(plain.attrs), 0);
    QCOMPARE(int(plain.fg.kind), int(VtScreen::Color::Default));
}

void TestVtScreen::truecolorAndExtendedColors()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("\x1b[38;2;10;20;30mA\x1b[48;5;200mB"));

    const VtScreen::Cell a = screen.cellAt(0, 0);
    QCOMPARE(int(a.fg.kind), int(VtScreen::Color::Rgb));
    QCOMPARE(int(a.fg.red), 10);
    QCOMPARE(int(a.fg.green), 20);
    QCOMPARE(int(a.fg.blue), 30);

    const VtScreen::Cell b = screen.cellAt(0, 1);
    QCOMPARE(int(b.bg.kind), int(VtScreen::Color::Indexed));
    QCOMPARE(int(b.bg.index), 200);
}

void TestVtScreen::cursorMovementAndErase()
{
    VtScreen screen(10, 3);
    screen.feedText(QStringLiteral("hello"));
    screen.feedText(QStringLiteral("\x1b[2;3H")); // CUP: строка 2, колонка 3
    QCOMPARE(screen.cursorRow(), 1);
    QCOMPARE(screen.cursorColumn(), 2);

    screen.feedText(QStringLiteral("\x1b[H\x1b[2J")); // домой + весь экран
    QCOMPARE(screen.cursorRow(), 0);
    QCOMPARE(screen.cursorColumn(), 0);
    QCOMPARE(screenLine(screen, 0), QString());
}

void TestVtScreen::scrollbackKeepsHistory()
{
    VtScreen screen(5, 2);
    screen.feedText(QStringLiteral("a\r\nb\r\nc"));
    QCOMPARE(screen.scrollbackCount(), 1);
    QCOMPARE(screenLine(screen, -1), QStringLiteral("a"));
    QCOMPARE(screenLine(screen, 0), QStringLiteral("b"));
    QCOMPARE(screenLine(screen, 1), QStringLiteral("c"));

    screen.scrollBy(1);
    QCOMPARE(screen.scrollOffset(), 1);
    screen.scrollToBottom();
    QCOMPARE(screen.scrollOffset(), 0);
}

void TestVtScreen::alternateScreenRestoresMain()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("main"));
    screen.feedText(QStringLiteral("\x1b[?1049h"));
    QVERIFY(screen.alternateScreen());
    QCOMPARE(screenLine(screen, 0), QString());

    // Курсор при входе в альтернативный экран сохраняется (как в xterm):
    // приложения сами делают clear+home, здесь повторяем этот шаг.
    screen.feedText(QStringLiteral("\x1b[Halt"));
    QCOMPARE(screenLine(screen, 0), QStringLiteral("alt"));

    screen.feedText(QStringLiteral("\x1b[?1049l"));
    QVERIFY(!screen.alternateScreen());
    QCOMPARE(screenLine(screen, 0), QStringLiteral("main"));
    QCOMPARE(screen.cursorColumn(), 4);
}

// htop/ncurses рисуют рамки через DEC special graphics — без этой таблицы
// на экране получаются буквы q, x, l вместо линий.
void TestVtScreen::decGraphicsForBoxDrawing()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("\x1b(0q\x1b(Bq"));
    QVERIFY(screen.cellAt(0, 0).ch == 0x2500); // ─
    QVERIFY(screen.cellAt(0, 1).ch == U'q');
}

void TestVtScreen::deviceStatusReportReplies()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("ab"));
    screen.feedText(QStringLiteral("\x1b[6n"));
    QCOMPARE(screen.takeReply(), QByteArrayLiteral("\x1b[1;3R"));
    QCOMPARE(screen.takeReply(), QByteArray());

    screen.feedText(QStringLiteral("\x1b[5n"));
    QCOMPARE(screen.takeReply(), QByteArrayLiteral("\x1b[0n"));
}

void TestVtScreen::oscSetsTitle()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("\x1b]0;hello\x07"));
    QCOMPARE(screen.title(), QStringLiteral("hello"));

    screen.feedText(QStringLiteral("\x1b]2;мир\x1b\\"));
    QCOMPARE(screen.title(), QStringLiteral("мир"));
}

void TestVtScreen::wideCharsOccupyTwoCells()
{
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("中a"));
    QCOMPARE(int(screen.cellAt(0, 0).wide), 1);
    QCOMPARE(int(screen.cellAt(0, 1).wide), 2);
    QVERIFY(screen.cellAt(0, 0).ch == 0x4E2D);
    QVERIFY(screen.cellAt(0, 2).ch == U'a');
    QCOMPARE(screen.cursorColumn(), 3);
}

void TestVtScreen::eraseAndInsertShiftText()
{
    VtScreen screen(6, 2);
    screen.feedText(QStringLiteral("abcdef\x1b[H"));
    screen.feedText(QStringLiteral("\x1b[2@")); // вставить две пустые ячейки
    QCOMPARE(screenLine(screen, 0), QStringLiteral("  abcd"));
    screen.feedText(QStringLiteral("\x1b[2P")); // удалить две ячейки
    QCOMPARE(screenLine(screen, 0), QStringLiteral("abcd"));
}

void TestVtScreen::resizeKeepsScrollbackWidth()
{
    VtScreen screen(5, 2);
    screen.feedText(QStringLiteral("a\r\nb\r\nc"));
    QCOMPARE(screen.scrollbackCount(), 1);

    screen.resize(8, 3);
    QCOMPARE(screen.columns(), 8);
    QCOMPARE(screen.rows(), 3);
    QVERIFY(screen.cellAt(-1, 7).ch == U' ');

    screen.resize(3, 2);
    QCOMPARE(screen.columns(), 3);
    QVERIFY(screen.cellAt(-1, 2).ch == U' ');
    QVERIFY(screen.cellAt(-1, 3).ch == U' ');
}

void TestVtScreen::tabStopsMoveCursor()
{
    VtScreen screen(20, 1);
    screen.feedText(QStringLiteral("\tX"));
    QCOMPARE(screen.cursorColumn(), 9);
    QVERIFY(screen.cellAt(0, 8).ch == U'X');
}

// ---------------------------------------------------------------------------
// История команд терминала: накопитель строки ввода (байты — без PTY),
// список по проектам (файл — во временном каталоге) и вкладки панели.
// ---------------------------------------------------------------------------

class TestTerminalHistory : public QObject
{
    Q_OBJECT

private slots:
    void trackerCollectsTypedLine();
    void trackerBackspaceKeepsUtf8();
    void trackerForgetsEditedLine();
    void trackerAcceptsBracketedPaste();
    void trackerCtrlCClearsLine();
    void historyDedupesAndCaps();
    void historyIsPerProject();
    void historyRoundTripsThroughFile();
    void historyForgetsAndClears();
};

void TestTerminalHistory::trackerCollectsTypedLine()
{
    CommandLineTracker tracker;
    QCOMPARE(tracker.feed(QByteArrayLiteral("cmake --build build\r")),
             QStringList{QStringLiteral("cmake --build build")});
    QCOMPARE(tracker.buffer(), QString());
    // Пустой Enter (и вторая половина CRLF) команду не рождает.
    QVERIFY(tracker.feed(QByteArrayLiteral("\r\n")).isEmpty());
}

void TestTerminalHistory::trackerBackspaceKeepsUtf8()
{
    CommandLineTracker tracker;
    // Две кириллические буквы подряд: Backspace должен снять их целиком,
    // а не по байту, иначе в истории окажется обрывок UTF-8.
    tracker.feed(QStringLiteral("сборка").toUtf8());
    const QStringList commands = tracker.feed(QByteArrayLiteral("\x7f\x7f\r"));
    QCOMPARE(commands, QStringList{QStringLiteral("сбор")});
}

void TestTerminalHistory::trackerForgetsEditedLine()
{
    CommandLineTracker tracker;
    tracker.feed(QByteArrayLiteral("git st"));
    // Стрелка вверх подменила строку историей оболочки: что в ней было,
    // накопитель не знает, поэтому команда не записывается вовсе.
    QCOMPARE(tracker.feed(QByteArrayLiteral("\x1b[A\r")), QStringList());
    QVERIFY(tracker.feed(QByteArrayLiteral("\r")).isEmpty());

    // Следующая набранная строка снова попадает в историю: порча относится
    // только к одной строке.
    QCOMPARE(tracker.feed(QByteArrayLiteral("ls\r")), QStringList{QStringLiteral("ls")});
}

void TestTerminalHistory::trackerAcceptsBracketedPaste()
{
    CommandLineTracker tracker;
    // Вставка двух команд: маркеры bracketed paste строку не портят.
    const QStringList commands =
        tracker.feed(QByteArrayLiteral("\x1b[200~ls -la\rgit status\r\x1b[201~"));
    QCOMPARE(commands, QStringList({QStringLiteral("ls -la"), QStringLiteral("git status")}));
    // После вставки набор продолжается с чистой строки.
    QCOMPARE(tracker.feed(QByteArrayLiteral("make\r")), QStringList{QStringLiteral("make")});
}

void TestTerminalHistory::trackerCtrlCClearsLine()
{
    CommandLineTracker tracker;
    QCOMPARE(tracker.feed(QByteArrayLiteral("rm -rf \x03ls\r")), QStringList{QStringLiteral("ls")});
}

void TestTerminalHistory::historyDedupesAndCaps()
{
    TerminalHistory history;
    QVERIFY(history.add(QStringLiteral("/p"), QStringLiteral("ls")));
    QVERIFY(history.add(QStringLiteral("/p"), QStringLiteral("make")));
    // Повтор последней команды историю не меняет.
    QVERIFY(!history.add(QStringLiteral("/p"), QStringLiteral("make")));
    // А повтор не последней — переезжает в конец, как в оболочке.
    QVERIFY(history.add(QStringLiteral("/p"), QStringLiteral("ls")));
    QCOMPARE(history.commands(QStringLiteral("/p")),
             QStringList({QStringLiteral("make"), QStringLiteral("ls")}));
    // recent() — новые сначала: так список показывается в панели.
    QCOMPARE(history.recent(QStringLiteral("/p")),
             QStringList({QStringLiteral("ls"), QStringLiteral("make")}));

    for (int i = 0; i < TerminalHistory::kMaxCommands + 5; ++i)
        history.add(QStringLiteral("/p"), QStringLiteral("cmd%1").arg(i));
    QCOMPARE(history.commands(QStringLiteral("/p")).size(), TerminalHistory::kMaxCommands);
    QCOMPARE(history.commands(QStringLiteral("/p")).last(),
             QStringLiteral("cmd%1").arg(TerminalHistory::kMaxCommands + 4));
}

void TestTerminalHistory::historyIsPerProject()
{
    TerminalHistory history;
    history.add(QStringLiteral("/one"), QStringLiteral("make"));
    history.add(QStringLiteral("/two"), QStringLiteral("ctest"));
    QCOMPARE(history.commands(QStringLiteral("/one")), QStringList{QStringLiteral("make")});
    QCOMPARE(history.commands(QStringLiteral("/two")), QStringList{QStringLiteral("ctest")});
    QVERIFY(history.commands(QStringLiteral("/three")).isEmpty());
}

void TestTerminalHistory::historyRoundTripsThroughFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    qputenv("CHUI_TERMINAL_INI", QFile::encodeName(dir.filePath(QStringLiteral("terminal.ini"))));

    // Ключ проекта — путь с пробелом и кириллицей: в ini он живёт hex-ом,
    // иначе QSettings заведёт группы по «/».
    const QString project = dir.filePath(QStringLiteral("проект с пробелом"));
    {
        TerminalHistory history;
        QVERIFY(history.add(project, QStringLiteral("cmake --build build")));
        QVERIFY(history.add(project, QStringLiteral("echo \"a, b\"")));
        QString error;
        QVERIFY2(history.save(&error), qPrintable(error));
    }

    QVERIFY(QFile::exists(TerminalHistory::filePath()));
    TerminalHistory loaded;
    QString error;
    QVERIFY2(loaded.load(&error), qPrintable(error));
    // Запятая и кавычки в команде переживают ini: значения — JSON-массив.
    QCOMPARE(loaded.commands(project),
             QStringList({QStringLiteral("cmake --build build"), QStringLiteral("echo \"a, b\"")}));

    qunsetenv("CHUI_TERMINAL_INI");
}

void TestTerminalHistory::historyForgetsAndClears()
{
    TerminalHistory history;
    history.add(QStringLiteral("/p"), QStringLiteral("ls"));
    history.add(QStringLiteral("/p"), QStringLiteral("make"));
    QVERIFY(history.remove(QStringLiteral("/p"), QStringLiteral("ls")));
    QVERIFY(!history.remove(QStringLiteral("/p"), QStringLiteral("ls")));
    QCOMPARE(history.commands(QStringLiteral("/p")), QStringList{QStringLiteral("make")});
    history.clear(QStringLiteral("/p"));
    QVERIFY(history.commands(QStringLiteral("/p")).isEmpty());
}

// Вкладки панели: сессии создаются без запуска оболочки, история команд
// складывается в файл (CHUI_TERMINAL_INI — во временном каталоге).
class TestTerminalTabs : public QObject
{
    Q_OBJECT

private slots:
    void addAndSwitch();
    void closeKeepsCurrentValid();
    void workingDirectoryReachesNewSessions();
    void sessionIgnoresFullScreenApps();
    void sessionCommandsReachHistory();
    void inputReturnsToLiveBottom();
};

void TestTerminalTabs::addAndSwitch()
{
    TerminalTabs tabs;
    QCOMPARE(tabs.count(), 0);
    QVERIFY(tabs.current() == nullptr);

    QCOMPARE(tabs.addTab(), 0);
    QCOMPARE(tabs.addTab(), 1);
    QCOMPARE(tabs.count(), 2);
    QCOMPARE(tabs.currentIndex(), 1);
    QVERIFY(tabs.current() == tabs.sessionAt(1));
    // Заголовок без OSC-титула — имя оболочки с номером вкладки.
    QCOMPARE(tabs.titles().size(), 2);
    QVERIFY(tabs.titles().at(0) != tabs.titles().at(1));

    tabs.setCurrentIndex(0);
    QCOMPARE(tabs.currentIndex(), 0);
    tabs.setCurrentIndex(99);
    QCOMPARE(tabs.currentIndex(), 1);
}

void TestTerminalTabs::closeKeepsCurrentValid()
{
    TerminalTabs tabs;
    tabs.addTab();
    tabs.addTab();
    tabs.addTab();
    tabs.setCurrentIndex(1);
    tabs.closeTab(1);
    QCOMPARE(tabs.count(), 2);
    // Текущей стала вкладка, вставшая на место закрытой.
    QCOMPARE(tabs.currentIndex(), 1);
    tabs.closeTab(0);
    QCOMPARE(tabs.count(), 1);
    QCOMPARE(tabs.currentIndex(), 0);
    tabs.closeTab(0);
    QCOMPARE(tabs.count(), 0);
    QCOMPARE(tabs.currentIndex(), -1);
    QVERIFY(tabs.current() == nullptr);
}

void TestTerminalTabs::workingDirectoryReachesNewSessions()
{
    TerminalTabs tabs;
    tabs.setWorkingDirectory(QStringLiteral("/tmp/project"));
    tabs.addTab();
    QCOMPARE(tabs.current()->workingDirectory(), QStringLiteral("/tmp/project"));
    // Уже запущенную сессию каталог не меняем, у незапущенной — меняем.
    tabs.setWorkingDirectory(QStringLiteral("/tmp/other"));
    QCOMPARE(tabs.current()->workingDirectory(), QStringLiteral("/tmp/other"));
    tabs.addTab();
    QCOMPARE(tabs.current()->workingDirectory(), QStringLiteral("/tmp/other"));
}

void TestTerminalTabs::sessionIgnoresFullScreenApps()
{
    // На альтернативном экране (vim, htop, less) клавиши — команды приложения,
    // а не оболочки: в историю они не попадают.
    TerminalSession session;
    session.screen()->feedText(QStringLiteral("\x1b[?1049h"));
    QVERIFY(session.screen()->alternateScreen());
    QSignalSpy spy(&session, &TerminalSession::commandSubmitted);
    session.write(QByteArrayLiteral("ihello\x1b:wq\r"));
    QCOMPARE(spy.count(), 0);

    session.screen()->feedText(QStringLiteral("\x1b[?1049l"));
    QVERIFY(!session.screen()->alternateScreen());
    session.write(QByteArrayLiteral("ls\r"));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("ls"));
}

void TestTerminalTabs::sessionCommandsReachHistory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    qputenv("CHUI_TERMINAL_INI", QFile::encodeName(dir.filePath(QStringLiteral("terminal.ini"))));

    const QString project = dir.filePath(QStringLiteral("project"));
    {
        TerminalTabs tabs;
        tabs.setWorkingDirectory(project);
        tabs.addTab();
        QSignalSpy historySpy(&tabs, &TerminalTabs::historyChanged);
        tabs.current()->write(QByteArrayLiteral("cmake --build build\r"));
        QCOMPARE(historySpy.count(), 1);
        QCOMPARE(tabs.history(), QStringList{QStringLiteral("cmake --build build")});

        // Забыть команду можно из панели — история и файл обновляются.
        tabs.forgetCommand(QStringLiteral("cmake --build build"));
        QVERIFY(tabs.history().isEmpty());
        tabs.current()->write(QByteArrayLiteral("ctest\r"));
    }

    // История пережила закрытие панели: следующий TerminalTabs читает файл.
    TerminalTabs reopened;
    reopened.setWorkingDirectory(project);
    QCOMPARE(reopened.history(), QStringList{QStringLiteral("ctest")});

    qunsetenv("CHUI_TERMINAL_INI");
}

void TestTerminalTabs::inputReturnsToLiveBottom()
{
    TerminalSession session;
    VtScreen *screen = session.screen();
    // Экран в две строки, а вывод — в четыре: лишнее уходит в историю.
    screen->resize(10, 2);
    screen->feedText(QStringLiteral("one\r\ntwo\r\nthree\r\nfour\r\n"));
    screen->scrollBy(5);
    QVERIFY(screen->scrollOffset() > 0);

    // Ввод с клавиатуры возвращает экран к живому низу: без этого набранное
    // уходит оболочке, а видно по-прежнему прошлое.
    session.write(QByteArrayLiteral("a"));
    QCOMPARE(screen->scrollOffset(), 0);

    // Само колесо экран назад не возвращает: читать историю можно, пока
    // не начал печатать.
    screen->scrollBy(5);
    QVERIFY(screen->scrollOffset() > 0);
}

// Поиск по экрану и истории терминала: чистые функции над VtScreen, без PTY.
// Проверяется то, что иначе видно только глазами: попадания в истории, а не
// только на экране, длина в ячейках и широкий символ.
class TestTerminalSearch : public QObject
{
    Q_OBJECT

private slots:
    void findsInHistoryAndScreen();
    void countsWideCells();
    void emptyNeedleFindsNothing();
};

void TestTerminalSearch::findsInHistoryAndScreen()
{
    // Экран в четыре строки, а выведено пять: первая строка уже история.
    VtScreen screen(20, 4);
    screen.feedText(QStringLiteral("alpha\r\nbeta alpha\r\ngamma\r\ndelta\r\nepsilon alpha"));
    QCOMPARE(screen.scrollbackCount(), 1);
    QCOMPARE(TerminalSearch::rowText(screen, -1), QStringLiteral("alpha"));
    QCOMPARE(TerminalSearch::rowText(screen, 0), QStringLiteral("beta alpha"));
    // Хвост из пробелов не входит: в сетке он есть, а в строке его нет.
    QCOMPARE(TerminalSearch::rowText(screen, 1), QStringLiteral("gamma"));

    const QVector<TerminalSearch::Hit> hits = TerminalSearch::findAll(screen, "alpha");
    QCOMPARE(hits.size(), 3);
    // Сверху вниз: сначала история (-1), потом экран.
    QCOMPARE(hits.at(0).row, -1);
    QCOMPARE(hits.at(0).column, 0);
    QCOMPARE(hits.at(0).length, 5);
    QCOMPARE(hits.at(1).row, 0);
    QCOMPARE(hits.at(1).column, 5);
    QCOMPARE(hits.at(2).row, 3);
    QCOMPARE(hits.at(2).column, 8);

    // Регистр: по умолчанию не важен, с true — только точное совпадение.
    QCOMPARE(TerminalSearch::findAll(screen, QStringLiteral("ALPHA")).size(), 3);
    QCOMPARE(TerminalSearch::findAll(screen, QStringLiteral("ALPHA"), true).size(), 0);

    // Перекрывающиеся вхождения не считаются дважды («aa» в «aaaa» — два):
    // так же считает поиск в редакторе, и подсветка не наезжает сама на себя.
    VtScreen overlapping(10, 2);
    overlapping.feedText(QStringLiteral("aaaa"));
    QCOMPARE(TerminalSearch::findAll(overlapping, QStringLiteral("aa")).size(), 2);
}

void TestTerminalSearch::countsWideCells()
{
    // Широкий символ занимает две ячейки сетки: колонка и длина — в ячейках,
    // иначе подсветка уезжала бы влево на каждом таком символе.
    VtScreen screen(10, 2);
    screen.feedText(QString::fromUtf8("\xe4\xb8\xadx\xe4\xb8\xad"));
    QCOMPARE(TerminalSearch::rowText(screen, 0), QString::fromUtf8("\xe4\xb8\xadx\xe4\xb8\xad"));

    const QVector<TerminalSearch::Hit> x = TerminalSearch::findAll(screen, QStringLiteral("x"));
    QCOMPARE(x.size(), 1);
    QCOMPARE(x.at(0).column, 2);
    QCOMPARE(x.at(0).length, 1);

    const QVector<TerminalSearch::Hit> wide =
        TerminalSearch::findAll(screen, QString::fromUtf8("\xe4\xb8\xad"));
    QCOMPARE(wide.size(), 2);
    QCOMPARE(wide.at(0).column, 0);
    QCOMPARE(wide.at(0).length, 2);
    QCOMPARE(wide.at(1).column, 3);
    QCOMPARE(wide.at(1).length, 2);
}

void TestTerminalSearch::emptyNeedleFindsNothing()
{
    // Пустая игла — не «всё»: иначе панель подсветила бы всю сетку.
    VtScreen screen(10, 2);
    screen.feedText(QStringLiteral("text\r\nmore"));
    QVERIFY(TerminalSearch::findAll(screen, QString()).isEmpty());
}

#if defined(Q_OS_UNIX)

// ---------------------------------------------------------------------------
// Псевдотерминал: проверка, что оболочка заводится в PTY и отдаёт вывод
// ---------------------------------------------------------------------------

class TestTerminalPty : public QObject
{
    Q_OBJECT

private slots:
    void processStreamsOutput();
    void sessionEchoesTypedCommand();
    void sessionReportsTypedCommand();
};

void TestTerminalPty::processStreamsOutput()
{
    QVERIFY(TerminalProcess::supported());

    TerminalProcess process;
    QSignalSpy output(&process, &TerminalProcess::output);
    QSignalSpy finished(&process, &TerminalProcess::finished);

    QString error;
    QVERIFY2(process.start(QStringLiteral("/bin/sh"),
                           {QStringLiteral("-c"), QStringLiteral("printf chui-pty")},
                           QDir::tempPath(), QProcessEnvironment::systemEnvironment(), 80, 24,
                           &error),
             qPrintable(error));
    QVERIFY(process.isRunning());

    QTRY_VERIFY_WITH_TIMEOUT(finished.count() > 0, 10000);
    QByteArray collected;
    for (const QList<QVariant> &args : output)
        collected += args.at(0).toByteArray();
    QVERIFY2(collected.contains("chui-pty"), collected.constData());
    QCOMPARE(finished.at(0).at(0).toInt(), 0);
}

// Живая сессия: печатаем команду и ждём её эха и результата на экране.
void TestTerminalPty::sessionEchoesTypedCommand()
{
    TerminalSession session;
    session.setShell(QStringLiteral("/bin/sh"));
    session.setWorkingDirectory(QDir::tempPath());
    session.start();
    QVERIFY2(session.running(), qPrintable(session.statusText()));

    session.sendText(QStringLiteral("printf chui-echo\\n\n"));
    QTRY_VERIFY_WITH_TIMEOUT(screenContains(*session.screen(), QStringLiteral("chui-echo")), 10000);

    session.sendText(QStringLiteral("exit\n"));
    QTRY_VERIFY_WITH_TIMEOUT(!session.running(), 10000);
    QCOMPARE(session.exitCode(), 0);
}

// Та же живая сессия, но проверяется накопитель: строка, ушедшая в PTY,
// возвращается командой для истории панели.
void TestTerminalPty::sessionReportsTypedCommand()
{
    TerminalSession session;
    session.setShell(QStringLiteral("/bin/sh"));
    session.setWorkingDirectory(QDir::tempPath());
    QSignalSpy spy(&session, &TerminalSession::commandSubmitted);
    session.start();
    QVERIFY2(session.running(), qPrintable(session.statusText()));

    session.sendText(QStringLiteral("printf chui-hist\\n\n"));
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() > 0, 10000);
    QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("printf chui-hist\\n"));

    session.sendText(QStringLiteral("exit\n"));
    QTRY_VERIFY_WITH_TIMEOUT(!session.running(), 10000);
}

#endif // Q_OS_UNIX


// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestVtScreen(int argc, char **argv)
{
    TestVtScreen test;
    return QTest::qExec(&test, argc, argv);
}

int runTestTerminalHistory(int argc, char **argv)
{
    TestTerminalHistory test;
    return QTest::qExec(&test, argc, argv);
}

int runTestTerminalTabs(int argc, char **argv)
{
    TestTerminalTabs test;
    return QTest::qExec(&test, argc, argv);
}

int runTestTerminalSearch(int argc, char **argv)
{
    TestTerminalSearch test;
    return QTest::qExec(&test, argc, argv);
}

#if defined(Q_OS_UNIX)
int runTestTerminalPty(int argc, char **argv)
{
    TestTerminalPty test;
    return QTest::qExec(&test, argc, argv);
}
#endif

} // namespace test_support

#include "TerminalTests.moc"
