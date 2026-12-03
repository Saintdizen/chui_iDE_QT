#include "ai/ChatController.h"

#include "ai/Markdown.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include <QProcess>
#include <QProcessEnvironment>
#include <QThreadPool>
#include <QRegularExpression>
#include <QTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

#ifdef Q_OS_UNIX
#include <csignal>
#include <unistd.h>
#endif

namespace {
// Больше контекста модели всё равно не влезет в окно, а запрос станет дорогим.
constexpr int kContextLimit = 20000;
constexpr int kHistoryLimit = 20;
// Потолок одного файла контекста (вложение, упоминание): мегабайтный лог
// не должен превратить вопрос в дорогой запрос. Режем по байтам ДО декодирования.
constexpr qsizetype kContextFileLimit = 256 * 1024;

// Содержимое файла контекста. Ошибки чтения не всплывают в ленту: файл мог
// исчезнуть между выбором в композере и отправкой — тогда он просто не едет.
QString readContextFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromUtf8(file.read(kContextFileLimit));
}

// Команды композера. Список — единственный источник правды: QML показывает
// подсказку, C++ проверяет ключ и добавляет инструкцию к system.
const QStringList &composerCommands()
{
    static const QStringList keys = {
        QStringLiteral("/explain"), QStringLiteral("/fix"), QStringLiteral("/tests"),
        QStringLiteral("/review"), QStringLiteral("/plan")
    };
    return keys;
}

QString normalizeCommand(const QString &command)
{
    const QString key = command.trimmed().toLower();
    return composerCommands().contains(key) ? key : QString();
}

QString commandInstruction(const QString &command)
{
    if (command == QLatin1String("/explain"))
        return QStringLiteral("Команда /explain: объясни запрошенный код — что делает, "
                              "как устроен, где риски. Файлы не меняй.");
    if (command == QLatin1String("/fix"))
        return QStringLiteral("Команда /fix: найди причину ошибки, коротко назови её и "
                              "покажи правку — в режиме агента внеси её инструментами.");
    if (command == QLatin1String("/tests"))
        return QStringLiteral("Команда /tests: предложи или добавь тесты, которые "
                              "проверяют изменение; назови, что именно они ловят.");
    if (command == QLatin1String("/review"))
        return QStringLiteral("Команда /review: ревью кода — баги, краевые случаи, стиль. "
                              "Правки не вноси.");
    if (command == QLatin1String("/plan"))
        return QStringLiteral("Команда /plan: сначала план шагами, без правок, и жди согласия.");
    return QString();
}
constexpr auto kDefaultBaseUrl = "https://api.deepseek.com";
// Потолок вывода команды в памяти: модели всё равно уйдёт не больше 12 КБ,
// а `yes` или `cat` мегабайтного лога не должны съесть память IDE.
constexpr qsizetype kMaxCommandBytes = 256 * 1024;
// Сколько вывода инструмента уходит модели, а сколько показываем в карточке.
constexpr int kToolClipLimit = 12000;
constexpr int kToolFeedLimit = 4000;
constexpr int kToolFeedLines = 120;
constexpr int kToolSummaryLimit = 72;
// Частичное чтение — правило, а не пожелание: без start_line/end_line файл
// читается целиком только до этого порога, иначе инструмент просит диапазон.
constexpr int kReadWholeFileLimit = 600;
// Скелет файла: сколько сигнатур максимум уходит модели и какой длины строка.
constexpr int kSkeletonMaxLines = 150;
constexpr int kSkeletonLineLimit = 160;
// Карточка ask_user: сколько вариантов показываем кнопками, какой длины
// может быть вариант и ответ. Модель иногда присылает «целый абзац» — это
// уже не кнопка, поэтому режем.
constexpr int kPromptOptionCount = 6;
constexpr int kPromptOptionLimit = 80;
constexpr int kPromptAnswerLimit = 2000;
// Порог «дёшево разобрать на месте». Markdown::blocks пробегает текст
// посимвольно и с подсветкой кода, для короткой строки это микросекунды —
// зато лента не мигает сырым текстом. Всё, что длиннее, уходит в пул агента.
constexpr int kSyncMarkdownLimit = 1024;
// Команда: дефолтный таймаут и потолок, который просит сама модель.
constexpr int kCommandDefaultTimeoutMs = 60000;
constexpr int kCommandMaxTimeoutMs = 120000;

// Подсказка по коду ответа DeepSeek: 401 — ключ, 402 — баланс, 429 — лимит и т.д.
QString statusHint(int status)
{
    switch (status) {
    case 400:
        return QStringLiteral("400 — неверный формат запроса");
    case 401:
        return QStringLiteral("401 — ключ не принят");
    case 402:
        return QStringLiteral("402 — кончился баланс");
    case 422:
        return QStringLiteral("422 — неверные параметры");
    case 429:
        return QStringLiteral("429 — лимит запросов");
    case 500:
        return QStringLiteral("500 — сбой сервиса");
    case 503:
        return QStringLiteral("503 — сервис перегружен");
    default:
        return QStringLiteral("ошибка запроса");
    }
}

// Окружение дочернего процесса — без секретов IDE. Это гигиена, а не граница
// безопасности: файловая система и сеть всё равно доступны команде целиком,
// поэтому ключи, токены и сессии вычищаем заранее, а не надеемся на фильтры строк.
QProcessEnvironment commandEnvironment()
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    static const QStringList secretHints{
        QStringLiteral("KEY"),      QStringLiteral("TOKEN"),  QStringLiteral("SECRET"),
        QStringLiteral("PASSWORD"), QStringLiteral("PASSWD"), QStringLiteral("CREDENTIAL"),
        QStringLiteral("SESSION"),  QStringLiteral("COOKIE"), QStringLiteral("AUTH")};
    const QStringList keys = env.keys();
    for (const QString &key : keys) {
        const QString upper = key.toUpper();
        bool secret = upper.startsWith(QLatin1String("CHUI_"))
                      || upper.startsWith(QLatin1String("DEEPSEEK_"));
        for (const QString &hint : secretHints) {
            if (upper.contains(hint)) {
                secret = true;
                break;
            }
        }
        if (secret)
            env.remove(key);
    }
    // Без LANG компилятор и git пишут в вывод локализованный мусор.
    if (!env.contains(QLatin1String("LANG")))
        env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
    return env;
}

// Обрезка длинных ответов инструмента: модель не должна получать мегабайты.
QString clip(const QString &text, int limit)
{
    return text.size() > limit ? text.left(limit) + QStringLiteral("\n… ответ обрезан") : text;
}

bool isNoisyDir(const QString &dirPath)
{
    static const QStringList skip{QStringLiteral("/.git"), QStringLiteral("/build"),
                                  QStringLiteral("/.cache")};
    for (const QString &part : skip) {
        if (dirPath.contains(part))
            return true;
    }
    return false;
}

// Путь внутри корня проекта или пустая строка: агент не выходит за корень,
// даже если модель попросит «../../etc/passwd» или абсолютный путь.
QString resolveInProject(const QString &root, const QString &path, bool *ok)
{
    const QString cleanRoot = QDir(root).absolutePath();
    QString relative = path.trimmed();
    if (relative.startsWith(QLatin1Char('/')))
        relative = QDir(cleanRoot).relativeFilePath(relative);
    const QString absolute = QDir::cleanPath(QDir(cleanRoot).absoluteFilePath(relative));
    const bool inside = absolute == cleanRoot || absolute.startsWith(cleanRoot + QLatin1Char('/'));
    if (ok)
        *ok = inside;
    return inside ? absolute : QString();
}

// Вывод инструмента, который считается ошибкой: карточка красит шапку,
// а модель получает текст, чтобы поправить аргументы следующего вызова.
bool looksLikeToolError(const QString &output)
{
    static const QStringList prefixes{
        QStringLiteral("инструменты недоступны"), QStringLiteral("путь вне проекта"),
        QStringLiteral("нет такого"),             QStringLiteral("не открылся"),
        QStringLiteral("не найдено"),             QStringLiteral("неизвестный инструмент"),
        QStringLiteral("фрагмент встречается"),
        QStringLiteral("запись запрещена"),       QStringLiteral("не создался каталог"),
        QStringLiteral("не записался"),           QStringLiteral("запись "),
        QStringLiteral("пустой "),                QStringLiteral("пустая команда"),
        QStringLiteral("запуск команд запрещён"),
        QStringLiteral("команды с повышением прав")};
    for (const QString &prefix : prefixes) {
        if (output.startsWith(prefix))
            return true;
    }
    return false;
}

// Снимок состояния для рабочего потока: сама задача не имеет права читать
// поля контроллера, пока UI-поток их меняет.
struct ToolContext
{
    QString root;
    QString access;
};

struct ToolOutcome
{
    QString output;    // сырой вывод — уйдёт модели (обрезанный)
    ChatController::ToolFeed feed; // готовый к показу вывод
    bool ok = true;
};

int indentWidth(const QString &line)
{
    int width = 0;
    for (const QChar c : line) {
        if (c == QLatin1Char(' '))
            ++width;
        else if (c == QLatin1Char('\t'))
            width += 4;
        else
            break;
    }
    return width;
}

bool startsWithOneOf(const QString &text, const QStringList &prefixes)
{
    for (const QString &prefix : prefixes) {
        if (text.startsWith(prefix))
            return true;
    }
    return false;
}

// Ветки и вызовы внутри тел функций: в скелет они не нужны, хотя тоже
// заканчиваются на «{» и содержат «(».
bool isControlFlow(const QString &trimmed)
{
    static const QStringList words{QStringLiteral("if "),      QStringLiteral("if("),
                                   QStringLiteral("for "),     QStringLiteral("for("),
                                   QStringLiteral("while "),   QStringLiteral("while("),
                                   QStringLiteral("switch "),  QStringLiteral("switch("),
                                   QStringLiteral("catch "),   QStringLiteral("catch("),
                                   QStringLiteral("else"),     QStringLiteral("do "),
                                   QStringLiteral("return "),  QStringLiteral("case "),
                                   QStringLiteral("throw "),   QStringLiteral("new "),
                                   QStringLiteral("delete "),  QStringLiteral("emit "),
                                   QStringLiteral("using namespace")};
    return startsWithOneOf(trimmed, words);
}

