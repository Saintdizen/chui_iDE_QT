// Подсветка: базовый слой словаря, семантические токены сервера, подчёркивание
// диагностики и AST-слой. Цвет меряется у настоящего QTextDocument.

#include "TestCommon.h"
#include "TestSupport.h"

using namespace test_support;

namespace {
QColor colorAt(const QTextBlock &block, int position)
{
    const QVector<QTextLayout::FormatRange> formats = block.layout()->formats();
    QColor color;
    for (const QTextLayout::FormatRange &range : formats) {
        if (range.start <= position && position < range.start + range.length)
            color = range.format.foreground().color();
    }
    return color;
}
} // namespace

// Базовый слой без AST: слова классифицирует словарь в CppHighlighter, а не
// десятки правил-регексов на строку. Тест держит то, что видно человеку:
// цвета ключевого слова, типа, вызова, числа и неприкосновенность литералов.
class TestRuleHighlight : public QObject
{
    Q_OBJECT

private slots:
    void wordsAndNumbersByOnePass();
    void keywordBeatsCallForm();
    void literalsAndCommentsStayUntouched();
};

void TestRuleHighlight::wordsAndNumbersByOnePass()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int f(int a) { return 42; }\n"));
    CppHighlighter highlighter(&document);
    // Текст появился раньше хайлайтера: первый проход надо попросить явно.
    highlighter.rehighlight();
    const QTextBlock block = document.firstBlock();

    QCOMPARE(colorAt(block, 0).name(), QStringLiteral("#569cd6")); // int — ключевое слово
    QCOMPARE(colorAt(block, 4).name(), QStringLiteral("#dcdcaa"));  // f( — вызов
    QCOMPARE(colorAt(block, 22).name(), QStringLiteral("#b5cea8")); // 42 — число
}

void TestRuleHighlight::keywordBeatsCallForm()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("if (x) { }\n"));
    CppHighlighter highlighter(&document);
    highlighter.rehighlight();
    // «if (» — всё-таки ключевое слово: словарь важнее формы вызова.
    QCOMPARE(colorAt(document.firstBlock(), 0).name(), QStringLiteral("#569cd6"));
}

void TestRuleHighlight::literalsAndCommentsStayUntouched()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("a = \"int f(x)\"; // int g(1)\n"));
    CppHighlighter highlighter(&document);
    highlighter.rehighlight();
    const QTextBlock block = document.firstBlock();
    // Внутри строки и комментария правило не работает: цвет — литерала/комментария.
    QCOMPARE(colorAt(block, 5).name(), QStringLiteral("#ce9178"));
    QCOMPARE(colorAt(block, 16).name(), QStringLiteral("#6a9955"));
    QCOMPARE(colorAt(block, 21).name(), QStringLiteral("#6a9955"));
}

// Семантические токены сервера ложатся поверх подсветки по регуляркам:
// проверяется цвет конкретного диапазона в QTextLayout, то есть то, что
// реально увидит человек в редакторе.
class TestSemanticHighlight : public QObject
{
    Q_OBJECT

private slots:
    void tokensOverrideRules();
    void clearRestoresRules();
};

void TestSemanticHighlight::tokensOverrideRules()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int value = 1;\n"));
    CppHighlighter highlighter(&document);

    // «int» красит правило-ключевое слово, а сервер говорит «type» — цвет
    // сервера должен победить именно в этом диапазоне.
    QVector<CppHighlighter::SemanticToken> tokens;
    tokens.append({0, 0, 3, QStringLiteral("type")});
    highlighter.setSemanticTokens(tokens);
    QVERIFY(highlighter.hasSemanticTokens());
    QCOMPARE(colorAt(document.firstBlock(), 0).name(), QStringLiteral("#4ec9b0"));

    // Токен вне диапазона правил: «value» ничем не была покрашена, теперь есть.
    tokens.append({0, 4, 5, QStringLiteral("variable")});
    highlighter.setSemanticTokens(tokens);
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#9cdcfe"));
}

