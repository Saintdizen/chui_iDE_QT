#include "ai/Markdown.h"

#include "editor/SyntaxColors.h"

#include <QRegularExpression>
#include <QRegularExpressionMatch>
#include <QSet>
#include <QStringList>
#include <QVariantMap>

namespace {

// Инлайн-код в абзаце: моноширинный шрифт и подложка. Цвет захардкожен,
// потому что html собирается здесь, до QML, а тема у приложения одна.
constexpr auto kInlineCodeStyle =
    "font-family:'JetBrains Mono'; background-color:#333338; color:#e6e6e6";

// Управляющие символы-обёртки токена, в который прячется инлайн-код: пока код
// в токене, звёздочки и подчёркивания внутри `QString::arg` не считаются
// разметкой. Из текста модели они вычищаются в escape(): иначе ответ с
// «\x011\x02» подменился бы чужим code-span’ом или пропал бы вовсе.
const QChar kTokenOpen = QLatin1Char('\x01');
const QChar kTokenClose = QLatin1Char('\x02');

bool isHtmlSpecial(QChar ch)
{
    return ch == QLatin1Char('&') || ch == QLatin1Char('<') || ch == QLatin1Char('>') ||
           ch == QLatin1Char('"') || ch == kTokenOpen || ch == kTokenClose;
}

// Прогонами, а не по символу: append(QChar) на каждый знак — это проверка
// ёмкости и запись двух байт ради каждого символа ответа модели. Текст без
// спецсимволов возвращается как есть (QString общий на ссылке), замены —
// обычно единицы на абзац.
QString escape(const QString &text)
{
    int plainFrom = 0;
    while (plainFrom < text.size() && !isHtmlSpecial(text.at(plainFrom)))
        ++plainFrom;
    if (plainFrom == text.size())
        return text;

    QString out;
    out.reserve(text.size() + text.size() / 8);
    // Прогон до первого спецсимвола: цикл ниже начинается с него же, а без
    // этой строки начало абзаца терялось целиком.
    out += QStringView(text).left(plainFrom);
    for (int i = plainFrom; i < text.size();) {
        if (!isHtmlSpecial(text.at(i))) {
            ++i;
            continue;
        }
        if (i > plainFrom)
            out += QStringView(text).mid(plainFrom, i - plainFrom);
        switch (text.at(i).unicode()) {
        case '&': out += QLatin1String("&amp;"); break;
        case '<': out += QLatin1String("&lt;"); break;
        case '>': out += QLatin1String("&gt;"); break;
        case 0x01:
        case 0x02: break; // обёртки токена — не текст
        default: out += QLatin1String("&quot;"); break;
        }
        plainFrom = ++i;
    }
    if (plainFrom < text.size())
        out += QStringView(text).mid(plainFrom);
    return out;
}

QString codeSpan(const QString &escapedCode)
{
    return QStringLiteral("<span style=\"%1\">%2</span>")
        .arg(QLatin1String(kInlineCodeStyle), escapedCode);
}

// ── подсветка кода в блоках ``` ────────────────────────────────────────────
// Цвета — общие с подсветкой редактора (src/editor/SyntaxColors.h): один
// набор на C++-правила, дерево разбора и разбор ответа модели.
constexpr auto kKeywordColor = SyntaxColors::keyword;
constexpr auto kStringColor = SyntaxColors::string;
constexpr auto kNumberColor = SyntaxColors::number;
constexpr auto kCommentColor = SyntaxColors::comment;
constexpr auto kPreprocessorColor = SyntaxColors::preprocessor;

enum class CommentStyle { Slash, Hash, Dash, None };

CommentStyle commentStyleFor(const QString &lang)
{
    static const QSet<QString> hash{QStringLiteral("py"),      QStringLiteral("python"),
                                    QStringLiteral("sh"),      QStringLiteral("bash"),
                                    QStringLiteral("zsh"),     QStringLiteral("yaml"),
                                    QStringLiteral("yml"),     QStringLiteral("toml"),
                                    QStringLiteral("ini"),     QStringLiteral("conf"),
                                    QStringLiteral("r"),       QStringLiteral("rb"),
                                    QStringLiteral("ruby"),    QStringLiteral("perl"),
                                    QStringLiteral("make"),    QStringLiteral("dockerfile"),
                                    QStringLiteral("ps1"),     QStringLiteral("powershell")};
    static const QSet<QString> dash{QStringLiteral("sql"), QStringLiteral("lua"),
                                    QStringLiteral("hs"),  QStringLiteral("haskell")};
    static const QSet<QString> none{QStringLiteral("json")};
    if (none.contains(lang))
        return CommentStyle::None;
    if (hash.contains(lang))
        return CommentStyle::Hash;
    if (dash.contains(lang))
        return CommentStyle::Dash;
    return CommentStyle::Slash;
}

// Наборы намеренно короткие: цель — читаемость блока, а не парсер. Незнакомый
// язык получает C-семейство, это безопасный вариант по умолчанию.
QSet<QString> keywordsFor(const QString &lang)
{
    static const QSet<QString> script{
        QStringLiteral("def"),    QStringLiteral("class"),  QStringLiteral("import"),
        QStringLiteral("from"),   QStringLiteral("as"),     QStringLiteral("return"),
        QStringLiteral("if"),     QStringLiteral("elif"),   QStringLiteral("else"),
        QStringLiteral("for"),    QStringLiteral("while"),  QStringLiteral("in"),
        QStringLiteral("is"),     QStringLiteral("not"),    QStringLiteral("and"),
        QStringLiteral("or"),     QStringLiteral("None"),   QStringLiteral("True"),
        QStringLiteral("False"),  QStringLiteral("try"),    QStringLiteral("except"),
        QStringLiteral("finally"), QStringLiteral("with"),  QStringLiteral("lambda"),
        QStringLiteral("pass"),   QStringLiteral("raise"),  QStringLiteral("yield"),
        QStringLiteral("global"), QStringLiteral("print")};
    static const QSet<QString> shell{
        QStringLiteral("if"),     QStringLiteral("then"),   QStringLiteral("else"),
        QStringLiteral("elif"),   QStringLiteral("fi"),     QStringLiteral("for"),
        QStringLiteral("in"),     QStringLiteral("do"),     QStringLiteral("done"),
        QStringLiteral("case"),   QStringLiteral("esac"),   QStringLiteral("while"),
        QStringLiteral("return"), QStringLiteral("local"),  QStringLiteral("export"),
        QStringLiteral("function"), QStringLiteral("echo"), QStringLiteral("sudo"),
        QStringLiteral("cd"),     QStringLiteral("rm"),     QStringLiteral("mv"),
        QStringLiteral("cp"),     QStringLiteral("mkdir"),  QStringLiteral("git")};
    static const QSet<QString> cfamily{
        QStringLiteral("if"),        QStringLiteral("else"),      QStringLiteral("for"),
        QStringLiteral("while"),     QStringLiteral("do"),        QStringLiteral("switch"),
        QStringLiteral("case"),      QStringLiteral("default"),   QStringLiteral("break"),
        QStringLiteral("continue"),  QStringLiteral("return"),    QStringLiteral("new"),
        QStringLiteral("delete"),    QStringLiteral("class"),     QStringLiteral("struct"),
        QStringLiteral("enum"),      QStringLiteral("public"),    QStringLiteral("private"),
        QStringLiteral("protected"), QStringLiteral("static"),    QStringLiteral("const"),
        QStringLiteral("void"),      QStringLiteral("int"),       QStringLiteral("bool"),
        QStringLiteral("float"),     QStringLiteral("double"),    QStringLiteral("char"),
        QStringLiteral("auto"),      QStringLiteral("true"),      QStringLiteral("false"),
        QStringLiteral("nullptr"),   QStringLiteral("null"),      QStringLiteral("undefined"),
        QStringLiteral("import"),    QStringLiteral("from"),      QStringLiteral("function"),
        QStringLiteral("let"),       QStringLiteral("var"),       QStringLiteral("try"),
        QStringLiteral("catch"),     QStringLiteral("finally"),   QStringLiteral("throw"),
        QStringLiteral("this"),      QStringLiteral("self"),      QStringLiteral("def"),
        QStringLiteral("property"),  QStringLiteral("readonly"),  QStringLiteral("signal"),
        QStringLiteral("pragma"),    QStringLiteral("required"),  QStringLiteral("alias")};

    if (lang == QLatin1String("py") || lang == QLatin1String("python")
        || lang == QLatin1String("rb") || lang == QLatin1String("ruby"))
        return script;
    if (lang == QLatin1String("sh") || lang == QLatin1String("bash")
        || lang == QLatin1String("zsh") || lang == QLatin1String("shell"))
        return shell;
    return cfamily;
}

// <br/> (у блока rich text своего переноса нет).
// Прогонами: прежний вариант звал escape(QString(ch)) на каждый обычный
// символ — временный QString и аллокация на знак, то есть на блок кода в
// сотни строк сотни выделений памяти.
QString codeEscape(const QString &text)
{
    QString out;
    out.reserve(text.size() * 2);
    int plainFrom = 0;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        const bool space =
            ch == QLatin1Char(' ') || ch == QLatin1Char('\t') || ch == QLatin1Char('\n');
        if (!space && !isHtmlSpecial(ch))
            continue;
        if (i > plainFrom)
            out += QStringView(text).mid(plainFrom, i - plainFrom);
        switch (ch.unicode()) {
        case ' ': out += QLatin1String("&nbsp;"); break;
        case '\t': out += QLatin1String("&nbsp;&nbsp;&nbsp;&nbsp;"); break;
        case '\n': out += QLatin1String("<br/>"); break;
        case '&': out += QLatin1String("&amp;"); break;
        case '<': out += QLatin1String("&lt;"); break;
        case '>': out += QLatin1String("&gt;"); break;
        default: out += QLatin1String("&quot;"); break;
        }
        plainFrom = i + 1;
    }
    if (plainFrom < text.size())
        out += QStringView(text).mid(plainFrom);
    return out;
}