// Строка-сигнатура для скелета. Язык берётся по расширению: полноценный
// разбор требует tree-sitter (см. TASKS.md), а эвристики хватает, чтобы агент
// увидел структуру файла и прочитал только нужный диапазон.
bool isSkeletonLine(const QString &ext, const QString &line)
{
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith(QLatin1String("//"))
        || trimmed.startsWith(QLatin1String("*")) || trimmed.startsWith(QLatin1String("/*")))
        return false;

    const int indent = indentWidth(line);

    if (ext == QLatin1String("md") || ext == QLatin1String("markdown"))
        return trimmed.startsWith(QLatin1Char('#'));

    if (ext == QLatin1String("py"))
        return trimmed.startsWith(QLatin1String("def "))
               || trimmed.startsWith(QLatin1String("class "))
               || trimmed.startsWith(QLatin1String("async def "));

    if (ext == QLatin1String("qml")) {
        if (startsWithOneOf(trimmed, QStringList{QStringLiteral("property "),
                                                QStringLiteral("readonly "),
                                                QStringLiteral("function "),
                                                QStringLiteral("signal "),
                                                QStringLiteral("pragma "),
                                                QStringLiteral("enum ")}))
            return true;
        // Открытие компонента: `Item {`, `Rectangle {` — но не обработчик на глубине.
        return indent <= 8 && trimmed.endsWith(QLatin1Char('{')) && trimmed.at(0).isUpper();
    }

    if (ext == QLatin1String("js") || ext == QLatin1String("mjs") || ext == QLatin1String("ts")) {
        const bool declaration = indent <= 4
                                 && startsWithOneOf(trimmed, QStringList{
                                                                QStringLiteral("function "),
                                                                QStringLiteral("class "),
                                                                QStringLiteral("export "),
                                                                QStringLiteral("async function ")});
        return declaration || trimmed.contains(QLatin1String("=>"));
    }

    // C/C++ и заголовки: объявления типов, функций и свойств. В заголовке
    // члены класса живут на отступе 4, в .cpp тела функций начинаются сразу
    // с 4 — поэтому там смотрим только нулевой отступ, иначе в скелет полезут
    // локальные переменные вроде `QFile file(path);`.
    const bool header = ext == QLatin1String("h") || ext == QLatin1String("hpp")
                        || ext == QLatin1String("hxx") || ext == QLatin1String("hh");
    const int declarationIndent = header ? 4 : 0;
    if (isControlFlow(trimmed) || trimmed.startsWith(QLatin1Char('}'))
        || trimmed.startsWith(QLatin1Char('#'))
        || trimmed.startsWith(QLatin1String("template")))
        return false;
    if (startsWithOneOf(trimmed, QStringList{QStringLiteral("class "),
                                             QStringLiteral("struct "),
                                             QStringLiteral("enum "),
                                             QStringLiteral("union "),
                                             QStringLiteral("namespace "),
                                             QStringLiteral("typedef "),
                                             QStringLiteral("using "),
                                             QStringLiteral("Q_"),
                                             QStringLiteral("virtual "),
                                             QStringLiteral("explicit ")}))
        return true;
    // `void f(int x) {` / `void f(int x);` — только на «верхних» отступах,
    // иначе в скелет попадут вызовы из тел функций.
    // `void f(int x)` без фигурной скобки на той же строке — тоже объявление:
    // стиль проекта переносит `{` на следующую строку.
    const int paren = trimmed.indexOf(QLatin1Char('('));
    const bool hasReturnType = paren > 0 && trimmed.left(paren).contains(QLatin1Char(' '));
    return indent <= declarationIndent && hasReturnType
           && (trimmed.endsWith(QLatin1Char('{')) || trimmed.endsWith(QLatin1Char(';'))
               || trimmed.endsWith(QLatin1Char(')')));
}

QString fileSkeleton(const QString &path, const QString &text)
{
    static const QStringList known{QStringLiteral("h"),    QStringLiteral("hpp"),
                                   QStringLiteral("hxx"),  QStringLiteral("hh"),
                                   QStringLiteral("c"),    QStringLiteral("cc"),
                                   QStringLiteral("cpp"),  QStringLiteral("cxx"),
                                   QStringLiteral("mm"),   QStringLiteral("qml"),
                                   QStringLiteral("py"),   QStringLiteral("js"),
                                   QStringLiteral("mjs"),  QStringLiteral("ts"),
                                   QStringLiteral("md"),   QStringLiteral("markdown")};
    const QString ext = QFileInfo(path).suffix().toLower();
    const QStringList lines = text.split(QLatin1Char('\n'));
    if (!known.contains(ext)) {
        return QStringLiteral("%1 — скелет не поддерживается для .%2 (%3 строк): "
                              "читай read_file по диапазону или ищи search_text")
            .arg(path, ext.isEmpty() ? QStringLiteral("txt") : ext)
            .arg(lines.size());
    }

    QStringList found;
    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines.at(i);
        if (!isSkeletonLine(ext, line))
            continue;
        if (found.size() >= kSkeletonMaxLines) {
            found.append(QStringLiteral("… скелет обрезан: первые %1 сигнатур")
                             .arg(kSkeletonMaxLines));
            break;
        }
        found.append(QStringLiteral("%1|%2")
                         .arg(i + 1, 5)
                         .arg(line.trimmed().left(kSkeletonLineLimit)));
    }
    if (found.isEmpty()) {
        return QStringLiteral("%1 — определений не найдено (%2 строк): "
                              "читай read_file по диапазону")
            .arg(path)
            .arg(lines.size());
    }
    return QStringLiteral("%1 — %2 строк, скелет:\n%3")
        .arg(path)
        .arg(lines.size())
        .arg(found.join(QLatin1Char('\n')));
}