void TestSemanticHighlight::clearRestoresRules()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int value = 1;\n"));
    CppHighlighter highlighter(&document);
    QVector<CppHighlighter::SemanticToken> tokens;
    tokens.append({0, 0, 3, QStringLiteral("type")});
    highlighter.setSemanticTokens(tokens);
    QCOMPARE(colorAt(document.firstBlock(), 0).name(), QStringLiteral("#4ec9b0"));

    // Сервер замолчал (документ закрыли/переключили) — возвращается правило.
    highlighter.clearSemanticTokens();
    QVERIFY(!highlighter.hasSemanticTokens());
    QCOMPARE(colorAt(document.firstBlock(), 0).name(), QStringLiteral("#569cd6"));
}

// Волнистые подчёркивания диагностики живут в форматах блока: цвет букв —
// от подсветки, подчёркивание — от сервера. Проверяем именно слияние, потому
// что рисует его QTextEdit уже по формату (как и цвет в тесте выше).
class TestDiagnosticUnderline : public QObject
{
    Q_OBJECT

private slots:
    void waveOnRangeKeepsForeground();
    void multilineSpanCoversWholeLines();
    void emptySpanMarksNeighbour();
    void clearRemovesWave();
};

namespace {
// Слияние всех FormatRange, накрывающих позицию, — ровно то, что делает
// QTextLayout при отрисовке (формат диагностики идёт последним).
QTextCharFormat mergedFormatAt(const QTextBlock &block, int position)
{
    QTextCharFormat format;
    const QVector<QTextLayout::FormatRange> formats = block.layout()->formats();
    for (const QTextLayout::FormatRange &range : formats) {
        if (range.start <= position && position < range.start + range.length)
            format.merge(range.format);
    }
    return format;
}
} // namespace

void TestDiagnosticUnderline::waveOnRangeKeepsForeground()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int value = 1;\n"));
    CppHighlighter highlighter(&document);

    QVector<CppHighlighter::DiagnosticSpan> spans;
    spans.append({0, 0, 0, 3, 1});
    highlighter.setDiagnostics(spans);
    QVERIFY(highlighter.hasDiagnostics());

    const QTextBlock block = document.firstBlock();
    const QTextCharFormat marked = mergedFormatAt(block, 0);
    QCOMPARE(marked.underlineStyle(), QTextCharFormat::WaveUnderline);
    QCOMPARE(marked.underlineColor().name(), QStringLiteral("#f14c4c"));
    // Волна не затирает цвет слова от подсветки синтаксиса.
    QCOMPARE(marked.foreground().color().name(), QStringLiteral("#569cd6"));
    // За пределом диапазона волны нет.
    QCOMPARE(mergedFormatAt(block, 4).underlineStyle(), QTextCharFormat::NoUnderline);
}

void TestDiagnosticUnderline::multilineSpanCoversWholeLines()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int a = 1;\nint b = 2;\nint c = 3;\n"));
    CppHighlighter highlighter(&document);

    // Предупреждение с середины первой строки до третьей строки.
    highlighter.setDiagnostics({{0, 5, 2, 3, 2}});

    QTextBlock block = document.firstBlock();
    QCOMPARE(mergedFormatAt(block, 4).underlineStyle(), QTextCharFormat::NoUnderline);
    QCOMPARE(mergedFormatAt(block, 5).underlineColor().name(), QStringLiteral("#cca700"));

    // Средняя строка накрыта целиком — от нулевой колонки.
    block = block.next();
    QCOMPARE(mergedFormatAt(block, 0).underlineStyle(), QTextCharFormat::WaveUnderline);
    QCOMPARE(mergedFormatAt(block, block.length() - 2).underlineStyle(),
             QTextCharFormat::WaveUnderline);

    // Третья — только до присланной колонки.
    block = block.next();
    QCOMPARE(mergedFormatAt(block, 2).underlineStyle(), QTextCharFormat::WaveUnderline);
    QCOMPARE(mergedFormatAt(block, 3).underlineStyle(), QTextCharFormat::NoUnderline);
}