QString highlightCode(const QString &code, const QString &lang)
{
    const CommentStyle comments = commentStyleFor(lang);
    const QSet<QString> keywords = keywordsFor(lang);
    const int size = code.size();

    QString out;
    out.reserve(code.size() * 2);
    const auto span = [&out](const char *color, const QString &body) {
        out += QStringLiteral("<span style=\"color:%1\">%2</span>")
                   .arg(QLatin1String(color), body);
    };

    int i = 0;
    while (i < size) {
        const QChar ch = code.at(i);
        const QChar next = i + 1 < size ? code.at(i + 1) : QChar();

        // Комментарии: // для C-семейства, # для скриптов, -- для SQL/Lua.
        // Блочный /* … */ подсвечиваем до закрытия, но не через строки.
        const bool lineComment = (comments == CommentStyle::Slash && ch == QLatin1Char('/')
                                  && next == QLatin1Char('/'))
                                 || (comments == CommentStyle::Hash && ch == QLatin1Char('#'))
                                 || (comments == CommentStyle::Dash && ch == QLatin1Char('-')
                                     && next == QLatin1Char('-'));
        const bool blockComment = comments == CommentStyle::Slash && ch == QLatin1Char('/')
                                  && next == QLatin1Char('*');
        if (lineComment || blockComment) {
            int end = code.indexOf(QLatin1Char('\n'), i);
            if (end < 0)
                end = size;
            if (blockComment) {
                const int close = code.indexOf(QLatin1String("*/"), i + 2);
                if (close >= 0 && close + 2 < end)
                    end = close + 2;
            }
            span(kCommentColor, codeEscape(code.mid(i, end - i)));
            i = end;
            continue;
        }

        // Директива препроцессора в C-семействе красится как в редакторе.
        if (comments == CommentStyle::Slash && ch == QLatin1Char('#')) {
            int end = code.indexOf(QLatin1Char('\n'), i);
            if (end < 0)
                end = size;
            span(kPreprocessorColor, codeEscape(code.mid(i, end - i)));
            i = end;
            continue;
        }

        // Строка: кавычки любого вида, escape-последовательности внутри.
        if (ch == QLatin1Char('"') || ch == QLatin1Char('\'') || ch == QLatin1Char('`')) {
            int end = i + 1;
            while (end < size && code.at(end) != ch && code.at(end) != QLatin1Char('\n')) {
                if (code.at(end) == QLatin1Char('\\') && end + 1 < size)
                    ++end;
                ++end;
            }
            if (end < size && code.at(end) == ch)
                ++end;
            span(kStringColor, codeEscape(code.mid(i, end - i)));
            i = end;
            continue;
        }

        // Число: 42, 3.14, 0x20, 1_000. Точка без цифры после неё — не число.
        if (ch.isDigit()) {
            int end = i;
            while (end < size) {
                const QChar c = code.at(end);
                if (c.isLetterOrNumber() || c == QLatin1Char('_'))
                    ++end;
                else if (c == QLatin1Char('.') && end + 1 < size && code.at(end + 1).isDigit())
                    ++end;
                else
                    break;
            }
            span(kNumberColor, codeEscape(code.mid(i, end - i)));
            i = end;
            continue;
        }

        // Идентификатор: ключевые слова набираем полужирным, как в редакторе.
        if (ch.isLetter() || ch == QLatin1Char('_')) {
            int end = i;
            while (end < size
                   && (code.at(end).isLetterOrNumber() || code.at(end) == QLatin1Char('_')))
                ++end;
            const QString word = code.mid(i, end - i);
            if (keywords.contains(word))
                out += QStringLiteral("<span style=\"color:%1\"><b>%2</b></span>")
                           .arg(QLatin1String(kKeywordColor), codeEscape(word));
            else
                out += codeEscape(word);
            i = end;
            continue;
        }

        out += codeEscape(QString(ch));
        ++i;
    }
    return out;
}