// Файловые инструменты без сети и без QProcess: считаются в пуле агента.
// run_command сюда не попадает — у него свой асинхронный путь (см. runNextCall).
ToolOutcome runFileTool(const ToolContext &context, const QString &name,
                        const QJsonObject &arguments)
{
    ToolOutcome outcome;
    const QString path = arguments.value(QStringLiteral("path")).toString();
    bool inside = false;

    if (name == QLatin1String("list_dir")) {
        const QString dirPath = resolveInProject(context.root, path, &inside);
        if (!inside) {
            outcome.output = QStringLiteral("путь вне проекта: %1").arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        const QDir dir(dirPath);
        if (!dir.exists()) {
            outcome.output = QStringLiteral("нет такого каталога: %1").arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        QStringList lines;
        const QFileInfoList entries = dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot,
                                                       QDir::DirsFirst | QDir::Name);
        for (const QFileInfo &info : entries) {
            if (lines.size() >= 200) {
                lines.append(QStringLiteral("… список обрезан"));
                break;
            }
            lines.append(info.isDir() ? info.fileName() + QLatin1Char('/') : info.fileName());
        }
        outcome.output = lines.isEmpty() ? QStringLiteral("каталог пуст")
                                         : lines.join(QLatin1Char('\n'));
    } else if (name == QLatin1String("read_file")) {
        const QString filePath = resolveInProject(context.root, path, &inside);
        if (!inside) {
            outcome.output = QStringLiteral("путь вне проекта: %1").arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            outcome.output = QStringLiteral("не открылся %1: %2").arg(path, file.errorString());
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        const QStringList all = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
        // Частичное чтение — правило: модель читает 500-строчный файл ради одной
        // функции в 15 строк, а платит за это весь контекст.
        // Ноль/пустое значение диапазоном не считаем: иначе `start_line: 0`
        // открывал бы дверь к полному чтению в обход правила.
        const int rangeFirst = arguments.value(QStringLiteral("start_line")).toInt(0);
        const int rangeLast = arguments.value(QStringLiteral("end_line")).toInt(0);
        const bool hasRange = rangeFirst > 0 || rangeLast > 0;
        if (!hasRange && all.size() > kReadWholeFileLimit) {
            outcome.output =
                QStringLiteral("файл %1 — %2 строк: укажи start_line/end_line "
                               "(или сначала file_skeleton)")
                    .arg(path)
                    .arg(all.size());
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        int first = arguments.value(QStringLiteral("start_line")).toInt(1);
        int last = arguments.value(QStringLiteral("end_line")).toInt(0);
        first = qBound(1, first, qMax(1, all.size()));
        if (last <= 0 || last > all.size())
            last = all.size();
        if (first > last) {
            outcome.output = QStringLiteral("пустой диапазон строк: %1-%2").arg(first).arg(last);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        last = qMin(last, first + 399);
        QStringList numbered;
        for (int i = first; i <= last; ++i)
            numbered.append(QStringLiteral("%1|%2").arg(i, 5).arg(all.at(i - 1)));
        const QString head = QStringLiteral("%1 (строки %2-%3 из %4)")
                                 .arg(path)
                                 .arg(first)
                                 .arg(last)
                                 .arg(all.size());
        outcome.output = clip(head + QLatin1Char('\n') + numbered.join(QLatin1Char('\n')),
                              kToolClipLimit);
    } else if (name == QLatin1String("file_skeleton")) {
        const QString filePath = resolveInProject(context.root, path, &inside);
        if (!inside) {
            outcome.output = QStringLiteral("путь вне проекта: %1").arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            outcome.output = QStringLiteral("не открылся %1: %2").arg(path, file.errorString());
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        outcome.output = fileSkeleton(path, QString::fromUtf8(file.readAll()));
    } else if (name == QLatin1String("edit_file")) {
        if (context.access != QLatin1String("full")) {
            outcome.output =
                QStringLiteral("запись запрещена: доступ «Спрашивать». Покажи правку текстом.");
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        const QString filePath = resolveInProject(context.root, path, &inside);
        if (!inside) {
            outcome.output = QStringLiteral("путь вне проекта: %1").arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        const QString find = arguments.value(QStringLiteral("find")).toString();
        const QString replace = arguments.value(QStringLiteral("replace")).toString();
        if (find.isEmpty()) {
            outcome.output = QStringLiteral("пустой фрагмент find: нужен точный текст из файла");
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            outcome.output = QStringLiteral("не открылся %1: %2").arg(path, file.errorString());
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        const QString text = QString::fromUtf8(file.readAll());
        file.close();

        const int count = int(text.count(find));
        const bool replaceAll = arguments.value(QStringLiteral("all")).toBool(false);
        if (count == 0) {
            outcome.output = QStringLiteral("не найдено в файле: %1. Фрагмент должен совпадать "
                                            "дословно, вместе с отступами — сверься с read_file")
                                 .arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        if (count > 1 && !replaceAll) {
            outcome.output = QStringLiteral("фрагмент встречается %1 раз в %2: добавь соседние "
                                            "строки для однозначности или all=true")
                                 .arg(count)
                                 .arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        QString updated = text;
        updated.replace(find, replace);
        if (updated == text) {
            outcome.output = QStringLiteral("правка не изменила %1: find и replace совпадают")
                                 .arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            outcome.output = QStringLiteral("не записался %1: %2").arg(path, file.errorString());
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        const QByteArray bytes = updated.toUtf8();
        if (file.write(bytes) != bytes.size()) {
            outcome.output = QStringLiteral("запись %1 прервалась").arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        outcome.output = QStringLiteral("правка %1: вхождений %2, строк %3 → %4")
                             .arg(path)
                             .arg(count)
                             .arg(text.count(QLatin1Char('\n')) + 1)
                             .arg(updated.count(QLatin1Char('\n')) + 1);
    } else if (name == QLatin1String("search_text")) {
        const QString query = arguments.value(QStringLiteral("query")).toString();
        if (query.isEmpty()) {
            outcome.output = QStringLiteral("пустой запрос");
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        const QString dirPath = resolveInProject(context.root, path, &inside);
        if (!inside) {
            outcome.output = QStringLiteral("путь вне проекта: %1").arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        static const QStringList filters{QStringLiteral("*.cpp"),  QStringLiteral("*.h"),
                                         QStringLiteral("*.c"),    QStringLiteral("*.qml"),
                                         QStringLiteral("*.md"),   QStringLiteral("*.txt"),
                                         QStringLiteral("*.json"), QStringLiteral("*.ini"),
                                         QStringLiteral("*.sh")};
        const QDir base(dirPath);
        QStringList hits;
        int scanned = 0;
        QDirIterator it(dirPath, filters, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext() && hits.size() < 60 && scanned < 3000) {
            const QString filePath = it.next();
            if (isNoisyDir(filePath))
                continue;
            QFile file(filePath);
            if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
                continue;
            ++scanned;
            const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
            for (int i = 0; i < lines.size() && hits.size() < 60; ++i) {
                if (!lines.at(i).contains(query, Qt::CaseInsensitive))
                    continue;
                hits.append(QStringLiteral("%1:%2: %3")
                                .arg(base.relativeFilePath(filePath))
                                .arg(i + 1)
                                .arg(lines.at(i).trimmed().left(160)));
            }
        }
        outcome.output = hits.isEmpty() ? QStringLiteral("не найдено: %1").arg(query)
                                        : clip(hits.join(QLatin1Char('\n')), kToolClipLimit);
    } else if (name == QLatin1String("write_file")) {
        if (context.access != QLatin1String("full")) {
            outcome.output =
                QStringLiteral("запись запрещена: доступ «Спрашивать». Покажи правку текстом.");
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        const QString filePath = resolveInProject(context.root, path, &inside);
        if (!inside) {
            outcome.output = QStringLiteral("путь вне проекта: %1").arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        if (!QDir().mkpath(QFileInfo(filePath).absolutePath())) {
            outcome.output = QStringLiteral("не создался каталог для %1").arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        QFile file(filePath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            outcome.output = QStringLiteral("не записался %1: %2").arg(path, file.errorString());
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        const QByteArray content = arguments.value(QStringLiteral("content")).toString().toUtf8();
        if (file.write(content) != content.size()) {
            outcome.output = QStringLiteral("запись %1 прервалась").arg(path);
            outcome.feed = ChatController::prepareToolFeed(outcome.output);
            outcome.ok = false;
            return outcome;
        }
        outcome.output = QStringLiteral("записано: %1 (%2 байт)").arg(path).arg(content.size());
    } else if (name == QLatin1String("run_command")) {
        // Здесь только страховка: run_command уходит своим путём ещё в runNextCall.
        outcome.output = QStringLiteral("run_command запускается отдельным путём (см. runNextCall)");
        outcome.feed = ChatController::prepareToolFeed(outcome.output);
        outcome.ok = false;
        return outcome;
    } else {
        outcome.output = QStringLiteral("неизвестный инструмент: %1").arg(name);
        outcome.feed = ChatController::prepareToolFeed(outcome.output);
        outcome.ok = false;
        return outcome;
    }

    outcome.feed = ChatController::prepareToolFeed(outcome.output);
    outcome.ok = !looksLikeToolError(outcome.output);
    return outcome;
}

} // namespace

// Вывод инструмента — это код: обрезаем по строкам и символам (в ленте карточка
// не место для мегабайта лога), оборачиваем в ``` и разбираем один раз здесь,
// в потоке агента. Сводка для шапки — первая непустая строка вывода.
ChatController::ToolFeed ChatController::prepareToolFeed(const QString &output)
{
    ToolFeed feed;
    QString body = output;
    if (body.trimmed().isEmpty())
        body = QStringLiteral("(пустой результат)");

    const QStringList lines = body.split(QLatin1Char('\n'));
    if (lines.size() > kToolFeedLines) {
        body = QStringList(lines.mid(0, kToolFeedLines)).join(QLatin1Char('\n'))
               + QStringLiteral("\n… лента показывает начало вывода");
    }
    if (body.size() > kToolFeedLimit)
        body = body.left(kToolFeedLimit) + QStringLiteral("\n… вывод обрезан");

    feed.text = QStringLiteral("```\n%1\n```").arg(body);
    feed.blocks = Markdown::blocks(feed.text);

    for (const QString &line : lines) {
        const QString flat = line.simplified();
        if (flat.isEmpty())
            continue;
        feed.summary = flat.left(kToolSummaryLimit);
        break;
    }
    return feed;
}

ChatController::ChatController(QObject *parent)
    : QAbstractListModel(parent)
    , m_network(new QNetworkAccessManager(this))
{
    // Источник правды — ini в каталоге конфига (AiSettings), окружение —
    // запасной путь для тех, кто не хочет трогать настройки в окне.
    m_settings = AiSettings::load();

    // Отдельный пул агента: файловые инструменты и подготовка ленты (обрезка,
    // разбор markdown, подсветка кода) считаются здесь, а не в UI-потоке и не
    // в глобальном пуле QtConcurrent, где их мог бы вытеснить кто-то ещё.
    // Один поток: вызовы одного шага и так идут строго по очереди.
    m_agentPool = new QThreadPool(this);
    m_agentPool->setMaxThreadCount(1);
    m_agentPool->setObjectName(QStringLiteral("agent-tools"));

    m_statusText = defaultStatus();
}

ChatController::~ChatController()
{
    if (m_reply)
        m_reply->abort();
    abortCommand();
}

int ChatController::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_messages.size();
}

QVariant ChatController::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_messages.size())
        return {};

    const Message &message = m_messages.at(index.row());
    switch (role) {
    case KindRole:
        return message.kind;
    case TextRole:
        return message.text;
    case ThinkingRole:
        return message.thinking;
    case PendingRole:
        return message.pending;
    case BlocksRole:
        return message.blocks;
    case ToolNameRole:
        return message.toolName;
    case ToolMsRole:
        return message.toolMs;
    case ToolOkRole:
        return message.toolOk;
    case ToolExpandedRole:
        return message.toolExpanded;
    case ToolSummaryRole:
        return message.toolSummary;
    case ThinkingExpandedRole:
        return message.thinkingExpanded;
    case ThinkingMsRole:
        return message.thinkingMs;
    case PromptOptionsRole:
        return message.promptOptions;
    case PromptAnsweredRole:
        return message.promptAnswered;
    case PromptAnswerRole:
        return message.promptAnswer;
    default:
        return {};
    }
}

QHash<int, QByteArray> ChatController::roleNames() const
{
    return {
        {KindRole, QByteArrayLiteral("kind")},
        {TextRole, QByteArrayLiteral("text")},
        {ThinkingRole, QByteArrayLiteral("thinking")},
        {PendingRole, QByteArrayLiteral("pending")},
        {BlocksRole, QByteArrayLiteral("blocks")},
        {ToolNameRole, QByteArrayLiteral("toolName")},
        {ToolMsRole, QByteArrayLiteral("toolMs")},
        {ToolOkRole, QByteArrayLiteral("toolOk")},
        {ToolExpandedRole, QByteArrayLiteral("toolExpanded")},
        {ToolSummaryRole, QByteArrayLiteral("toolSummary")},
        {ThinkingExpandedRole, QByteArrayLiteral("thinkingExpanded")},
        {ThinkingMsRole, QByteArrayLiteral("thinkingMs")},
        {PromptOptionsRole, QByteArrayLiteral("promptOptions")},
        {PromptAnsweredRole, QByteArrayLiteral("promptAnswered")},
        {PromptAnswerRole, QByteArrayLiteral("promptAnswer")},
    };
}

// Своя база без ключа — это локальный сервер (Ollama и подобные): он ключа
// не требует, поэтому такой режим считаем настроенным.
bool ChatController::isConfigured() const
{
    return !m_settings.apiKey.isEmpty() || m_settings.isCustomBase();
}

QString ChatController::defaultStatus() const
{
    if (!isConfigured())
        return QStringLiteral("ключ не задан");
    // Модель и режим выбираются пилюлями композера, здесь — только хост.
    return QUrl(m_settings.baseUrl).host();
}

void ChatController::setModelName(const QString &model)
{
    const QString trimmed = model.trimmed();
    if (trimmed.isEmpty() || trimmed == m_settings.model)
        return;
    m_settings.model = trimmed;
    m_settings.save();
    emit modelChanged();
    emit settingsChanged();
    setStatus(defaultStatus());
}

void ChatController::setReasoning(bool on)
{
    if (on == m_settings.reasoning())
        return;

    // Переключение — это смена id модели, поэтому список берём реальный.
    const QStringList known = m_availableModels.isEmpty() ? AiSettings::knownModels()
                                                         : m_availableModels;
    if (!m_settings.setReasoning(on, known)) {
        setSettingsNote(on ? QStringLiteral("в списке нет модели с «reason»/«think» в имени — впишите её руками")
                           : QStringLiteral("нет обычной модели для отключения размышлений — выберите её в списке"));
        return;
    }

    m_settings.save();
    emit modelChanged();
    emit settingsChanged();
    setStatus(defaultStatus());
}

void ChatController::setMode(const QString &mode)
{
    const QString value = AiSettings::normalizeMode(mode);
    if (value == m_settings.mode)
        return;
    m_settings.mode = value;
    m_settings.save();
    emit settingsChanged();
}

void ChatController::setAccess(const QString &access)
{
    const QString value = AiSettings::normalizeAccess(access);
    if (value == m_settings.access)
        return;
    m_settings.access = value;
    m_settings.save();
    emit settingsChanged();
}

void ChatController::setEffort(const QString &effort)
{
    const QString value = AiSettings::normalizeEffort(effort);
    if (value == m_settings.effort)
        return;
    m_settings.effort = value;
    m_settings.save();
    emit settingsChanged();
}

// Плотность ленты — состояние модели: от неё зависит, раскрыты ли карточки
// и размышления. «Подробная» раскрывает уже накопленное, не дожидаясь новых
// записей, поэтому по строкам идёт один dataChanged.
void ChatController::setDensity(const QString &density)
{
    const QString value = AiSettings::normalizeDensity(density);
    if (value == m_settings.density)
        return;
    m_settings.density = value;
    m_settings.save();

    const bool detailed = value == QLatin1String("detailed");
    for (int row = 0; row < m_messages.size(); ++row) {
        Message &message = m_messages[row];
        bool changed = false;
        if (detailed && message.kind == QLatin1String("tool") && !message.toolExpanded) {
            message.toolExpanded = true;
            changed = true;
        }
        if (detailed && !message.thinking.isEmpty() && !message.thinkingExpanded) {
            message.thinkingExpanded = true;
            changed = true;
        }
        if (!changed)
            continue;
        const QModelIndex index_ = index(row);
        emit dataChanged(index_, index_, {ToolExpandedRole, ThinkingExpandedRole});
    }

    emit settingsChanged();
}

void ChatController::toggleTool(int row)
{
    if (row < 0 || row >= m_messages.size())
        return;
    Message &message = m_messages[row];
    if (message.kind != QLatin1String("tool"))
        return;
    message.toolExpanded = !message.toolExpanded;
    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed, {ToolExpandedRole});
}

void ChatController::toggleThinking(int row)
{
    if (row < 0 || row >= m_messages.size())
        return;
    Message &message = m_messages[row];
    if (message.thinking.isEmpty())
        return;
    message.thinkingExpanded = !message.thinkingExpanded;
    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed, {ThinkingExpandedRole});
}

void ChatController::applySettings(const QString &apiKey, const QString &baseUrl,
                                  const QString &model, int maxTokens,
                                  double temperature)
{
    m_settings.apiKey = apiKey.trimmed();
    m_settings.baseUrl = baseUrl.trimmed();
    m_settings.model = model.trimmed();
    m_settings.maxTokens = maxTokens;
    m_settings.temperature = temperature;
    m_settings.save();

    emit modelChanged();
    emit settingsChanged();
    setStatus(defaultStatus());
    setSettingsNote(m_settings.isCustomBase() || !m_settings.apiKey.isEmpty()
                        ? QStringLiteral("сохранено в %1").arg(AiSettings::filePath())
                        : QStringLiteral("ключ пуст: чат будет просить настройки"));
}

void ChatController::testConnection()
{
    if (m_probe) {
        m_probe->abort();
        m_probe = nullptr;
    }

    const QString base = m_settings.baseUrl;
    QNetworkRequest request{QUrl(base + QStringLiteral("/models"))};
    if (!m_settings.apiKey.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + m_settings.apiKey.toUtf8());
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("chui_iDE"));

    setSettingsNote(QStringLiteral("проверяю %1/models…").arg(base));
    QNetworkReply *reply = m_network->get(request);
    m_probe = reply;
    // Ответ устаревшего запроса (его прервали новым) игнорируем: у aborted-реплая
    // устройство уже закрыто, readAll() дал бы «device not open».
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        if (reply != m_probe) {
            reply->deleteLater();
            return;
        }
        handleProbe(reply);
    });
}

void ChatController::handleProbe(QNetworkReply *reply)
{
    if (!reply)
        return;
    reply->deleteLater();
    if (reply == m_probe)
        m_probe = nullptr;

    if (!reply->isReadable())
        return;
    const QByteArray payload = reply->readAll();
    if (reply->error() != QNetworkReply::NoError) {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        setSettingsNote(QStringLiteral("нет связи: %1%2")
                            .arg(status > 0 ? statusHint(status) + ": " : QString(),
                                 reply->errorString()));
        return;
    }

    const QJsonObject root = QJsonDocument::fromJson(payload).object();
    const QJsonArray models = root.value(QStringLiteral("data")).toArray();
    QStringList ids;
    for (const QJsonValue &value : models)
        ids.append(value.toObject().value(QStringLiteral("id")).toString());

    if (ids.isEmpty()) {
        setSettingsNote(QStringLiteral("сервер ответил, но моделей в ответе нет"));
        return;
    }

    // Список от сервера — источник правды для выпадушки в настройках:
    // id моделей меняются, хардкодить их не надо.
    ids.sort();
    if (ids != m_availableModels) {
        m_availableModels = ids;
        emit availableModelsChanged();
    }

    if (!ids.contains(m_settings.model)) {
        setSettingsNote(QStringLiteral("ключ живой, но модели %1 в списке нет: %2")
                            .arg(m_settings.model, ids.join(QStringLiteral(", "))));
        return;
    }
    setSettingsNote(QStringLiteral("связь есть: %1").arg(ids.join(QStringLiteral(", "))));
}

void ChatController::setSettingsNote(const QString &note)
{
    if (note == m_settingsNote)
        return;
    m_settingsNote = note;
    emit settingsNoteChanged();
}

void ChatController::send(const QString &text, const QString &contextName,
                          const QString &contextText)
{
    // Старый вход (смоук CHUI_DEBUG_CHAT) остаётся обёрткой над sendRequest:
    // путь через композер и путь из отладки не должны расходиться.
    QVariantMap payload{{QStringLiteral("text"), text}};
    if (!contextName.isEmpty())
        payload.insert(QStringLiteral("contextName"), contextName);
    if (!contextText.isEmpty())
        payload.insert(QStringLiteral("contextText"), contextText);
    sendRequest(payload);
}

void ChatController::sendRequest(const QVariantMap &payload)
{
    const QString prompt = payload.value(QStringLiteral("text")).toString().trimmed();
    if (prompt.isEmpty() || m_busy)
        return;

    m_commandHint = normalizeCommand(payload.value(QStringLiteral("command")).toString());
    m_contextBlock = contextBlock(payload);
    beginTurn(prompt);
}

void ChatController::beginTurn(const QString &prompt)
{
    // Висящий ask_user прошлого хода закрываем: новый вопрос и есть ответ,
    // но старый шаговый цикл уже не продолжится (m_stepMessages ниже
    // обнуляется) — карточка не должна остаться «живой» навсегда.
    if (m_promptRow >= 0)
        closePrompt(QStringLiteral("вопрос снят: задан новый"));

    appendMessage(QStringLiteral("user"), prompt);

    if (!isConfigured()) {
        appendMessage(QStringLiteral("notice"),
                      QStringLiteral("Чат не подключён. Нажмите шестерёнку в заголовке панели и "
                                     "задайте ключ с platform.deepseek.com — или свою базу "
                                     "(Ollama, llama.cpp, прокси) и модель в той же шторке."));
        setStatus(defaultStatus());
        return;
    }

    // Контекст хода запоминаем на весь ход: следующие шаги агента идут без
    // аргументов из QML, а в запросе контекст должен быть снова.
    m_stepMessages = QJsonArray();
    m_calls = QJsonArray();
    m_step = 0;

    m_answerRow = beginAnswerRow();
    setBusy(true);
    setStatus(QStringLiteral("думает…"));
    postStep();
}

// Контекст хода: активный файл редактора + вложения + упоминания @.
// Целиком в один блок — в buildBody он приклеивается к последнему вопросу.
QString ChatController::contextBlock(const QVariantMap &payload) const
{
    QString block;

    const auto addFile = [&block](const QString &name, const QString &path) {
        const QString content = readContextFile(path);
        if (content.isEmpty())
            return;
        block += QStringLiteral("Файл %1:\n```\n%2\n```\n\n")
                     .arg(name.isEmpty() ? QFileInfo(path).fileName() : name, content);
    };

    // Активный файл: текст приходит из документа, диск может отставать.
    const QString activeText = payload.value(QStringLiteral("contextText")).toString();
    if (!activeText.isEmpty()) {
        const QString activeName = payload.value(QStringLiteral("contextName")).toString();
        block += QStringLiteral("Файл %1:\n```\n%2\n```\n\n")
                     .arg(activeName.isEmpty() ? QStringLiteral("без имени") : activeName,
                          activeText);
    }

    const auto addFiles = [&addFile](const QString &key, const QVariantMap &source) {
        const QVariantList files = source.value(key).toList();
        for (const QVariant &value : files) {
            const QVariantMap file = value.toMap();
            const QString path = file.value(QStringLiteral("path")).toString();
            if (path.isEmpty())
                continue;
            addFile(file.value(QStringLiteral("name")).toString(), path);
        }
    };
    addFiles(QStringLiteral("attachments"), payload);
    addFiles(QStringLiteral("mentions"), payload);

    // Всё вместе не должно раздувать запрос: прежний предел действовал для
    // одного активного файла, теперь — на весь контекст хода.
    return block.left(kContextLimit);
}

int ChatController::debugAppend(const QString &kind, const QString &text)
{
    return appendMessage(kind, text);
}

// Ответ на ask_user без клика: тем же путём, что и кнопка в карточке, —
// отладочная ветка не должна расходиться с рабочей (см. answerPrompt).
bool ChatController::debugAnswerPrompt(const QString &answer)
{
    if (m_promptRow < 0)
        return false;
    answerPrompt(m_promptRow, answer);
    return true;
}

// Все виды записей ленты разом: нужны, чтобы проверить вёрстку скриншотом
// (CHUI_DEBUG_AI_FEED=1 CHUI_DEBUG_SHOT=/tmp/feed.png), не тратя токены.
void ChatController::debugSeedFeed()
{
    appendMessage(QStringLiteral("user"),
                  QStringLiteral("Лента чата прыгает при скролле — почему и как поправить "
                                 "автоскролл в ListView?"));

    // "short" — только вопрос и ответ: так на снимке видно пузырь пользователя
    // (иначе лента прокручена вниз и он уходит за верхний край).
    if (qEnvironmentVariable("CHUI_DEBUG_AI_FEED") == QLatin1String("short"))
        return;

    const QString answer = QStringLiteral(
        "## Причина\n"
        "`positionViewAtEnd()` вызывается раньше, чем **contentHeight** успевает "
        "пересчитаться после вставки строки.\n\n"
        "```qml\n"
        "ListView {\n"
        "    onContentHeightChanged: stickToBottom()\n"
        "}\n"
        "```\n\n"
        "- держите низ только пока `atYEnd`, иначе пользователь не прочтёт историю;\n"
        "- после `Qt.callLater` проверяйте позицию ещё раз.");
    const int row = appendMessage(QStringLiteral("assistant"), answer);
    m_messages[row].thinking =
        QStringLiteral("Смотрю делегат: positionViewAtEnd() двигает позицию раньше, "
                       "чем contentHeight пересчитан по новым делегатам…");
    m_messages[row].thinkingMs = 2400;
    m_messages[row].thinkingExpanded = m_settings.density == QLatin1String("detailed");
    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed, {ThinkingRole, ThinkingMsRole, ThinkingExpandedRole});

    appendToolResult(QStringLiteral("search_text"),
                     QStringLiteral("qml/ChatPanel.qml:547: model: messageBody.visible ? "
                                    "messageRow.blocks : []\n"
                                    "qml/ChatPanel.qml:799: visible: messageRow.pending"),
                     180, true);
    appendToolResult(QStringLiteral("read_file"),
                     QStringLiteral("нет такого файла: qml/ChatPane.qml"), 8, false);
    // Карточка ask_user в уже закрытом виде: кнопки на снимке не нужны,
    // а вёрстка вопроса и ответа видна.
    const int promptRow = appendPrompt(
        QStringLiteral("Переписать `appendMessage` на общий буфер или оставить как есть?"),
        {QStringLiteral("Переписать"), QStringLiteral("Оставить"),
         QStringLiteral("Сначала покажи план")});
    m_messages[promptRow].pending = false;
    m_messages[promptRow].promptAnswered = true;
    m_messages[promptRow].promptAnswer = QStringLiteral("Оставить");
    const QModelIndex promptChanged = index(promptRow);
    emit dataChanged(promptChanged, promptChanged,
                     {PendingRole, PromptAnsweredRole, PromptAnswerRole});
    appendMessage(QStringLiteral("error"),
                  QStringLiteral("HTTP 401 · Unauthorized — проверьте ключ в настройках AI."));
}

// Порядок ленты текстом: проверяется машинно, потому что глазами видно только
// то, что попало в видимую область.
QString ChatController::debugDumpFeed() const
{
    QString out;
    int lastTool = -1;
    int lastAssistant = -1;
    for (int row = 0; row < m_messages.size(); ++row) {
        const Message &message = m_messages.at(row);
        if (message.kind == QLatin1String("tool"))
            lastTool = row;
        if (message.kind == QLatin1String("assistant") && !message.text.isEmpty())
            lastAssistant = row;
        out += QStringLiteral("%1|%2|pending=%3|tool=%4|%5\n")
                   .arg(row)
                   .arg(message.kind)
                   .arg(int(message.pending))
                   .arg(message.toolName.isEmpty() ? QStringLiteral("-") : message.toolName)
                   .arg(message.text.simplified().left(60));
    }
    // Ответ хода должен оказаться под его карточками: это и есть проверка.
    out += QStringLiteral("ORDER lastAssistant=%1 lastTool=%2 answerBelowTools=%3\n")
               .arg(lastAssistant)
               .arg(lastTool)
               .arg(int(lastAssistant < 0 || lastTool < 0 || lastAssistant > lastTool));
    return out;
}

void ChatController::clear()
{
    if (m_messages.isEmpty())
        return;

    cancel();
    beginResetModel();
    m_messages.clear();
    endResetModel();
    setStatus(defaultStatus());
}

void ChatController::cancel()
{
    if (m_reply) {
        // Сначала обнуляем: лямбда ответа по этому признаку поймёт, что он устарел.
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        reply->abort();
        reply->deleteLater();
    }
    // Команда агента тоже должна умереть: иначе «стоп» оставлял бы дочерний
    // процесс (и всех его потомков) работать в фоне.
    abortCommand();
    // Новое поколение хода: готовая карточка/ответ, посчитанные в потоке агента
    // для отменённого шага, в ленту уже не попадут (см. applyAnswer,
    // appendToolCardAsync, completeCallAsync).
    // Висящий вопрос закрываем до чистки шага: карточка в ленте останется,
    // но кнопки в ней больше не должны отвечать за отменённый ход.
    if (m_promptRow >= 0)
        closePrompt(QStringLiteral("прервано"));
    ++m_toolSeq;
    m_calls = QJsonArray();
    m_stepMessages = QJsonArray();
    setBusy(false);

    // Индикатор у недописанного ответа гасим, иначе он крутится вечно.
    for (int row = 0; row < m_messages.size(); ++row) {
        if (!m_messages.at(row).pending)
            continue;
        const QString text = m_messages.at(row).text.isEmpty()
                                 ? QStringLiteral("остановлено")
                                 : m_messages.at(row).text;
        setMessageText(row, text, m_messages.at(row).thinking, false);
    }
    // Ход отменён: писать в эту строку больше некому.
    m_answerRow = -1;
}

int ChatController::appendMessage(const QString &kind, const QString &text, bool pending)
{
    const int row = m_messages.size();
    beginInsertRows(QModelIndex(), row, row);
    Message message;
    message.kind = kind;
    message.text = text;
    message.pending = pending;
    // Короткий текст (вопрос, служебная запись) разбираем сразу: это дёшево
    // и лента не мигает «сырым» текстом. Длинный — в пуле агента.
    if (text.size() <= kSyncMarkdownLimit)
        message.blocks = Markdown::blocks(text);
    m_messages.append(message);
    endInsertRows();
    if (text.size() > kSyncMarkdownLimit)
        updateBlocks(row, text);
    return row;
}

// Карточка вопроса ask_user: вид "prompt" и варианты ответа кнопками.
// Состояние живёт в модели, как и у карточки инструмента: ListView с
// reuseItems иначе перетащил бы выбранный вариант на соседнее сообщение.
int ChatController::appendPrompt(const QString &question, const QStringList &options)
{
    const int row = m_messages.size();
    beginInsertRows(QModelIndex(), row, row);
    Message message;
    message.kind = QStringLiteral("prompt");
    message.text = question;
    message.pending = true; // ждём ответа: шапка карточки показывает это
    message.promptOptions = options;
    // Блоки markdown здесь не нужны: карточка рисует вопрос одним Label,
    // а messageBody у prompt скрыт — второй раз текст не появится.
    m_messages.append(message);
    endInsertRows();
    return row;
}

// ask_user — единственный инструмент, который останавливает шаговый цикл:
// вызов не уходит в пул потоков, а превращается в карточку вопроса. Ответ
// пользователя станет выводом инструмента (см. answerPrompt), и шаг поедет
// дальше с того же места очереди (m_callIndex уже сдвинут в runNextCall).
void ChatController::startAskUser(const QJsonObject &call, const QJsonObject &arguments)
{
    QString question = arguments.value(QStringLiteral("question")).toString().trimmed();
    if (question.isEmpty())
        question = QStringLiteral("Уточните, пожалуйста, что делать дальше.");

    QStringList options;
    const QJsonArray raw = arguments.value(QStringLiteral("options")).toArray();
    for (const QJsonValue &value : raw) {
        const QString option = value.toString().trimmed();
        if (option.isEmpty() || options.contains(option))
            continue;
        options.append(option.left(kPromptOptionLimit));
        if (options.size() >= kPromptOptionCount)
            break;
    }

    // Пустая заглушка «думает…» перед карточкой вопроса не нужна: она висела
    // бы над вопросом до самого ответа пользователя.
    removeEmptyAnswerRow();
    m_promptRow = appendPrompt(question, options);
    m_pendingCall = call;
    emit promptPendingChanged();
    // busy = false: индикатор шага гаснет, композер снова живой — вопрос
    // пользователю это пауза хода, а не работа модели.
    setBusy(false);
    setStatus(QStringLiteral("ждёт ответа"));
    qInfo("[INFO] TOOL ask_user options=%d", int(options.size()));
}

// Единая точка закрытия карточки вопроса: ответ, пропуск или отмена хода.
// Висящего вызова после неё нет — шаговый цикл продолжается только из
// answerPrompt, поэтому клик по уже закрытой карточке ничего не сломает.
void ChatController::closePrompt(const QString &answer)
{
    const int row = m_promptRow;
    m_promptRow = -1;
    m_pendingCall = QJsonObject();
    if (row >= 0 && row < m_messages.size()) {
        Message &message = m_messages[row];
        message.pending = false;
        message.promptAnswered = true;
        message.promptAnswer = answer;
        const QModelIndex changed = index(row);
        emit dataChanged(changed, changed,
                         {PendingRole, PromptAnsweredRole, PromptAnswerRole});
    }
    emit promptPendingChanged();
}

// Ответ на ask_user: строку проверяем — карточку могли закрыть отменой хода
// или новым вопросом, а клик по ней всё ещё приходит из QML.
void ChatController::answerPrompt(int row, const QString &answer)
{
    if (m_promptRow < 0 || row != m_promptRow || row >= m_messages.size())
        return;

    const QJsonObject call = m_pendingCall;
    const QString value = answer.trimmed().left(kPromptAnswerLimit);
    closePrompt(value);

    // Ответ пользователя — это вывод инструмента. Пустой ответ тоже нужен:
    // без tool-сообщения следующий запрос упадёт на «tool_calls missing».
    m_stepMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), call.value(QStringLiteral("id")).toString()},
        {QStringLiteral("content"),
         value.isEmpty() ? QStringLiteral("пользователь оставил вопрос без ответа — "
                                          "действуй по своему разумению или предложи план")
                         : value},
    });

    setBusy(true);
    setStatus(QStringLiteral("продолжаю…"));
    runNextCall();
}

// Текст и его блоки markdown не должны разъезжаться: пишем их только здесь.
// Параметры — по значению, чтобы вызов вида setMessageText(row, msg.text, …)
// не присваивал строке её же саму.
void ChatController::setMessageText(int row, const QString &text, const QString &thinking, bool pending,
                                   int thinkingMs)
{
    if (row < 0 || row >= m_messages.size())
        return;

    Message &message = m_messages[row];
    message.text = text;
    message.thinking = thinking;
    message.pending = pending;
    // 0 — «неизвестно»: при отмене и правках текста длительность не сбрасываем.
    if (thinkingMs > 0)
        message.thinkingMs = thinkingMs;
    // В «Подробной» плотности размышления раскрыты сразу — как и вывод
    // инструментов (см. appendToolCard). Состояние всё равно в модели.
    if (m_settings.density == QLatin1String("detailed") && !thinking.isEmpty())
        message.thinkingExpanded = true;

    // Блоки — через updateBlocks: короткий текст разбирается здесь же,
    // длинный — в пуле агента (сигнал придёт отдельно, см. updateBlocks).
    updateBlocks(row, text);

    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed,
                     {TextRole, ThinkingRole, PendingRole, BlocksRole, ThinkingMsRole,
                      ThinkingExpandedRole});
}

// Markdown::blocks с подсветкой кода пробегает текст посимвольно. Для длинного
// текста это заметный кусок работы, и делать его в UI-потоке значит морозить
// ленту и редактор. Поэтому длинный текст разбирается в пуле агента, а в модель
// приезжает одно dataChanged(BlocksRole). Лента при этом не пустует: пока блоков
// нет, делегат показывает сырой текст (см. ChatPanel).
void ChatController::updateBlocks(int row, const QString &text)
{
    if (row < 0 || row >= m_messages.size())
        return;

    if (text.size() <= kSyncMarkdownLimit) {
        // Синхронная ветка сигнал не шлёт: вызывающий сообщает о смене строки
        // одним dataChanged со всеми ролями (см. setMessageText).
        m_messages[row].blocks = Markdown::blocks(text);
        return;
    }

    // Старые блоки чужого текста не показываем: пусть делегат возьмёт сырой текст.
    m_messages[row].blocks.clear();
    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed, {BlocksRole});

    auto *watcher = new QFutureWatcher<QVariantList>(this);
    connect(watcher, &QFutureWatcher<QVariantList>::finished, this,
            [this, watcher, row, text] {
                const QVariantList blocks = watcher->result();
                watcher->deleteLater();
                // Строку могли убрать, переписать или сбросить ленту целиком:
                // блоки от прежней версии текста её не перерисовывают.
                if (row >= m_messages.size() || m_messages.at(row).text != text)
                    return;
                m_messages[row].blocks = blocks;
                const QModelIndex done = index(row);
                emit dataChanged(done, done, {BlocksRole});
            });
    watcher->setFuture(QtConcurrent::run(m_agentPool, [text] { return Markdown::blocks(text); }));
}

// Ответ модели — это текст целиком, а Markdown::blocks с подсветкой кода
// пробегает по нему посимвольно. Для длинного ответа это заметный кусок работы,
// и делать его в UI-потоке значит морозить ленту и редактор. Считаем в потоке
// агента, а в модель пишем уже готовые блоки: одно dataChanged, без разбора.
void ChatController::applyAnswer(int row, const QString &text, const QString &thinking,
                                 int thinkingMs)
{
    if (row < 0 || row >= m_messages.size())
        return;

    const quint64 seq = m_toolSeq;
    auto *watcher = new QFutureWatcher<QVariantList>(this);
    connect(watcher, &QFutureWatcher<QVariantList>::finished, this,
            [this, watcher, seq, row, text, thinking, thinkingMs] {
                const QVariantList blocks = watcher->result();
                watcher->deleteLater();
                // Ход отменён или начался новый — строка уже закрыта (cancel()
                // гасит pending) либо лента сброшена: писать некуда.
                if (seq != m_toolSeq || row >= m_messages.size())
                    return;
                if (m_messages.at(row).kind != QLatin1String("assistant")
                    || !m_messages.at(row).pending)
                    return;

                Message &message = m_messages[row];
                message.text = text;
                message.thinking = thinking;
                message.pending = false;
                message.blocks = blocks;
                if (thinkingMs > 0)
                    message.thinkingMs = thinkingMs;
                if (m_settings.density == QLatin1String("detailed") && !thinking.isEmpty())
                    message.thinkingExpanded = true;

                const QModelIndex changed = index(row);
                emit dataChanged(changed, changed,
                                 {TextRole, ThinkingRole, PendingRole, BlocksRole,
                                  ThinkingMsRole, ThinkingExpandedRole});
            });
    watcher->setFuture(QtConcurrent::run(m_agentPool, [text] { return Markdown::blocks(text); }));
}

// Строка ответа шага: всегда новая и всегда в конце ленты. Шаг агента — это
// карточки инструментов, и текст ответа должен лечь под ними. Одна строка на
// весь ход («создали в send(), дописали в конце») давала ровно тот симптом,
// ради которого это переписано: карточки видны, ответа нет — он дописывался
// в строку, оставшуюся выше карточек, а лента держится за низ.
int ChatController::beginAnswerRow()
{
    removeEmptyAnswerRow();
    m_answerRow = appendMessage(QStringLiteral("assistant"), QString(), true);
    return m_answerRow;
}

// Незавершённая пустая заглушка («думает…» без текста) в ленте не нужна:
// следующий шаг открывает свою. Непустую не трогаем — в ней уже ответ.
void ChatController::removeEmptyAnswerRow()
{
    const int row = m_answerRow;
    m_answerRow = -1;
    if (row < 0 || row >= m_messages.size())
        return;
    const Message &message = m_messages.at(row);
    if (message.kind != QLatin1String("assistant") || !message.pending || !message.text.isEmpty())
        return;
    beginRemoveRows(QModelIndex(), row, row);
    m_messages.remove(row);
    endRemoveRows();
}

// Закрыть шаг без нового текста (ошибка запроса, отмена): индикатор «…»
// не должен крутиться вечно, а пустая строка — остаться в ленте.
void ChatController::finishAnswerRow()
{
    const int row = m_answerRow;
    if (row < 0 || row >= m_messages.size()) {
        m_answerRow = -1;
        return;
    }
    const Message message = m_messages.at(row); // копия: setMessageText меняет ту же строку
    if (!message.pending) {
        m_answerRow = -1;
        return;
    }
    if (message.text.isEmpty()) {
        removeEmptyAnswerRow();
        return;
    }
    setMessageText(row, message.text, message.thinking, false);
    m_answerRow = -1;
}

void ChatController::setBusy(bool busy)
{
    if (m_busy == busy)
        return;
    m_busy = busy;
    emit busyChanged();
}

void ChatController::setStatus(const QString &status)
{
    if (m_statusText == status)
        return;
    m_statusText = status;
    emit statusTextChanged();
}

QByteArray ChatController::buildBody() const
{
    // Пилюли композера (режим/доступ) влияют и на текст инструкции, и на набор
    // инструментов: файлы правит только «Агент» при полном доступе.
    QString system = QStringLiteral("Ты помогаешь в редакторе кода chui_iDE. "
                                    "Отвечай по-русски, коротко, код — в ```-блоках.");
    if (m_settings.mode == QLatin1String("plan"))
        system += QStringLiteral(" Режим «План»: сначала план шагами, код — после согласования.");
    else if (m_settings.mode == QLatin1String("agent"))
        system += QStringLiteral(" Режим «Агент»: разбирайся в проекте инструментами "
                                 "(list_dir, read_file, search_text), правки делай через write_file, "
                                 "но только когда доступ полный. Если задача допускает разные "
                                 "толкования — спроси пользователя инструментом ask_user и дождись "
                                 "ответа, а не угадывай.");
    else
        system += QStringLiteral(" Режим «Вопрос»: объясняй и показывай код, файлы не меняй.");
    system += m_settings.access == QLatin1String("full")
                  ? QStringLiteral(" Доступ полный: действуй без подтверждений.")
                  : QStringLiteral(" Доступ «Спрашивать»: перед правками перечисли шаги.");
    // Команда композера уточняет задачу на весь ход, не меняя режим.
    if (!m_commandHint.isEmpty())
        system += QLatin1Char(' ') + commandInstruction(m_commandHint);

    QJsonArray history;
    history.append(QJsonObject{{"role", "system"}, {"content", system}});

    // Последние сообщения ограничиваем, чтобы не упираться в лимит модели.
    const int from = qMax(0, m_messages.size() - kHistoryLimit);
    int lastUser = -1;
    for (int i = from; i < m_messages.size(); ++i) {
        if (m_messages.at(i).kind == QLatin1String("user"))
            lastUser = i;
    }
    for (int i = from; i < m_messages.size(); ++i) {
        const Message &message = m_messages.at(i);
        if (message.kind != QLatin1String("user") && message.kind != QLatin1String("assistant"))
            continue;
        if (message.text.isEmpty())
            continue;
        // Преамбула шага с вызовами уже есть в m_stepMessages — не дублируем.
        if (message.preamble)
            continue;
        QString content = message.text;
        // Контекст (активный файл, вложения, упоминания) прикладываем к
        // последнему вопросу пользователя. Сравнивать с m_messages.size()-1
        // нельзя: после вопроса уже добавлена строка «assistant» с pending.
        if (i == lastUser && !m_contextBlock.isEmpty())
            content = m_contextBlock + content;
        history.append(QJsonObject{{"role", message.kind}, {"content", content}});
    }

    // Рабочая часть хода агента: assistant(tool_calls) и ответы инструментов.
    // В m_messages такие роли не складываются — модель бы их отфильтровала.
    for (const QJsonValue &step : m_stepMessages)
        history.append(step.toObject());

    QJsonObject body{{"model", m_settings.model},
                     {"messages", history},
                     {"stream", false}};
    if (toolsEnabled()) {
        const QJsonArray tools = toolsSchema();
        if (!tools.isEmpty())
            body.insert(QStringLiteral("tools"), tools);
    }
    // Степень размышлений — это бюджет ответа: отдельного параметра
    // «глубина» нет, max_tokens ограничивает длину цепочки.
    const int tokens = m_settings.effortTokens() > 0 ? m_settings.effortTokens()
                                                    : m_settings.maxTokens;
    if (tokens > 0)
        body.insert(QStringLiteral("max_tokens"), tokens);
    // Reasoning-модели не поддерживают temperature/top_p — параметры игнорируются, лишнее не шлём.
    if (m_settings.temperature >= 0 && !m_settings.reasoning())
        body.insert(QStringLiteral("temperature"), m_settings.temperature);
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

// Разбор ответа: handleStep отдаёт уже разобранный JSON, чтобы тело ответа
// (оно бывает в сотни килобайт) не парсилось второй раз.
void ChatController::handleReply(const QJsonObject &root, QNetworkReply *reply, int row)
{
    QString answer;
    QString thinking;
    const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    if (!choices.isEmpty()) {
        // У reasoning-моделей мысль приезжает в reasoning_content, ответ — в content.
        // В историю уходит только content: доки требуют не возвращать reasoning.
        const QJsonObject message = choices.first().toObject()
                                        .value(QStringLiteral("message"))
                                        .toObject();
        answer = message.value(QStringLiteral("content")).toString();
        thinking = message.value(QStringLiteral("reasoning_content")).toString();
    }

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError) {
        QString reason = root.value(QStringLiteral("error"))
                             .toObject()
                             .value(QStringLiteral("message"))
                             .toString();
        if (reason.isEmpty())
            reason = reply->errorString();
        // Подсказка статуса уже начинается со сло́ва «ошибка» — не двоим.
        const QString hint = statusHint(status);
        answer = QStringLiteral("%1%2%3")
                     .arg(hint,
                          hint.startsWith(QStringLiteral("ошибка")) ? QStringLiteral(": ")
                                                                     : QStringLiteral(" — "),
                          reason);
        setStatus(hint);
    } else if (answer.trimmed().isEmpty()) {
        answer = thinking.isEmpty()
                     ? QStringLiteral("Модель вернула пустой ответ.")
                      : QStringLiteral("content пустой: весь ответ ушёл в размышления — "
                                       "поднимите «Предел ответа» в настройках AI.");
        setStatus(QStringLiteral("пустой ответ"));
    } else {
        setStatus(defaultStatus());
    }

    // Текст, мысли и блоки markdown пишутся одной точкой (guard внутри).
    // Размышления приезжают вместе с ответом (stream выключен), поэтому их
    // длительность — это время всего запроса: модель сначала думает, потом пишет.
    const int thinkingMs = thinking.trimmed().isEmpty() || !m_stepClock.isValid()
                               ? 0
                               : int(m_stepClock.elapsed());
    // Блоки markdown для длинного ответа считаются в потоке агента: UI-поток
    // в это время продолжает рисовать ленту и редактор.
    applyAnswer(row, answer.trimmed(), thinking.trimmed(), thinkingMs);
}

void ChatController::setProjectRoot(const QString &root)
{
    // Пустая строка — проекта нет: инструменты агента в этом случае не предлагаем.
    const QString clean = root.trimmed().isEmpty() ? QString() : QDir(root).absolutePath();
    if (clean == m_projectRoot)
        return;
    m_projectRoot = clean;
    emit projectRootChanged();
}

bool ChatController::toolsEnabled() const
{
    return m_settings.mode == QLatin1String("agent") && !m_projectRoot.isEmpty()
           && QFileInfo(m_projectRoot).isDir();
}

QJsonArray ChatController::toolsSchema() const
{
    const auto makeTool = [](const QString &name, const QString &description,
                             const QJsonObject &properties, const QJsonArray &required) {
        return QJsonObject{
            {QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("function"),
             QJsonObject{
                 {QStringLiteral("name"), name},
                 {QStringLiteral("description"), description},
                 {QStringLiteral("parameters"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                              {QStringLiteral("properties"), properties},
                              {QStringLiteral("required"), required}}}}}};
    };

    const QJsonObject pathProperty{
        {QStringLiteral("type"), QStringLiteral("string")},
        {QStringLiteral("description"), QStringLiteral("путь относительно корня проекта")}};

    QJsonArray tools;
    tools.append(makeTool(
        QStringLiteral("list_dir"),
        QStringLiteral("Список файлов и каталогов (без рекурсии)."),
        QJsonObject{{QStringLiteral("path"), pathProperty}}, QJsonArray{}));
    tools.append(makeTool(
        QStringLiteral("read_file"),
        QStringLiteral("Прочитать ДИАПАЗОН строк файла (нумерация с 1, максимум 400 строк "
                       "за раз). Всегда указывай start_line и end_line: файл длиннее 600 "
                       "строк без диапазона не читается — сначала file_skeleton, потом "
                       "нужный кусок."),
        QJsonObject{{QStringLiteral("path"), pathProperty},
                    {QStringLiteral("start_line"),
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                    {QStringLiteral("end_line"),
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}},
        QJsonArray{QStringLiteral("path")}));
    tools.append(makeTool(
        QStringLiteral("file_skeleton"),
        QStringLiteral("Карта файла: сигнатуры классов, функций и свойств с номерами строк "
                       "(C++, QML, Python, JS/TS, Markdown). Дешевле полного чтения: "
                       "сначала скелет, потом read_file нужного диапазона."),
        QJsonObject{{QStringLiteral("path"), pathProperty}},
        QJsonArray{QStringLiteral("path")}));
    tools.append(makeTool(
        QStringLiteral("search_text"),
        QStringLiteral("Найти подстроку в исходниках проекта без учёта регистра."),
        QJsonObject{{QStringLiteral("query"),
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                    {QStringLiteral("path"), pathProperty}},
        QJsonArray{QStringLiteral("query")}));

    // Вопрос пользователю доступен при любом доступе: это не правка файлов,
    // а пауза хода. Цикл останавливается до ответа (см. startAskUser).
    tools.append(makeTool(
        QStringLiteral("ask_user"),
        QStringLiteral("Задать пользователю уточняющий вопрос и дождаться ответа. "
                       "Варианты (options) показываются кнопками, пользователь может "
                       "написать свой ответ. Работа останавливается до ответа."),
        QJsonObject{{QStringLiteral("question"),
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                 {QStringLiteral("description"),
                                  QStringLiteral("что именно нужно уточнить")}}},
                    {QStringLiteral("options"),
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                                 {QStringLiteral("description"),
                                  QStringLiteral("2–4 коротких варианта ответа")},
                                 {QStringLiteral("items"),
                                  QJsonObject{{QStringLiteral("type"),
                                               QStringLiteral("string")}}}}}},
        QJsonArray{QStringLiteral("question")}));

    // Запись — только при доступе «Полный»: в режиме «Спрашивать» модель объясняет текстом.
    if (m_settings.access == QLatin1String("full")) {
        tools.append(makeTool(
            QStringLiteral("edit_file"),
            QStringLiteral("Точечная правка: заменить фрагмент find на replace, не переписывая "
                           "файл. find должен встречаться ровно один раз — бери его из "
                           "read_file дословно, с отступами и парой соседних строк."),
            QJsonObject{{QStringLiteral("path"), pathProperty},
                        {QStringLiteral("find"),
                         QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                     {QStringLiteral("description"),
                                      QStringLiteral("точный фрагмент файла как он есть, "
                                                     "вместе с отступами")}}},
                        {QStringLiteral("replace"),
                         QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                        {QStringLiteral("all"),
                         QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")},
                                     {QStringLiteral("description"),
                                      QStringLiteral("заменить все вхождения "
                                                     "(по умолчанию — только однозначное)")}}}},
            QJsonArray{QStringLiteral("path"), QStringLiteral("find"),
                       QStringLiteral("replace")}));
        tools.append(makeTool(
            QStringLiteral("write_file"),
            QStringLiteral("Записать файл целиком (создаёт каталоги). Перезаписывает без "
                           "вопросов. Для правки нескольких строк используй edit_file."),
            QJsonObject{{QStringLiteral("path"), pathProperty},
                        {QStringLiteral("content"),
                         QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}},
            QJsonArray{QStringLiteral("path"), QStringLiteral("content")}));
        // Запуск команд — только при полном доступе: это выполнение произвольного
        // кода на машине пользователя, к тому же класс прав не меньше, чем у записи.
        tools.append(makeTool(
            QStringLiteral("run_command"),
            QStringLiteral("Выполнить shell-команду в корне проекта и вернуть вывод "
                           "(stdout+stderr). Для сборки, тестов, git. Таймаут — до 120 с "
                           "(timeout_sec), вывод больше 256 КБ обрезается, "
                           "повышение прав (sudo) запрещено."),
            QJsonObject{{QStringLiteral("command"),
                         QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                        {QStringLiteral("timeout_sec"),
                         QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}},
            QJsonArray{QStringLiteral("command")}));
    }
    return tools;
}

// Карточка инструмента. Сводка и блоки приходят готовыми из ToolFeed: весь
// разбор markdown живёт в потоке агента, а UI-поток только вставляет строку.
int ChatController::appendToolCard(const QString &name, const ToolFeed &feed, int elapsedMs,
                                   bool ok)
{
    const int row = m_messages.size();
    beginInsertRows(QModelIndex(), row, row);
    Message message;
    message.kind = QStringLiteral("tool");
    message.text = feed.text;
    message.blocks = feed.blocks;
    message.toolName = name;
    message.toolSummary = feed.summary;
    message.toolMs = elapsedMs;
    message.toolOk = ok;
    // В «Подробной» плотности карточки раскрыты сразу — состояние всё равно
    // в модели, делегат его только читает (reuseItems).
    message.toolExpanded = m_settings.density == QLatin1String("detailed");
    m_messages.append(message);
    endInsertRows();
    return row;
}

// Синхронный путь — только для отладочной ленты (CHUI_DEBUG_AI_FEED): в рабочем
// цикле агента вывод всегда готовится в его потоке.
int ChatController::appendToolResult(const QString &name, const QString &output, int elapsedMs,
                                     bool ok)
{
    return appendToolCard(name, prepareToolFeed(output), elapsedMs, ok);
}

// Вывод готовится в потоке агента, карточка вставляется по его finished.
// UI-поток за это время свободен: лента и редактор не замирают ни на шаге
// «прочитай файл», ни на `run_command`, вернувшем мегабайт лога.
void ChatController::appendToolCardAsync(const QString &name, const QString &output,
                                         int elapsedMs, bool ok)
{
    const quint64 seq = ++m_toolSeq;
    auto *watcher = new QFutureWatcher<ToolFeed>(this);
    connect(watcher, &QFutureWatcher<ToolFeed>::finished, this,
            [this, watcher, seq, name, elapsedMs, ok] {
                const ToolFeed feed = watcher->result();
                watcher->deleteLater();
                if (seq != m_toolSeq)
                    return; // ход отменён или начался новый — карточка устарела
                appendToolCard(name, feed, elapsedMs, ok);
            });
    watcher->setFuture(QtConcurrent::run(m_agentPool, prepareToolFeed, output));
}

// Файловые инструменты считаются в пуле потоков, а не в UI-потоке: search_text
// обходит тысячи файлов, read_file читает мегабайты — синхронный вызов замирал
// бы на всё это время. Шаговый цикл продолжается из finished, как и у run_command.
void ChatController::startFileTool(const QJsonObject &call, const QString &name,
                                   const QJsonObject &arguments)
{
    // Снимок контекста: рабочий поток не имеет права читать поля контроллера.
    const ToolContext context{m_projectRoot, m_settings.access};
    const quint64 seq = ++m_toolSeq;

    auto *watcher = new QFutureWatcher<ToolOutcome>(this);
    connect(watcher, &QFutureWatcher<ToolOutcome>::finished, this, [this, watcher, seq, call] {
        const ToolOutcome outcome = watcher->result();
        watcher->deleteLater();

        // Пока задача считалась, мог наступить «стоп» или новый ход: результат
        // устаревшего запуска в чужой шаг не пишем. Сравнение по номеру, а не по
        // указателю — брошенные задачи доживают свой век в пуле потоков.
        if (seq != m_toolSeq)
            return;

        const int elapsedMs = int(m_toolClock.elapsed());
        const QString toolName = call.value(QStringLiteral("function"))
                                     .toObject()
                                     .value(QStringLiteral("name"))
                                     .toString();
        // Тот же журнал, что у SEQ: видно, что инструмент отработал в фоне и
        // сколько занял, — без него асинхронную ветку не проверить из консоли.
        qInfo("[INFO] TOOL %s ok=%d %dms", qUtf8Printable(toolName), int(outcome.ok), elapsedMs);
        if (!m_busy) {
            // Гонка с «стоп»: шаг уже не наш, но карточка остаётся — иначе в ленте
            // был бы вызов без вывода (так же поступает убитая run_command).
            ToolFeed stopped;
            stopped.text = QStringLiteral("```\n[остановлено]\n```");
            stopped.blocks = Markdown::blocks(stopped.text);
            appendToolCard(toolName.isEmpty() ? QStringLiteral("tool") : toolName, stopped,
                           elapsedMs, false);
            return;
        }
        completeCall(call, outcome.output, outcome.feed, elapsedMs, outcome.ok);
        runNextCall();
    });

    // Свой пул агента, а не глобальный: долгий search_text не отнимает потоки
    // у остального приложения и не встаёт в очередь за чужими задачами.
    watcher->setFuture(QtConcurrent::run(m_agentPool, runFileTool, context, name, arguments));
}

// Один завершённый вызов: карточка в ленте + дословный ответ инструмента в
// рабочий диалог шага (без этого следующий запрос упрётся в «tool_calls
// missing»). Модели уходит обрезанный вывод — карточка живёт своей жизнью.
void ChatController::completeCall(const QJsonObject &call, const QString &output,
                                  const ToolFeed &feed, int elapsedMs, bool ok)
{
    const QString name = call.value(QStringLiteral("function"))
                             .toObject()
                             .value(QStringLiteral("name"))
                             .toString();
    m_stepMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), call.value(QStringLiteral("id")).toString()},
        {QStringLiteral("content"), clip(output, kToolClipLimit)},
    });
    appendToolCard(name.isEmpty() ? QStringLiteral("tool") : name, feed, elapsedMs, ok);
}