void TestDiagnosticUnderline::emptySpanMarksNeighbour()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int value = 1;\n"));
    CppHighlighter highlighter(&document);

    // Сервер указал точку (start == end): подчёркиваем соседний символ,
    // иначе такая ошибка была бы невидимой.
    highlighter.setDiagnostics({{0, 5, 0, 5, 1}});
    const QTextBlock block = document.firstBlock();
    QCOMPARE(mergedFormatAt(block, 5).underlineStyle(), QTextCharFormat::WaveUnderline);
}

void TestDiagnosticUnderline::clearRemovesWave()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int value = 1;\n"));
    CppHighlighter highlighter(&document);
    highlighter.setDiagnostics({{0, 0, 0, 3, 1}});
    QCOMPARE(mergedFormatAt(document.firstBlock(), 0).underlineStyle(),
             QTextCharFormat::WaveUnderline);

    // Файл стал чистым (пустой publishDiagnostics) — волны снимаются.
    highlighter.clearDiagnostics();
    QVERIFY(!highlighter.hasDiagnostics());
    QCOMPARE(mergedFormatAt(document.firstBlock(), 0).underlineStyle(),
             QTextCharFormat::NoUnderline);
}

// Подсветка по дереву разбора: роли слов проверяются на настоящем разборе,
// формат — по QTextLayout, как и у остальных слоёв.
class TestAstHighlight : public QObject
{
    Q_OBJECT

private slots:
    void cppRoles();
    void multilineCommentPerLine();
    void unicodeColumns();
    void astColorsIdentifiers();
    void astClearsToRules();
    void semanticWinsOverAst();
    void pythonRoles();
    void typescriptRoles();
    void documentReparsesOnEdit();
    void incrementalParseMatchesFull();
    void unclosedCommentRepaintsTail();
    void editAtEndReusesTokens();
};

namespace {
// Совпадают ли два разбора: у Ast::Token нет operator==, а печатать
// QVector<Token> в отчёте нечего — важнее номера строк и колонок.
bool sameTokens(const QVector<Ast::Token> &left, const QVector<Ast::Token> &right)
{
    if (left.size() != right.size())
        return false;
    for (int i = 0; i < left.size(); ++i) {
        if (left.at(i).line != right.at(i).line || left.at(i).character != right.at(i).character ||
            left.at(i).length != right.at(i).length || left.at(i).kind != right.at(i).kind)
            return false;
    }
    return true;
}

// Роль, накрывающая позицию (строка, колонка).
bool astKindAt(const QVector<Ast::Token> &tokens, int line, int character, Ast::Kind *kind)
{
    for (const Ast::Token &token : tokens) {
        if (token.line == line && token.character <= character &&
            character < token.character + token.length) {
            *kind = token.kind;
            return true;
        }
    }
    return false;
}

// QCOMPARE над enum class без QDebug-оператора печатает только номера:
// переводим роль в число, чтобы проверка вообще собралась.
int roleOf(Ast::Kind kind)
{
    return int(kind);
}
} // namespace