// ── таблицы ───────────────────────────────────────────────────────────────
// Разделитель под шапкой: |---|:---:|---:|. Колонка — не меньше одного
// дефиса, палки по краям необязательны, двоеточия задают выравнивание.
const QRegularExpression &tableDelimRe()
{
    static const QRegularExpression re(
        QStringLiteral("^\\s*\\|?\\s*:?-+:?\\s*(?:\\|\\s*:?-+:?\\s*)*\\|?\\s*$"));
    return re;
}

// Есть ли в строке палка-разделитель. Палка внутри `кода` — это текст
// ячейки, а не граница: «| a `x|y` | b |» — две колонки, не три.
bool hasCellSeparator(const QString &line)
{
    bool inCode = false;
    for (const QChar ch : line) {
        if (ch == QLatin1Char('`'))
            inCode = !inCode;
        else if (ch == QLatin1Char('|') && !inCode)
            return true;
    }
    return false;
}

// Ячейки строки таблицы. Экранированная \| — это палка в тексте.
QStringList splitTableRow(const QString &line)
{
    QString body = line.trimmed();
    if (body.startsWith(QLatin1Char('|')))
        body.remove(0, 1);
    if (body.endsWith(QLatin1Char('|')))
        body.chop(1);

    QStringList cells;
    QString cell;
    bool inCode = false;
    for (int i = 0; i < body.size(); ++i) {
        const QChar ch = body.at(i);
        if (ch == QLatin1Char('\\') && i + 1 < body.size()
            && body.at(i + 1) == QLatin1Char('|')) {
            cell += QLatin1Char('|');
            ++i;
        } else if (ch == QLatin1Char('`')) {
            inCode = !inCode;
            cell += ch;
        } else if (ch == QLatin1Char('|') && !inCode) {
            cells.append(cell.trimmed());
            cell.clear();
        } else {
            cell += ch;
        }
    }
    cells.append(cell.trimmed());
    return cells;
}