// run_command: вывод бывает в сотни килобайт — карточка готовится в фоне,
// шаговый цикл продолжается из finished (порядок шага не меняется).
void ChatController::completeCallAsync(const QJsonObject &call, const QString &output,
                                       int elapsedMs, bool ok)
{
    const QString name = call.value(QStringLiteral("function"))
                             .toObject()
                             .value(QStringLiteral("name"))
                             .toString();
    m_stepMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), call.value(QStringLiteral("id")).toString()},
        {QStringLiteral("content"), clip(output, kToolClipLimit)},
    });

    const quint64 seq = ++m_toolSeq;
    auto *watcher = new QFutureWatcher<ToolFeed>(this);
    connect(watcher, &QFutureWatcher<ToolFeed>::finished, this,
            [this, watcher, seq, name, elapsedMs, ok] {
                const ToolFeed feed = watcher->result();
                watcher->deleteLater();
                if (seq == m_toolSeq)
                    appendToolCard(name.isEmpty() ? QStringLiteral("tool") : name, feed,
                                   elapsedMs, ok);
                // Шаговый цикл продолжается только из finished: следующий вызов
                // стартует после того, как карточка этого уже в ленте.
                if (m_busy)
                    runNextCall();
                else if (seq == m_toolSeq)
                    setBusy(false);
            });
    watcher->setFuture(QtConcurrent::run(m_agentPool, prepareToolFeed, output));
}