void TestAstHighlight::cppRoles()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: роли слов берутся из правил");

    const QString code = QStringLiteral("#include <vector>\n"
                                        "// int в комментарии\n"
                                        "struct Point { int x = 0; };\n"
                                        "int main() {\n"
                                        "    int total = 0;\n"
                                        "    return total + 42;\n"
                                        "}\n");
    const QVector<Ast::Token> tokens = Ast::tokens(QStringLiteral("cpp"), code);
    QVERIFY(!tokens.isEmpty());

    Ast::Kind kind = Ast::Kind::Comment;
    // Директива и системный заголовок — разные роли.
    QVERIFY(astKindAt(tokens, 0, 0, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Preprocessor));
    QVERIFY(astKindAt(tokens, 0, 9, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::String));
    // Слово в комментарии ключевым не становится.
    QVERIFY(astKindAt(tokens, 1, 3, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Comment));
    // Объявление: struct — ключевое, Point — тип, поле — свойство.
    QVERIFY(astKindAt(tokens, 2, 0, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
    QVERIFY(astKindAt(tokens, 2, 7, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Type));
    QVERIFY(astKindAt(tokens, 2, 15, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
    QVERIFY(astKindAt(tokens, 2, 19, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Property));
    QVERIFY(astKindAt(tokens, 2, 23, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Number));
    // Имя функции в определении — функция, а не переменная.
    QVERIFY(astKindAt(tokens, 3, 4, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Function));
    // Локальная переменная — переменная (правила такого не знали).
    QVERIFY(astKindAt(tokens, 4, 8, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Variable));
    QVERIFY(astKindAt(tokens, 5, 11, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Variable));
    QVERIFY(astKindAt(tokens, 5, 19, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Number));
}

void TestAstHighlight::multilineCommentPerLine()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: роли слов берутся из правил");

    // Блочный комментарий — один узел дерева, но формат живёт в пределах
    // блока, поэтому токенов должно быть по одному на строку.
    const QString code = QStringLiteral("/* первый\nвторой */\nint x = 1;\n");
    const QVector<Ast::Token> tokens = Ast::tokens(QStringLiteral("cpp"), code);

    Ast::Kind kind = Ast::Kind::Keyword;
    QVERIFY(astKindAt(tokens, 0, 3, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Comment));
    QVERIFY(astKindAt(tokens, 1, 2, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Comment));
    QVERIFY(astKindAt(tokens, 2, 0, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
}

void TestAstHighlight::unicodeColumns()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: роли слов берутся из правил");

    // Байты дерева и колонки UTF-16 в QTextDocument — разные вещи: после
    // строки с кириллицей колонки разъезжаются на длину её UTF-8.
    const QString code = QStringLiteral("const char *s = \"привет\"; int x = 1;\n");
    const QVector<Ast::Token> tokens = Ast::tokens(QStringLiteral("cpp"), code);

    Ast::Kind kind = Ast::Kind::Comment;
    QVERIFY(astKindAt(tokens, 0, 20, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::String));
    QVERIFY(astKindAt(tokens, 0, 26, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
    QVERIFY(astKindAt(tokens, 0, 30, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Variable));
}

void TestAstHighlight::astColorsIdentifiers()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: подсветка остаётся на правилах");

    const QString code = QStringLiteral("int value = 1;\n");
    QTextDocument document;
    document.setPlainText(code);
    CppHighlighter highlighter(&document);

    // Правила такое слово не знают: до AST «value» — обычный текст.
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#000000"));

    highlighter.setAstTokens(Ast::tokens(QStringLiteral("cpp"), code));
    QVERIFY(highlighter.astActive());
    QCOMPARE(colorAt(document.firstBlock(), 0).name(), QStringLiteral("#569cd6"));
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#9cdcfe"));
    QCOMPARE(colorAt(document.firstBlock(), 12).name(), QStringLiteral("#b5cea8"));
}

void TestAstHighlight::astClearsToRules()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: подсветка остаётся на правилах");

    const QString code = QStringLiteral("int value = 1;\n");
    QTextDocument document;
    document.setPlainText(code);
    CppHighlighter highlighter(&document);
    highlighter.setAstTokens(Ast::tokens(QStringLiteral("cpp"), code));
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#9cdcfe"));

    // Документ переименовали в формат без грамматики — возвращается правило.
    highlighter.clearAstTokens();
    QVERIFY(!highlighter.astActive());
    QCOMPARE(colorAt(document.firstBlock(), 0).name(), QStringLiteral("#569cd6"));
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#000000"));
}

void TestAstHighlight::semanticWinsOverAst()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: подсветка остаётся на правилах");

    const QString code = QStringLiteral("int value = 1;\n");
    QTextDocument document;
    document.setPlainText(code);
    CppHighlighter highlighter(&document);
    highlighter.setAstTokens(Ast::tokens(QStringLiteral("cpp"), code));
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#9cdcfe"));

    // Сервер знает больше дерева (переменная на самом деле функция) — его цвет
    // ложится поверх AST.
    highlighter.setSemanticTokens({{0, 4, 5, QStringLiteral("function")}});
    QCOMPARE(colorAt(document.firstBlock(), 4).name(), QStringLiteral("#dcdcaa"));
}

void TestAstHighlight::pythonRoles()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: роли слов берутся из правил");

    const QString code = QStringLiteral("def foo(a):\n    return 1\n");
    const QVector<Ast::Token> tokens = Ast::tokens(QStringLiteral("py"), code);
    QVERIFY(!tokens.isEmpty());

    Ast::Kind kind = Ast::Kind::Comment;
    QVERIFY(astKindAt(tokens, 0, 0, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
    QVERIFY(astKindAt(tokens, 0, 4, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Function));
    QVERIFY(astKindAt(tokens, 0, 8, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Variable));
    QVERIFY(astKindAt(tokens, 1, 4, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
    QVERIFY(astKindAt(tokens, 1, 11, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Number));
}

// TypeScript и TSX — свои грамматики: без них .ts в редакторе оставался бы
// на правилах-регексах, а .tsx (JSX) вообще не разбирался бы.
void TestAstHighlight::typescriptRoles()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: роли слов берутся из правил");

    const QString code = QStringLiteral("interface Point { x: number }\n"
                                        "const n: number = 1;\n"
                                        "// 1 в комментарии\n");
    const QVector<Ast::Token> tokens = Ast::tokens(QStringLiteral("ts"), code);
    QVERIFY(!tokens.isEmpty());

    Ast::Kind kind = Ast::Kind::Comment;
    // interface — ключевое слово, Point — тип.
    QVERIFY(astKindAt(tokens, 0, 0, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
    QVERIFY(astKindAt(tokens, 0, 10, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Type));
    // Поле интерфейса — свойство.
    QVERIFY(astKindAt(tokens, 0, 18, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Property));
    // Имя переменной и число в объявлении.
    QVERIFY(astKindAt(tokens, 1, 6, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Variable));
    QVERIFY(astKindAt(tokens, 1, 18, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Number));
    // Цифра в комментарии остаётся комментарием.
    QVERIFY(astKindAt(tokens, 2, 3, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Comment));

    // TSX: JSX-разметку понимает только tsx-грамматика — проверяем строку
    // атрибута (на plain-ts разборе здесь была бы ошибка и развал токенов).
    const QVector<Ast::Token> tsx = Ast::tokens(
        QStringLiteral("tsx"), QStringLiteral("const el = <div className=\"a\">text</div>;\n"));
    QVERIFY(!tsx.isEmpty());
    QVERIFY(astKindAt(tsx, 0, 26, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::String));
}

void TestAstHighlight::documentReparsesOnEdit()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: подсветка остаётся на правилах");

    QTemporaryDir dir;
    const QString path =
        writeFile(dir, QStringLiteral("sample.cpp"), QByteArray("int value = 1;\n"));
    QVERIFY(!path.isEmpty());

    CodeDocument document;
    QVERIFY(document.load(path));
    // Разбор идёт по паузе, а не в самом load: ждём срабатывания таймера.
    QTRY_VERIFY_WITH_TIMEOUT(document.highlighter()->astActive(), 2000);
    QCOMPARE(colorAt(document.textDocument()->firstBlock(), 4).name(), QStringLiteral("#9cdcfe"));

    // Текст пришёл извне (reload, ответ агента) — те же пауза и пересборка.
    document.setContents(QStringLiteral("int value = 1;\nlong more = 2;\n"));
    QTRY_VERIFY_WITH_TIMEOUT(colorAt(document.textDocument()->findBlockByNumber(1), 5).name() ==
                                 QStringLiteral("#9cdcfe"),
                             2000);
}

// Инкрементальный разбор: дерево пересобирается от прошлого, но роли, строки
// и колонки обязаны совпасть с полным разбором — иначе подсветка поехала бы
// тихо, без единой ошибки. Проверяются все виды правки сразу: вставка,
// удаление, замена, правка в самом начале, в середине слова и в хвосте.
void TestAstHighlight::incrementalParseMatchesFull()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: роли слов берутся из правил");

    const QString base = QStringLiteral("#include <QString>\n"
                                        "// комментарий с кириллицей\n"
                                        "int value = 1;\n"
                                        "void f() { int b = 2; }\n"
                                        "struct Point { int x; int y; };\n");
    const QVector<QString> edits{
        // вставка строки в середину
        QStringLiteral(
            "#include <QString>\n// комментарий с кириллицей\nQString s = \"привет\";\n"
            "int value = 1;\nvoid f() { int b = 2; }\nstruct Point { int x; int y; };\n"),
        // удаление строки
        QStringLiteral("#include <QString>\n// комментарий с кириллицей\nint value = 1;\n"
                       "struct Point { int x; int y; };\n"),
        // замена в самом начале (смещение 0)
        QStringLiteral("# import <QString>\n// комментарий с кириллицей\nint value = 1;\n"
                       "void f() { int b = 2; }\nstruct Point { int x; int y; };\n"),
        // правка внутри многобайтного слова: границы UTF-8 держат смещения
        QStringLiteral("#include <QString>\n// комментарии с кириллицей\nint value = 1;\n"
                       "void f() { int b = 2; }\nstruct Point { int x; int y; };\n"),
        // правка в хвосте
        QStringLiteral("#include <QString>\n// комментарий с кириллицей\nint value = 1;\n"
                       "void f() { int b = 2; }\nstruct Point { int x; int y; int z; };\n"),
        // слово в комментарии той же длины: текст поменялся, структура — нет
        QStringLiteral("#include <QString>\n// комментврий с кириллицей\nint value = 1;\n"
                       "void f() { int b = 2; }\nstruct Point { int x; int y; int z; };\n"),
        // незакрытая скобка в середине: дерево ниже правки уходит в ERROR
        QStringLiteral(
            "#include <QString>\n// комментврий с кириллицей\nint value = 1;\n"
            "void f() { int b = 2; }\nvoid g() {\nstruct Point { int x; int y; int z;\n"),
        // тот же текст — править нечего
        base,
    };

    Ast::Session session;
    QVERIFY(sameTokens(session.tokens(QStringLiteral("cpp"), base),
                       Ast::tokens(QStringLiteral("cpp"), base)));
    QString current = base;
    for (const QString &next : edits) {
        const QVector<Ast::Token> incremental = session.tokens(QStringLiteral("cpp"), next);
        const QVector<Ast::Token> full = Ast::tokens(QStringLiteral("cpp"), next);
        QCOMPARE(incremental.size(), full.size());
        for (int i = 0; i < full.size(); ++i) {
            QCOMPARE(incremental.at(i).line, full.at(i).line);
            QCOMPARE(incremental.at(i).character, full.at(i).character);
            QCOMPARE(incremental.at(i).length, full.at(i).length);
            QCOMPARE(roleOf(incremental.at(i).kind), roleOf(full.at(i).kind));
        }
        current = next;
    }

    // Смена языка (файл переименовали) начинает с нуля, а не тянет чужое
    // дерево: роли питона обязаны быть питоновскими.
    const QString py = QStringLiteral("def f(x):\n    return x + 1\n");
    QVERIFY(sameTokens(session.tokens(QStringLiteral("py"), py),
                       Ast::tokens(QStringLiteral("py"), py)));
    // И обратно на C++: после смены языка дерево собирается заново, роли
    // ключевых слов снова плюсовые, а не питоновские.
    Ast::Kind kind = Ast::Kind::Comment;
    QVERIFY(astKindAt(session.tokens(QStringLiteral("cpp"), current), 2, 0, &kind));
    QCOMPARE(roleOf(kind), roleOf(Ast::Kind::Keyword));
}

// Структурная правка может поменять роли далеко за пределами своей строки:
// удалённый закрывающий «*/» делает комментарием весь хвост файла. Строки
// правки об этом ничего не знают — границы пересборки расширяет changed_ranges.
void TestAstHighlight::unclosedCommentRepaintsTail()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: ролей из дерева нет");

    Ast::Session session;
    const QString base = QStringLiteral("/* x\nint a = 1;\n*/\nint b = 2;\n");
    QVERIFY(sameTokens(session.tokens(QStringLiteral("cpp"), base),
                       Ast::tokens(QStringLiteral("cpp"), base)));

    // Правка — два символа в третьей строке, а четвёртая из кода стала текстом
    // комментария. Сверка с полным разбором и есть проверка.
    const QString edited = QStringLiteral("/* x\nint a = 1;\nint b = 2;\n");
    QVERIFY(sameTokens(session.tokens(QStringLiteral("cpp"), edited),
                       Ast::tokens(QStringLiteral("cpp"), edited)));
}

// Токены вне правки переезжают из прошлого разбора, а не собираются заново:
// на большом файле правка в хвосте должна стоить несравнимо дешевле полного
// разбора, иначе обход дерева так и остался бы платой за каждую правку.
// Роли при этом сверяются с полным разбором — выигрыш не в ущерб подсветке.
void TestAstHighlight::editAtEndReusesTokens()
{
    if (!Ast::compiledIn())
        QSKIP("сборка без tree-sitter: ролей из дерева нет");

    const int lines = 20000;
    QString base;
    base.reserve(lines * 28);
    for (int i = 0; i < lines; ++i)
        base += QStringLiteral("int value%1 = %1; // строка\n").arg(i);

    QElapsedTimer timer;
    timer.start();
    Ast::Session session;
    const QVector<Ast::Token> first = session.tokens(QStringLiteral("cpp"), base);
    const qint64 fullMs = qMax<qint64>(timer.elapsed(), 1);
    QVERIFY(!first.isEmpty());

    // Правка в самом хвосте: до неё тысячи нетронутых строк.
    const QString tail = QStringLiteral("int value19999 = 19999;");
    QString edited = base;
    QVERIFY(edited.contains(tail));
    edited.replace(tail, QStringLiteral("int value19999 = 7;"));
    QVERIFY(edited != base);
    timer.restart();
    const QVector<Ast::Token> incremental = session.tokens(QStringLiteral("cpp"), edited);
    const qint64 editMs = timer.elapsed();

    QVERIFY(sameTokens(incremental, Ast::tokens(QStringLiteral("cpp"), edited)));
    qInfo("[INFO] AST lines=%d full=%dms edit=%dms", lines, int(fullMs), int(editMs));
    QVERIFY2(editMs * 2 < fullMs,
             qPrintable(QStringLiteral("правка в хвосте %1 мс против полного разбора %2 мс")
                            .arg(editMs)
                            .arg(fullMs)));
}


// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestRuleHighlight(int argc, char **argv)
{
    TestRuleHighlight test;
    return QTest::qExec(&test, argc, argv);
}

int runTestSemanticHighlight(int argc, char **argv)
{
    TestSemanticHighlight test;
    return QTest::qExec(&test, argc, argv);
}

int runTestDiagnosticUnderline(int argc, char **argv)
{
    TestDiagnosticUnderline test;
    return QTest::qExec(&test, argc, argv);
}

int runTestAstHighlight(int argc, char **argv)
{
    TestAstHighlight test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "HighlightTests.moc"