// Длина ячейки без маркеров разметки: по ней колонки делят ширину ленты.
int cellLength(const QString &cell)
{
    int length = 0;
    for (const QChar ch : cell) {
        if (ch == QLatin1Char('*') || ch == QLatin1Char('_') || ch == QLatin1Char('`'))
            continue;
        ++length;
    }
    return length;
}

} // namespace

QString Markdown::inlineHtml(const QString &text)
{
    // 1. Экранируем целиком: ответ модели — данные, а не разметка.
    QString out = escape(text);

    // 2. Инлайн-код вынимаем в токены, чтобы * и _ внутри `QString::arg`
    //    не превращались в курсив.
    QStringList snippets;
    static const QRegularExpression codeRe(QStringLiteral("`([^`\n]+)`"));
    int from = 0;
    for (;;) {
        const QRegularExpressionMatch match = codeRe.match(out, from);
        if (!match.hasMatch())
            break;
        snippets.append(codeSpan(match.captured(1)));
        const QString token = kTokenOpen + QString::number(snippets.size() - 1) + kTokenClose;
        out.replace(match.capturedStart(), match.capturedLength(), token);
        from = int(match.capturedStart() + token.size());
    }

    // 3. Парные выделения. Порядок важен: сначала **жирный**, потом *курсив*.
    static const QRegularExpression boldRe(QStringLiteral("\\*\\*(?=\\S)(.+?)\\*\\*"));
    out.replace(boldRe, QStringLiteral("<b>\\1</b>"));
    static const QRegularExpression boldScoreRe(
        QStringLiteral("(?<![\\w_])__(?=\\S)(.+?)__(?![\\w_])"));
    out.replace(boldScoreRe, QStringLiteral("<b>\\1</b>"));
    static const QRegularExpression strikeRe(QStringLiteral("~~(?=\\S)(.+?)~~"));
    out.replace(strikeRe, QStringLiteral("<s>\\1</s>"));
    // Одиночная * внутри слова (a*b) — умножение, а не курсив.
    static const QRegularExpression italicRe(
        QStringLiteral("(?<![\\w*])\\*(?=\\S)([^*]+)\\*(?![\\w*])"));
    out.replace(italicRe, QStringLiteral("<i>\\1</i>"));
    // snake_case_name курсивом не становится: внутри слова _ не разметка.
    static const QRegularExpression italicScoreRe(
        QStringLiteral("(?<![\\w_])_(?=\\S)([^_]+)_(?![\\w_])"));
    out.replace(italicScoreRe, QStringLiteral("<i>\\1</i>"));

    // 4. Ссылки: адрес уже экранирован, кавычки в href безопасны.
    static const QRegularExpression linkRe(
        QStringLiteral("\\[([^\\]]*)\\]\\((https?://[^)\\s]+)\\)"));
    out.replace(linkRe, QStringLiteral("<a href=\"\\2\">\\1</a>"));

    // 5. Возвращаем код на место готовыми фрагментами (экранированы на шаге 1).
    static const QRegularExpression tokenRe(QStringLiteral("\x01(\\d+)\x02"));
    from = 0;
    for (;;) {
        const QRegularExpressionMatch match = tokenRe.match(out, from);
        if (!match.hasMatch())
            break;
        bool ok = false;
        const int index = match.captured(1).toInt(&ok);
        const QString snippet = ok && index >= 0 && index < snippets.size() ? snippets.at(index)
                                                                           : QString();
        out.replace(match.capturedStart(), match.capturedLength(), snippet);
        from = int(match.capturedStart() + snippet.size());
    }
    return out;
}