// Пустая строка — команду запускать можно, иначе причина отказа. Отказ уходит
// модели текстом: она поправит вызов, а пользователь увидит, почему нельзя.
QString ChatController::commandRefusal(const QString &command) const
{
    const QString trimmed = command.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("пустая команда");
    if (m_settings.access != QLatin1String("full"))
        return QStringLiteral("запуск команд запрещён: доступ «Спрашивать». "
                              "Предложи команду текстом.");
    // Повышение прав — единственная проверка, которая не про политику доступа,
    // а про безопасность машины: sudo в неинтерактивном процессе всё равно
    // повиснет на запросе пароля.
    static const QRegularExpression elevated(
        QStringLiteral("(^|[\\s;&|])(sudo|su|doas|pkexec)([\\s;&|]|$)"));
    if (elevated.match(trimmed).hasMatch())
        return QStringLiteral("команды с повышением прав (sudo/su/doas/pkexec) агент не "
                              "выполняет: покажи её текстом, пользователь запустит сам");
    return {};
}

void ChatController::startCommand(const QString &command, const QJsonObject &call, int timeoutMs)
{
    const QString refusal = commandRefusal(command);
    if (!refusal.isEmpty()) {
        qInfo("[INFO] COMMAND refused: %s", qUtf8Printable(refusal.left(60)));
        completeCallAsync(call, refusal, 0, false);
        return;
    }

    m_commandCall = call;
    m_commandText = command;
    m_commandOutput.clear();
    m_commandTruncated = false;
    m_commandTimedOut = false;
    m_commandTimeoutMs = timeoutMs;

    m_command = new QProcess(this);
    m_command->setWorkingDirectory(m_projectRoot);
    m_command->setProcessEnvironment(commandEnvironment());
    // stdout и stderr в один поток: модели важен порядок, а не канал.
    m_command->setProcessChannelMode(QProcess::MergedChannels);
#ifdef Q_OS_UNIX
    // Своя группа процессов: «стоп» и таймаут убивают и потомков — make → gcc
    // не должны доживать до конца сборки после того, как пользователь ушёл.
    m_command->setChildProcessModifier([] { ::setsid(); });
#endif
    connect(m_command, &QProcess::readyRead, this, &ChatController::drainCommand);
    connect(m_command, &QProcess::finished, this,
            [this](int exitCode, QProcess::ExitStatus status) {
                // Вывод после finished дочитываем: хвост мог прийти вместе с ним.
                drainCommand();
                finishCommand(exitCode, status == QProcess::CrashExit, QString());
            });
    connect(m_command, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || !m_command)
            return;
        const QString reason = m_command->errorString();
        finishCommand(-1, false, reason);
    });

    if (!m_commandTimeout) {
        m_commandTimeout = new QTimer(this);
        m_commandTimeout->setSingleShot(true);
        connect(m_commandTimeout, &QTimer::timeout, this, [this] {
            if (!m_command)
                return;
            qInfo("[INFO] COMMAND timeout %dms", m_commandTimeoutMs);
            // Гасим процесс и закрываем вызов сами: после SIGKILL группе
            // finished может уже не прийти, а карточка с «таймаут» нужна.
            abortCommand();
            finishCommand(-1, true, QString());
        });
    }
    m_commandTimeout->start(timeoutMs);
    m_command->start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), command});
}

// Чтение порциями: `yes` или `cat` мегабайтного лога не должны съесть память.
// Потолок — kMaxCommandBytes, о срезе честно пишем в карточке.
void ChatController::drainCommand()
{
    if (!m_command)
        return;
    m_commandOutput += m_command->readAllStandardOutput();
    if (m_commandOutput.size() <= kMaxCommandBytes)
        return;
    m_commandOutput.truncate(kMaxCommandBytes);
    m_commandTruncated = true;
}

void ChatController::finishCommand(int exitCode, bool timedOut, const QString &startError)
{
    if (m_commandTimeout)
        m_commandTimeout->stop();
    if (m_command) {
        QProcess *process = m_command;
        m_command = nullptr;
        process->disconnect(this);
        process->deleteLater();
    }

    const QJsonObject call = m_commandCall;
    m_commandCall = QJsonObject();
    const int elapsedMs = int(m_toolClock.elapsed());

    QString output = QString::fromUtf8(m_commandOutput);
    if (m_commandTruncated)
        output += QStringLiteral("\n… вывод обрезан");
    if (!startError.isEmpty())
        output = QStringLiteral("не запустилось: %1").arg(startError);
    else if (timedOut)
        output = QStringLiteral("таймаут %1 с").arg(qMax(1, m_commandTimeoutMs / 1000));

    const bool ok = startError.isEmpty() && !timedOut && exitCode == 0;
    qInfo("[INFO] COMMAND exit=%d ok=%d %dms", exitCode, int(ok), elapsedMs);
    completeCallAsync(call, output, elapsedMs, ok);
}