QVariantList Markdown::blocks(const QString &markdown)
{
    QVariantList out;
    const QStringList lines = markdown.split(QLatin1Char('\n'));

    static const QRegularExpression fenceRe(QStringLiteral("^\\s*(`{3,}|~{3,})\\s*([^`\\s]*)"));
    static const QRegularExpression headingRe(QStringLiteral("^\\s{0,3}(#{1,6})\\s+(.*)$"));
    static const QRegularExpression ruleRe(QStringLiteral("^\\s{0,3}([-*_])(?:\\s*\\1){2,}\\s*$"));
    static const QRegularExpression itemRe(QStringLiteral("^(\\s*)([-*+]|\\d{1,9}[.)])\\s+(.*)$"));
    static const QRegularExpression taskRe(QStringLiteral("^\\[([ xX])\\]\\s+(.*)$"));

    // Накопитель абзаца: строки до пустой/структурной сливаются через пробел.
    QString paragraph;
    // Была ли перед текущей строкой пустая. Нужно продолжению пункта
    // списка: после пустой строки текст у левого края — уже не он.
    bool afterBlank = true;
    const auto flush = [&out, &paragraph]() {
        const QString body = paragraph.trimmed();
        paragraph.clear();
        if (body.isEmpty())
            return;
        out.append(QVariantMap{{QStringLiteral("kind"), QStringLiteral("text")},
                               {QStringLiteral("html"), inlineHtml(body)}});
    };

    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines.at(i);
        const QString trimmed = line.trimmed();
        const bool blankBefore = afterBlank;
        afterBlank = false;

        // Блок кода: до закрывающего забора содержимое берём как есть, без разметки.
        const QRegularExpressionMatch fence = fenceRe.match(line);
        if (fence.hasMatch()) {
            flush();
            const QString mark = fence.captured(1);
            QString code;
            for (++i; i < lines.size(); ++i) {
                if (lines.at(i).trimmed().startsWith(mark))
                    break;
                code += lines.at(i);
                code += QLatin1Char('\n');
            }
            if (code.endsWith(QLatin1Char('\n')))
                code.chop(1);
            out.append(QVariantMap{{QStringLiteral("kind"), QStringLiteral("code")},
                                   {QStringLiteral("lang"), fence.captured(2)},
                                   {QStringLiteral("text"), code},
                                   {QStringLiteral("html"),
                                    highlightCode(code, fence.captured(2).toLower())}});
            continue;
        }

        if (trimmed.isEmpty()) {
            flush();
            afterBlank = true;
            continue;
        }

        // Разделитель проверяем раньше списка: «---» — это ещё и пункт списка.
        if (ruleRe.match(line).hasMatch()) {
            flush();
            out.append(QVariantMap{{QStringLiteral("kind"), QStringLiteral("rule")}});
            continue;
        }

        const QRegularExpressionMatch heading = headingRe.match(line);
        if (heading.hasMatch()) {
            flush();
            out.append(QVariantMap{
                {QStringLiteral("kind"), QStringLiteral("heading")},
                {QStringLiteral("level"), int(heading.captured(1).size())},
                {QStringLiteral("html"), inlineHtml(heading.captured(2).trimmed())}});
            continue;
        }

        // Цитата: подряд идущие строки с «>», у каждой срезаем «> ».
        if (trimmed.startsWith(QLatin1Char('>'))) {
            flush();
            QStringList quoted;
            for (; i < lines.size(); ++i) {
                const QString &inner = lines.at(i);
                if (!inner.trimmed().startsWith(QLatin1Char('>')))
                    break;
                QString body = inner.mid(int(inner.indexOf(QLatin1Char('>'))) + 1);
                if (body.startsWith(QLatin1Char(' ')))
                    body.remove(0, 1);
                quoted.append(body.trimmed());
            }
            --i; // внешний цикл вернётся на первую строку после цитаты
            // Строки цитаты идут через <br>: QML-текст не рендерит сырые \n.
            QStringList escaped;
            escaped.reserve(quoted.size());
            for (const QString &line : quoted)
                escaped.append(inlineHtml(line.trimmed()));
            out.append(QVariantMap{
                {QStringLiteral("kind"), QStringLiteral("quote")},
                {QStringLiteral("html"), escaped.join(QStringLiteral("<br>"))}});
            continue;
        }

        // Таблица: шапка с палками, следом разделитель |---|:---| и строки
        // до пустой. Число колонок задаёт шапка: разделитель с другим числом
        // ячеек — это уже не таблица (например, «a | b» и «---»).
        if (hasCellSeparator(line) && i + 1 < lines.size()
            && tableDelimRe().match(lines.at(i + 1)).hasMatch()) {
            const QStringList headCells = splitTableRow(line);
            const QStringList delimCells = splitTableRow(lines.at(i + 1));
            if (!headCells.isEmpty() && headCells.size() == delimCells.size()) {
                flush();
                const int columns = headCells.size();

                // Строки таблицы забираем подряд, пока они похожи на строки
                // таблицы: пустая строка или текст без палок её закрывают.
                QList<QStringList> body;
                int next = i + 2;
                for (; next < lines.size(); ++next) {
                    const QString &rowLine = lines.at(next);
                    if (rowLine.trimmed().isEmpty() || !hasCellSeparator(rowLine))
                        break;
                    body.append(splitTableRow(rowLine));
                }

                // Ячейки собираем до HTML: по тексту считается ширина колонки.
                // Веса относительные: длинная колонка получает больше места,
                // но ни одна не сжимается меньше трёх символов.
                QVariantList widths;
                for (int c = 0; c < columns; ++c) {
                    int length = qMax(3, cellLength(headCells.at(c)));
                    for (const QStringList &row : body)
                        length = qMax(length, cellLength(c < row.size() ? row.at(c) : QString()));
                    widths.append(qMin(24, length));
                }

                QVariantList header;
                header.reserve(columns);
                for (const QString &cell : headCells)
                    header.append(inlineHtml(cell));

                QVariantList rows;
                rows.reserve(body.size());
                for (const QStringList &cells : body) {
                    QVariantList row;
                    row.reserve(columns);
                    for (int c = 0; c < columns; ++c)
                        row.append(inlineHtml(c < cells.size() ? cells.at(c) : QString()));
                    // fromValue, а не append(row): QList<QVariant> принял бы
                    // вложенный список за готовый QVariant и строка таблицы
                    // распалась бы на отдельные ячейки.
                    rows.append(QVariant::fromValue(row));
                }

                // Выравнивание из двоеточий разделителя: 0 — влево, 1 — центр,
                // 2 — вправо. Делегат в QML переводит это в Text.Align*.
                QVariantList aligns;
                aligns.reserve(columns);
                for (const QString &cell : delimCells) {
                    const bool left = cell.startsWith(QLatin1Char(':'));
                    const bool right = cell.endsWith(QLatin1Char(':'));
                    aligns.append(left && right ? 1 : (right ? 2 : 0));
                }

                out.append(QVariantMap{{QStringLiteral("kind"), QStringLiteral("table")},
                                       {QStringLiteral("header"), header},
                                       {QStringLiteral("rows"), rows},
                                       {QStringLiteral("aligns"), aligns},
                                       {QStringLiteral("widths"), widths}});
                i = next - 1;
                continue;
            }
        }

        const QRegularExpressionMatch item = itemRe.match(line);
        if (item.hasMatch()) {
            flush();
            // Маркер нумерованного списка оставляем как в тексте, для
            // маркированного рисуем точку; глубина — по отступу, максимум 3.
            const bool ordered = item.captured(2).at(0).isDigit();
            // Задача из чек-листа: «- [ ] текст» / «- [x] текст» —
            // маркер рисуем рамкой, состояние храним отдельно.
            const QRegularExpressionMatch task = taskRe.match(item.captured(3));
            QVariantMap entry{{QStringLiteral("kind"), QStringLiteral("item")},
                              {QStringLiteral("depth"), qMin(3, int(item.captured(1).size() / 2))}};
            if (task.hasMatch()) {
                const bool done = task.captured(1) != QLatin1String(" ");
                entry.insert(QStringLiteral("marker"), done ? QStringLiteral("\u2611") : QStringLiteral("\u2610"));
                entry.insert(QStringLiteral("done"), done);
                entry.insert(QStringLiteral("html"), inlineHtml(task.captured(2)));
            } else {
                entry.insert(QStringLiteral("marker"), ordered ? item.captured(2) : QStringLiteral("\u2022"));
                entry.insert(QStringLiteral("html"), inlineHtml(item.captured(3)));
            }
            out.append(entry);
            continue;
        }

        // Продолжение пункта списка: строка с отступом сразу после «- текст» —
        // это ещё текст того же пункта (мягкий перенос — пробел), а не новый
        // абзац у левого края. Пустая строка между ними его отрывает.
        if (paragraph.isEmpty() && !blankBefore && !out.isEmpty()
            && (line.startsWith(QLatin1Char(' ')) || line.startsWith(QLatin1Char('\t')))
            && out.constLast().toMap().value(QStringLiteral("kind")).toString()
                   == QLatin1String("item")) {
            QVariantMap entry = out.last().toMap();
            entry.insert(QStringLiteral("html"),
                         entry.value(QStringLiteral("html")).toString() + QLatin1Char(' ')
                             + inlineHtml(trimmed));
            out.last() = entry;
            continue;
        }

        // Абзац: мягкий перенос в CommonMark — пробел.
        if (!paragraph.isEmpty())
            paragraph += QLatin1Char(' ');
        paragraph += trimmed;
    }
    flush();
    return out;
}