// Убивает команду вместе с её группой процессов (таймаут, «стоп», новый ход).
void ChatController::abortCommand()
{
    if (m_commandTimeout)
        m_commandTimeout->stop();
    if (!m_command)
        return;
    QProcess *process = m_command;
    m_command = nullptr;
    process->disconnect(this);
    process->kill();
    process->deleteLater();
}

// Вызовы шага идут строго по очереди: следующий стартует из finished
// предыдущего, поэтому порядок карточек совпадает с порядком calls.
void ChatController::runNextCall()
{
    if (!m_busy)
        return; // ход отменён: новый шаг начинать не для кого
    if (m_callIndex >= m_calls.size()) {
        postStep();
        return;
    }

    const QJsonObject call = m_calls.at(m_callIndex++).toObject();
    const QJsonObject function = call.value(QStringLiteral("function")).toObject();
    const QString name = function.value(QStringLiteral("name")).toString();
    const QJsonObject arguments =
        QJsonDocument::fromJson(function.value(QStringLiteral("arguments")).toString().toUtf8())
            .object();

    setStatus(QStringLiteral("шаг %1 · %2").arg(m_step).arg(name));
    m_toolClock.start();

    if (name == QLatin1String("ask_user")) {
        // Не в пул потоков и не в команду: вопрос — это пауза шага, а вывод
        // инструмента появится только после ответа пользователя.
        startAskUser(call, arguments);
        return;
    }
    if (name == QLatin1String("run_command")) {
        // Модель просит таймаут в секундах; больше потолка инструмента не даём.
        const int seconds = arguments.value(QStringLiteral("timeout_sec")).toInt(0);
        const int timeoutMs = seconds > 0
                                  ? qBound(1000, seconds * 1000, kCommandMaxTimeoutMs)
                                  : kCommandDefaultTimeoutMs;
        startCommand(arguments.value(QStringLiteral("command")).toString(), call, timeoutMs);
        return;
    }
    // Файловые инструменты считает пул агента: обход проекта и чтение файлов
    // не должны занимать UI-поток.
    startFileTool(call, name, arguments);
}

void ChatController::postStep()
{
    QNetworkRequest request{QUrl(m_settings.baseUrl + QStringLiteral("/chat/completions"))};
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!m_settings.apiKey.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + m_settings.apiKey.toUtf8());

    // Часы шага: по ним считается длительность размышлений (см. handleReply).
    m_stepClock.start();
    QNetworkReply *reply = m_network->post(request, buildBody());
    m_reply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        // Ответ устарел (новый вопрос или cancel) — молча уходим.
        if (reply != m_reply) {
            reply->deleteLater();
            return;
        }
        m_reply = nullptr;
        handleStep(reply);
        reply->deleteLater();
    });
}

void ChatController::handleStep(QNetworkReply *reply)
{
    const QByteArray payload = reply->readAll();
    const QJsonObject root = QJsonDocument::fromJson(payload).object();
    const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    const QJsonObject message = choices.isEmpty()
                                    ? QJsonObject()
                                    : choices.first().toObject()
                                          .value(QStringLiteral("message"))
                                          .toObject();
    const QJsonArray calls = message.value(QStringLiteral("tool_calls")).toArray();

    // Ошибки сети/прокси разбираем ОТДЕЛЬНО от ответа: handleReply ожидает
    // choices и на HTML-странице прокси выдаст пустой бабл вместо причины.
    if (reply->error() != QNetworkReply::NoError) {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString detail = QString::fromUtf8(payload).left(400).trimmed();
        QString text = reply->errorString();
        if (status > 0)
            text = QStringLiteral("HTTP %1 · %2").arg(status).arg(text);
        if (!detail.isEmpty() && !detail.startsWith(QLatin1Char('<')))
            text += QStringLiteral("\n") + detail;
        // «думает…» гасим: иначе на весь ход остаётся пустой пузырь со спиннером.
        finishAnswerRow();
        appendMessage(QStringLiteral("error"), text);
        setBusy(false);
        return;
    }

    // Текстовый ответ или пустой stub — здесь же, обработчик один.
    if (calls.isEmpty()) {
        if (m_answerRow < 0)
            beginAnswerRow();
        handleReply(root, reply, m_answerRow);
        // Строка закрыта: следующий ход откроет свою (см. beginAnswerRow).
        m_answerRow = -1;
        setBusy(false);
        return;
    }

    // Предела шагов нет: цикл идёт, пока модель сама не отдаст текстовый ответ
    // или пользователь не нажмёт «стоп». Счётчик нужен только для статуса.
    ++m_step;

    // Модели нужно вернуть её же вызов инструмента дословно, иначе следующий шаг
    // упрётся в «assistant message with tool_calls missing».
    m_stepMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), message.value(QStringLiteral("content")).toString()},
        {QStringLiteral("tool_calls"), calls},
    });

    // Модель иногда пишет текст и в шаге с вызовами («сейчас посмотрю…»).
    // Показываем его над карточками, а не выбрасываем; пустую заглушку
    // прошлого шага при этом убираем из ленты.
    const QString preamble = message.value(QStringLiteral("content")).toString().trimmed();
    if (preamble.isEmpty()) {
        removeEmptyAnswerRow();
    } else {
        const QString thinking = message.value(QStringLiteral("reasoning_content")).toString().trimmed();
        const int thinkingMs = thinking.isEmpty() || !m_stepClock.isValid()
                                   ? 0
                                   : int(m_stepClock.elapsed());
        setMessageText(m_answerRow, preamble, thinking, false, thinkingMs);
        if (m_answerRow >= 0)
            m_messages[m_answerRow].preamble = true;
        // Строка преамбулы закрыта: финальный текст шага обязан открыть новую
        // ПОД карточками, иначе он допишется выше них (см. beginAnswerRow).
        m_answerRow = -1;
    }

    // Вызовы шага идут строго по очереди: run_command асинхронный, поэтому
    // следующий инструмент стартует уже из его finished (см. runNextCall).
    m_calls = calls;
    m_callIndex = 0;
    runNextCall();
}
