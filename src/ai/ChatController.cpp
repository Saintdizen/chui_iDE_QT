#include "ai/ChatController.h"

#include "ai/BrowserSession.h"
#include "ai/BrowserTools.h"
#include "ai/ChatImages.h"
#include "ai/ChatThreads.h"
#include "ai/ContextBudget.h"
#include "ai/FileHistory.h"
#include "ai/FileTools.h"
#include "ai/Markdown.h"
#include "ai/ProjectIndex.h"
#include "ai/ProjectRules.h"
#include "ai/PromptOptions.h"
#include "ai/ToolSchema.h"
#include "ai/WebTools.h"
#include "lsp/DiagnosticsModel.h"
#include "lsp/LspManager.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QSet>
#include <QThreadPool>
#include <QRegularExpression>
#include <QTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeDatabase>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <QUrlQuery>

#ifdef Q_OS_UNIX
#include <csignal>
#include <unistd.h>
#endif

#include "ai/ModelCaps.h"

namespace {
// Больше контекста модели всё равно не влезет в окно, а запрос станет дорогим.
constexpr int kContextLimit = 20000;

// Потолок заголовка разговора: список разговоров — одна строка на разговор,
// поэтому и первый вопрос, и имя, вписанное руками, обрезаются одинаково.
constexpr int kThreadTitleLimit = 48;

QString cappedThreadTitle(const QString &title)
{
    const QString line = title.simplified();
    if (line.size() <= kThreadTitleLimit)
        return line;
    return line.left(kThreadTitleLimit - 1) + QChar(0x2026);
}

// Вложения вопроса, как их хранит строка ленты и файл треда: только то, по чему
// запрос собирается заново — путь, имя, тип, размеры и оценка токенов. Байтов и
// превью здесь нет: картинка читается с диска заново, а data URL в файле треда
// дороже самого вопроса.
QVariantList storedAttachments(const QVariantList &attachments)
{
    QVariantList kept;
    for (const QVariant &value : attachments) {
        const QVariantMap file = value.toMap();
        const QString path = file.value(QStringLiteral("path")).toString();
        if (path.isEmpty())
            continue;
        QVariantMap entry;
        entry.insert(QStringLiteral("path"), path);
        const QString name = file.value(QStringLiteral("name")).toString();
        entry.insert(QStringLiteral("name"), name.isEmpty() ? QFileInfo(path).fileName() : name);
        const QString type = file.value(QStringLiteral("type")).toString();
        entry.insert(QStringLiteral("type"), type.isEmpty() ? QStringLiteral("file") : type);
        // Числа нужны только ChatImages: без них бюджет хода пришлось бы
        // считать повторным чтением файла.
        for (const QString &key : {QStringLiteral("width"), QStringLiteral("height"),
                                   QStringLiteral("tokens"), QStringLiteral("sizeBytes")}) {
            const int number = file.value(key).toInt();
            if (number > 0)
                entry.insert(key, number);
        }
        kept.append(entry);
    }
    return kept;
}

// Почему уровня размышлений нет, хотя он записан в ai.ini или задан
// CHUI_AI_EFFORT: быстрая модель думать не умеет, и молчать об этом нельзя —
// человек ищет настройку, которой уже нет (TASKS.md, «Сброс уровня молчит»).
QString effortResetNote()
{
    return QStringLiteral("уровень размышлений сброшен: выбранная модель не думает — "
                          "включите думающую: «reason»/«think» в имени или поддержка "
                          "reasoning у провайдера.");
}
// Ключ уходит в заголовке Authorization, и вопрос — телом запроса. По открытому
// http к удалённому хосту и то, и другое видно любому в сети; локальный сервер
// (ollama, llama.cpp) — обычное дело, и предупреждения он не заслуживает.
// Заметка для человека, а не запрет: поставить https за прокси — его выбор.
QString plainHttpNote(const AiSettings &settings)
{
    if (settings.apiKey.isEmpty())
        return QString();
    const QUrl url(settings.baseUrl);
    // Молчим про всё, кроме открытого http: https канал шифрует, а адрес без
    // схемы разбирается как путь (хост пуст — его отсеет проверка ниже).
    // Прежняя проверка была перевёрнута: «http://» выходил отсюда молча, а
    // «https://» доходил до предупреждения — заметка ругалась на безопасный
    // путь и молчала про опасный.
    if (url.scheme().compare(QLatin1String("http"), Qt::CaseInsensitive) != 0)
        return QString();
    if (url.host().isEmpty() || WebTools::isLocalHost(url.host()))
        return QString();
    return QStringLiteral("ключ и вопросы идут по открытому http на %1 — в этой сети их видно. "
                          "Для удалённой базы нужен https.")
        .arg(url.host());
}

// Окно истории — по сообщениям, которые реально уходят модели (см.
// composeMessages): служебные строки ленты и карточки инструментов в счёт
// не идут, иначе ход с десятком карточек съедал окно и предыдущий вопрос
// уже не ехал в запрос.
constexpr int kHistoryLimit = 20;
// Стриминг (см. readStream): как часто дописывать накопленный текст в ленту.
// Мерка — пересборка вёрстки: на каждую дельту она дороже самого ответа.
constexpr int kStreamPaintMs = 80;
// Повтор шага при 429/5xx и обрыве сети (см. scheduleRetry): всего попыток
// три — первая и две повторных, пауза удваивается с каждой.
constexpr int kMaxTries = 3;
constexpr int kRetryBaseMs = 1000;
// Сжатие контекста (см. ChatController::compactContext). Сводка — не ответ
// человеку: 800 токенов хватает на «что просили, что читали, что правили,
// чем кончилось»; дамп входа и одна запись в нём тоже под потолком, иначе
// сама сводка стоила бы как несжатая история.
constexpr int kCompactMaxTokens = 800;
constexpr int kCompactDumpLimit = 24000;
constexpr int kCompactEntryLimit = 1200;
// Потолок одного файла контекста (вложение, упоминание): мегабайтный лог
// не должен превратить вопрос в дорогой запрос. Режем по байтам ДО декодирования.
constexpr qsizetype kContextFileLimit = 256 * 1024;
// Потолок выделения в шапке шага: выделить можно и весь файл, а платим за это
// на каждом шаге цикла. Путь и диапазон строк едут всегда — они короткие.
constexpr qsizetype kSelectionLimit = 2000;
// Потолки поиска по переписке: список в ленте — навигация, а не отчёт,
// а каждый сниппет — строка целиком, поэтому и окно вокруг совпадения конечное.
constexpr int kSearchLimit = 200;
constexpr int kSnippetLimit = 120;
// Содержимое файла контекста. Ошибки чтения не всплывают в ленту: файл мог
// исчезнуть между выбором в композере и отправкой — тогда он просто не едет.
QString readContextFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromUtf8(file.read(kContextFileLimit));
}

// Строка с совпадением: сниппет для списка и границы совпадения в нём —
// подсветку рисует QML по готовому html, а не ищет подстроку второй раз.
struct LineHit
{
    QString line; // строка целиком, обрезанная по краям и длине
    int from = 0; // начало совпадения в line
    int to = 0;   // конец, не включая
};

// Совпадение без учёта регистра — в первой подходящей строке текста.
// Строка обрезается окном вокруг совпадения: в выводе инструмента бывают
// и минифицированные строки, где начало строки совпадения не показывает.
bool findLineHit(const QString &text, const QString &needle, LineHit *hit)
{
    const int at = text.indexOf(needle, 0, Qt::CaseInsensitive);
    if (at < 0)
        return false;
    const int lineStart = text.lastIndexOf(QLatin1Char('\n'), at) + 1;
    int lineEnd = text.indexOf(QLatin1Char('\n'), at);
    if (lineEnd < 0)
        lineEnd = text.size();
    QString line = text.mid(lineStart, lineEnd - lineStart);
    const int local = at - lineStart;
    if (line.size() > kSnippetLimit) {
        int window = qMax(0, local - kSnippetLimit / 3);
        if (window + kSnippetLimit > line.size())
            window = qMax(0, line.size() - kSnippetLimit);
        QString cut = line.mid(window, kSnippetLimit);
        if (window > 0)
            cut.prepend(QChar(0x2026));
        if (window + kSnippetLimit < line.size())
            cut.append(QChar(0x2026));
        line = cut;
    }
    // Отступы строки в списке не нужны, а место совпадения пересчитывается
    // после обрезки — иначе подсветка уедет влево.
    line = line.trimmed();
    int from = line.indexOf(needle, 0, Qt::CaseInsensitive);
    if (from < 0)
        from = qBound(0, local, line.size());
    const int to = qMin(line.size(), from + needle.size());
    hit->line = line;
    hit->from = from;
    hit->to = to;
    return true;
}

// Сниппет с подсветкой совпадения: <b> по трём кускам, каждый — своим
// toHtmlEscaped, иначе подстановка тега сдвинула бы позиции.
QString hitHtml(const LineHit &hit)
{
    return hit.line.left(hit.from).toHtmlEscaped() + QStringLiteral("<b>") +
           hit.line.mid(hit.from, hit.to - hit.from).toHtmlEscaped() + QStringLiteral("</b>") +
           hit.line.mid(hit.to).toHtmlEscaped();
}

// Один и тот же файл? Имя активного документа композер присылает без каталога
// (`ChatPanel::contextFile`), а выделение — полным путём того же документа.
// Поэтому сверяем и полный путь (имя с каталогом), и базовое имя: без этого
// «файл уже едет выделением» не отличить от «это другой файл».
bool sameContextFile(const QString &name, const QString &path, const QString &root)
{
    if (name.isEmpty() || path.isEmpty())
        return false;
    const QFileInfo named(QDir(root).absoluteFilePath(name));
    const QFileInfo editor(path);
    if (named.absoluteFilePath() == editor.absoluteFilePath())
        return true;
    return !name.contains(QLatin1Char('/')) && named.fileName() == editor.fileName();
}

// Команды композера. Список — единственный источник правды: QML показывает
// подсказку, C++ проверяет ключ и добавляет инструкцию к system.
const QStringList &composerCommands()
{
    static const QStringList keys = {QStringLiteral("/explain"), QStringLiteral("/fix"),
                                     QStringLiteral("/tests"),   QStringLiteral("/review"),
                                     QStringLiteral("/plan"),    QStringLiteral("/rewrite")};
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
    // /rewrite — правка выделенного промптом (TASKS.md, P2.5): путь, строки и
    // текст выделения уже в шапке шага, поэтому инструкция требует править
    // именно этот файл и именно этот диапазон — и через edit_file, а не через
    // write_file: только тогда правка попадает в снимок хода, в дифф ленты и под
    // «Вернуть как было». Отдельного потока у правки нет — путь записи один.
    if (command == QLatin1String("/rewrite"))
        return QStringLiteral("Команда /rewrite: перепиши выделенный фрагмент так, как просят. "
                              "Правка — только инструментом edit_file по этому файлу и только "
                              "в этих строках: остальной файл не переписывай и не пересоздавай "
                              "его через write_file. Сначала правка, потом одна строка о том, "
                              "что изменилось.");
    return QString();
}
constexpr auto kDefaultBaseUrl = "https://api.deepseek.com";
// Потолок вывода команды в памяти: модели всё равно уйдёт не больше 12 КБ,
// а `yes` или `cat` мегабайтного лога не должны съесть память IDE.
constexpr qsizetype kMaxCommandBytes = 256 * 1024;
// Окно модели: ответ /models главнее таблицы, а окружение главнее обоих.
// У локального сервера окно задаётся при запуске (`-c 8192`) — его не угадает
// ни таблица, ни сервер; а живой DeepSeek в /models называет 1048576 там, где
// в таблице провайдеров стояло 128000 (было в 8 раз меньше правды).
int resolveContextWindow(const QString &model, const QHash<QString, int> &server)
{
    if (!qEnvironmentVariableIsEmpty("CHUI_AI_CONTEXT_TOKENS"))
        return qMax(ContextBudget::kMinWindow,
                    qEnvironmentVariableIntValue("CHUI_AI_CONTEXT_TOKENS"));
    const int told = server.value(model.trimmed());
    if (told > 0)
        return qMax(ContextBudget::kMinWindow, told);
    return ContextBudget::windowForModel(model);
}

// Вывод инструмента перед отправкой модели: у команд снимаем шум (прогресс,
// ANSI, повторы) — см. ContextBudget::compactCommandOutput. Файловые
// инструменты не трогаем: в прочитанном файле повтор строки — это содержание,
// а не спам, и выкидывать его нельзя.
QString compactToolOutput(const QString &name, const QString &output)
{
    if (name == QLatin1String("run_command") || name == QLatin1String("git_diff"))
        return ContextBudget::compactCommandOutput(output);
    return output;
}

// Сколько вывода инструмента уходит модели, а сколько показываем в карточке.
constexpr int kToolClipLimit = 12000;
constexpr int kToolFeedLimit = 4000;
constexpr int kToolFeedLines = 120;
constexpr int kToolSummaryLimit = 72;
// Журнал отпечатков последнего чтения (путь -> sha1): по нему правка без
// base_sha1 видит, что файл изменился после чтения (например, командой). При
// переполнении журнал чистится целиком — записи дороже памяти не стоят.
constexpr int kReadStampsMax = 128;

// Сколько вывода инструмента уходит модели. В карточке он может быть короче
// (её режет prepareToolFeed), но модель получает дословный ответ с этим
// потолком — иначе шаг агента стоит как мегабайтный лог. Счёт в байтах UTF-8,
// как и у файловых инструментов: вывод команды тоже бывает кириллицей.
QString clipForModel(const QString &text)
{
    return FileTools::clipToBytes(text, kToolClipLimit);
}
// Карточка ask_user: какой длины может быть ответ. Варианты и их потолки —
// в PromptOptions (проверяются тестами), здесь только ответ пользователя.
constexpr int kPromptAnswerLimit = 2000;
// Сколько ждём ответа на ask_user. Вопрос без таймаута замораживает шаг
// навсегда (busy = false, цикл не продолжается), а ход к этому моменту уже
// стоит денег. 15 минут — с большим запасом: человек мог отойти, но и держать
// вечный висяк незачем — по таймауту вопрос уходит как «пропущено».
constexpr int kPromptTimeoutMs = 15 * 60 * 1000;
// Карточка подтверждения вызова (доступ «у каждого вызова»): варианты и потолок
// цели. Кнопки — те же слова, что читает approvalAllowed: по ним и решается,
// разрешено или нет (свой ответ «разрешаю» тоже годится).
const QString kApprovalAllow = QStringLiteral("Разрешить");
const QString kApprovalDeny = QStringLiteral("Отклонить");
// Сколько символов цели видно в шапке карточки: полная команда или адрес
// бывают в абзац, а модели её аргументы и так известны.
constexpr int kApprovalTargetLimit = 160;
// Что уходит модели, если ответа нет (пустой ответ и таймаут). QStringLiteral,
// а не const char*: в строке кириллица, и Latin-1 из UTF-8 её бы испортил.
const QString kNoAnswerText = QStringLiteral("пользователь оставил вопрос без ответа — "
                                             "действуй по своему разумению или предложи план");
// Порог «дёшево разобрать на месте». Markdown::blocks пробегает текст
// посимвольно и с подсветкой кода, для короткой строки это микросекунды —
// зато лента не мигает сырым текстом. Всё, что длиннее, уходит в пул агента.
constexpr int kSyncMarkdownLimit = 1024;
// Команда: дефолтный таймаут и потолок, который просит сама модель.
constexpr int kCommandDefaultTimeoutMs = 60000;
// Сколько агент ждёт ответ rangeFormatting после своей правки. Сервер
// отвечает за десятки миллисекунд; дольше ждать «красоту» незачем — правка
// уже на диске.
constexpr int kFormatTimeoutMs = 3000;
// Сколько агент ждёт диагностику по запросу после своей правки. Сервер отвечает
// за десятки миллисекунд; если он молчит (упал или не умеет) — отдаём то, что
// уже накопилось в модели, а не держим шаг.
constexpr int kDiagnosticsTimeoutMs = 3000;
// Сколько агент ждёт список быстрых правок и правки выбранного действия.
// Сервер отвечает быстро; молчание (сервер объявил codeAction, но не ответил)
// не должно держать шаг.
constexpr int kCodeActionTimeoutMs = 5000;
// Сколько ждём карту файла (documentSymbol) для file_skeleton. Сервер отвечает
// сразу после didOpen; молчание — повод построить свою карту, а не держать шаг
// и не отдавать модели пустоту вместо файла.
constexpr int kSkeletonTimeoutMs = 2500;
constexpr int kCommandMaxTimeoutMs = 120000;

// Оболочка, которой отдаётся команда инструмента. На Unix — /bin/sh -c
// (единственное, что есть всегда); на Windows — cmd.exe /c, иначе run_command
// и git_diff на нём просто не запускаются.
QString shellProgram()
{
#ifdef Q_OS_WIN
    return QStringLiteral("cmd.exe");
#else
    return QStringLiteral("/bin/sh");
#endif
}

QStringList shellArguments(const QString &command)
{
#ifdef Q_OS_WIN
    return {QStringLiteral("/c"), command};
#else
    return {QStringLiteral("-c"), command};
#endif
}

// Путь в shell-команде: одинарные кавычки, внутренняя кавычка — через '\''.
// Именно поэтому git_diff собирает команду сам, а не ждёт строку от модели.
QString shellQuote(const QString &text)
{
#ifdef Q_OS_WIN
    // cmd.exe: своих кавычек в пути не бывает, но пробелы — обычное дело.
    QString quoted = text;
    quoted.replace(QLatin1Char('"'), QLatin1String("\"\""));
    return QLatin1Char('"') + quoted + QLatin1Char('"');
#else
    QString quoted = text;
    quoted.replace(QLatin1String("'"), QLatin1String("'\\''"));
    return QLatin1Char('\'') + quoted + QLatin1Char('\'');
#endif
}

// Подсказка по коду ответа DeepSeek: 401 — ключ, 402 — баланс, 429 — лимит и т.д.
QString statusHint(int status)
{
    switch (status) {
    case 400: return QStringLiteral("400 — неверный формат запроса");
    case 401: return QStringLiteral("401 — ключ не принят");
    case 402: return QStringLiteral("402 — кончился баланс");
    case 422: return QStringLiteral("422 — неверные параметры");
    case 429: return QStringLiteral("429 — лимит запросов");
    case 500: return QStringLiteral("500 — сбой сервиса");
    case 503: return QStringLiteral("503 — сервис перегружен");
    default: return QStringLiteral("ошибка запроса");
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
        bool secret = upper.startsWith(QLatin1String("CHUI_")) ||
                      upper.startsWith(QLatin1String("DEEPSEEK_"));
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

// Файловый инструмент + готовый к показу вывод. Разбор markdown делается здесь,
// в рабочем потоке: UI-поток только вставляет готовую карточку.
struct FileToolOutcome
{
    QString output;
    ChatController::ToolFeed feed;
    bool ok = true;
    // Чем вызов обновил журнал чтения (см. FileTools::Result): ключ — путь
    // относительно корня, отпечаток — то, что модель теперь видит.
    QString stampPath;
    QString stamp;
    // Отпечатки целого обзора по маске: read_files называет до 12 файлов
    // в одном ответе, и каждый должен попасть в журнал.
    QHash<QString, QString> stamps;
    // Какие строки изменила запись (с нуля) — диапазон для rangeFormatting.
    int changeStartLine = -1;
    int changeEndLine = -1;
    // Что легло на диск: серверу пора узнать о новом тексте
    // (см. ChatController::notifyLspFilesChanged).
    QStringList writtenPaths;
    // id снимка прежнего текста (ai/FileHistory): по нему карточка
    // предлагает «вернуть как было».
    QString snapshotId;
};

FileToolOutcome runFileTool(const FileTools::Context &context, const QString &name,
                            const QJsonObject &arguments)
{
    const FileTools::Result result = FileTools::run(context, name, arguments);
    return FileToolOutcome{result.output,
                           ChatController::prepareToolFeed(result.output),
                           result.ok && !FileTools::looksLikeError(result.output),
                           result.stampPath,
                           result.stamp,
                           result.stamps,
                           result.changeStartLine,
                           result.changeEndLine,
                           result.writtenPaths,
                           result.snapshotId};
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
        body = QStringList(lines.mid(0, kToolFeedLines)).join(QLatin1Char('\n')) +
               QStringLiteral("\n… лента показывает начало вывода");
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
    : QAbstractListModel(parent), m_ownedNetwork(new QNetworkAccessManager(this)),
      m_network(m_ownedNetwork)
{
    // Источник правды — ini в каталоге конфига (AiSettings), окружение —
    // запасной путь для тех, кто не хочет трогать настройки в окне.
    m_settings = AiSettings::load();
    // Противоречивый конфиг (CHUI_AI_EFFORT=high, а модель в нём — быстрая):
    // уровень размышлений без думающей модели ничего не значит. Сброс не
    // молчит: иначе человек с CHUI_AI_EFFORT=high и быстрой моделью не
    // понимает, почему уровня нет. Файл переписываем только если он есть:
    // иначе первый запуск создавал бы ai.ini ради одной строки.
    if (normalizeEffortForModel()) {
        m_settingsNote = effortResetNote();
        if (QFile::exists(AiSettings::filePath()))
            m_settings.save();
    }
    if (const QString insecure = plainHttpNote(m_settings); !insecure.isEmpty())
        m_settingsNote =
            m_settingsNote.isEmpty() ? insecure : m_settingsNote + QLatin1Char('\n') + insecure;
    // Окно контекста — из таблицы провайдеров (ContextBudget) до первого
    // ответа /models: по нему считается и процент в окне «Информация о сессии»,
    // и порог автосжатия. Серверное окно перекроет таблицу, когда придёт.
    m_contextWindow = resolveContextWindow(m_settings.model, m_windowCaps);

    // Отдельный пул агента: файловые инструменты и подготовка ленты (обрезка,
    // разбор markdown, подсветка кода) считаются здесь, а не в UI-потоке и не
    // в глобальном пуле QtConcurrent, где их мог бы вытеснить кто-то ещё.
    // Один поток: вызовы одного шага и так идут строго по очереди.
    m_agentPool = new QThreadPool(this);
    // Четыре нити, а не одна: пачка независимых read-only вызовов шага
    // (TASKS.md, P2.6) считается одновременно, а разбор markdown и правка
    // шапки инструмента в это же время не должны вставать в очередь за ней.
    m_agentPool->setMaxThreadCount(4);
    m_agentPool->setObjectName(QStringLiteral("agent-tools"));

    // Таймаут вопроса: окружение — для тестов и для тех, кому 15 минут мало
    // или много (0 — ждать сколько угодно, как раньше).
    const int seconds = qEnvironmentVariableIntValue("CHUI_AI_PROMPT_TIMEOUT");
    const bool hasEnv = !qEnvironmentVariableIsEmpty("CHUI_AI_PROMPT_TIMEOUT");
    m_promptTimeoutMs = hasEnv ? qMax(0, seconds) * 1000 : kPromptTimeoutMs;

    // Сеть: таймаут одного вызова и бюджет вызовов на ход — тем же путём через
    // окружение. Без него тест таймаута шёл бы двадцать секунд, а человек с
    // медленным прокси не мог бы поднять потолок.
    const int fetchSeconds = qEnvironmentVariableIntValue("CHUI_AI_FETCH_TIMEOUT");
    m_webTimeoutMs = qEnvironmentVariableIsEmpty("CHUI_AI_FETCH_TIMEOUT")
                         ? WebTools::kFetchTimeoutMs
                         : qMax(0, fetchSeconds) * 1000;
    const int webCalls = qEnvironmentVariableIntValue("CHUI_AI_WEB_CALLS");
    m_webCallBudget = qEnvironmentVariableIsEmpty("CHUI_AI_WEB_CALLS")
                          ? WebTools::kFetchCallsPerTurn
                          : qMax(1, webCalls);
    const int webSeconds = qEnvironmentVariableIntValue("CHUI_AI_WEB_SECONDS");
    m_webBudgetMs = qEnvironmentVariableIsEmpty("CHUI_AI_WEB_SECONDS")
                        ? WebTools::kWebSecondsPerTurn * 1000
                        : qMax(0, webSeconds) * 1000;

    // Браузер: свой бюджет, хотя правила те же. Цена вызова другая — это
    // процесс на сотни мегабайт и секунды работы страницы, а не один GET,
    // и общий счётчик с web_fetch мешал бы обоим.
    const int browserCalls = qEnvironmentVariableIntValue("CHUI_BROWSER_CALLS");
    m_browserCallBudget = qEnvironmentVariableIsEmpty("CHUI_BROWSER_CALLS")
                              ? BrowserTools::kCallsPerTurn
                              : qMax(1, browserCalls);
    const int browserSeconds = qEnvironmentVariableIntValue("CHUI_BROWSER_SECONDS");
    m_browserBudgetMs = qEnvironmentVariableIsEmpty("CHUI_BROWSER_SECONDS")
                            ? BrowserTools::kSecondsPerTurn * 1000
                            : qMax(0, browserSeconds) * 1000;

    // Тик остатка времени на карточке вопроса: раз в секунду, пока вопрос
    // висит. Отдельный таймер, а не QML: карточка живёт в делегате с
    // reuseItems, и её собственный счётчик переехал бы на чужой вопрос.
    m_promptTick = new QTimer(this);
    m_promptTick->setInterval(1000);
    connect(m_promptTick, &QTimer::timeout, this, &ChatController::tickPrompt);

    // Запись разговора на диск отложена: шаг агента дописывает карточки одну за
    // другой, и писать файл на каждую — это мегабайты на диск за один ход.
    // 600 мс тишины — и разговор сохранён; выход, смена треда и clear() пишут
    // сразу, не дожидаясь таймера.
    m_threadSaveTimer = new QTimer(this);
    m_threadSaveTimer->setSingleShot(true);
    m_threadSaveTimer->setInterval(600);
    connect(m_threadSaveTimer, &QTimer::timeout, this, &ChatController::saveThread);

    // Форматирование после правки: сервер обычно отвечает за десятки
    // миллисекунд, но шаг агента не должен ждать его вечно (сервер мог упасть
    // или не уметь rangeFormatting).
    m_formatTimer = new QTimer(this);
    m_formatTimer->setSingleShot(true);
    m_formatTimer->setInterval(kFormatTimeoutMs);
    connect(m_formatTimer, &QTimer::timeout, this, &ChatController::timeoutFormat);

    // Диагностика по запросу: сервер может не ответить (упал, не умеет pull),
    // и вызов инструмента не должен ждать его вечно.
    m_diagTimer = new QTimer(this);
    m_diagTimer->setSingleShot(true);
    m_diagTimer->setInterval(kDiagnosticsTimeoutMs);
    connect(m_diagTimer, &QTimer::timeout, this, &ChatController::timeoutPullDiagnostics);

    // Автопроверка правки: тот же таймаут, что у инструмента diagnostics, —
    // молчащий сервер не должен держать шаг агента.
    m_checkTimer = new QTimer(this);
    m_checkTimer->setSingleShot(true);
    m_checkTimer->setInterval(kDiagnosticsTimeoutMs);
    connect(m_checkTimer, &QTimer::timeout, this, &ChatController::completePostEditCheck);

    // Быстрые правки: те же причины ждать не вечно — сервер может промолчать.
    m_actionTimer = new QTimer(this);
    m_actionTimer->setSingleShot(true);
    m_actionTimer->setInterval(kCodeActionTimeoutMs);
    connect(m_actionTimer, &QTimer::timeout, this, &ChatController::timeoutCodeAction);

    // Карта файла от сервера: не ответил — file_skeleton строит свою (Skeleton),
    // поэтому молчание сервера карту не отменяет, а только меняет источник.
    m_skelTimer = new QTimer(this);
    m_skelTimer->setSingleShot(true);
    m_skelTimer->setInterval(kSkeletonTimeoutMs);
    connect(m_skelTimer, &QTimer::timeout, this, &ChatController::timeoutSkeleton);

    // Хвост стрима (см. flushStreamText): дописываем текст не чаще раза в
    // kStreamPaintMs, но последнюю полученную дельту терять нельзя.
    m_streamPaintTimer = new QTimer(this);
    m_streamPaintTimer->setSingleShot(true);
    m_streamPaintTimer->setInterval(kStreamPaintMs);
    connect(m_streamPaintTimer, &QTimer::timeout, this, [this] {
        if (m_busy)
            flushStreamText(true);
    });

    // Пауза перед повтором шага (см. scheduleRetry): обычный таймер, чтобы
    // «стоп» снимал её вместе с остальным ходом.
    m_retryTimer = new QTimer(this);
    m_retryTimer->setSingleShot(true);
    connect(m_retryTimer, &QTimer::timeout, this, [this] {
        if (!m_busy)
            return;
        postStep();
    });

    m_statusText = defaultStatus();
}

// Подмена транспорта: тестам нужны готовые ответы сервера без сети. Свой
// менеджер при этом остаётся в объекте и возвращается по nullptr.
void ChatController::setTransport(QNetworkAccessManager *manager)
{
    m_network = manager ? manager : m_ownedNetwork;
}

// Агент спрашивает тот же сервер, что и редактор: второй clangd/qmlls на
// проект — лишняя память и расхождение с первым в диагностике.
void ChatController::setLsp(LspManager *lsp)
{
    if (m_lsp == lsp)
        return;
    if (m_lsp)
        disconnect(m_lsp, nullptr, this, nullptr);
    m_lsp = lsp;
    if (!m_lsp)
        return;
    connect(m_lsp, &LspManager::references, this,
            [this](const QString &path, int line, int character, const QVariantList &locations) {
                finishReferences(path, line, character, locations);
            });
    connect(m_lsp, &LspManager::workspaceSymbols, this,
            [this](const QString &query, const QVariantList &items) {
                finishWorkspaceSymbols(query, items);
            });
    // Карта файла: тем же сигналом отвечает сервер и на запрос редактора — свой
    // ответ узнаётся по пути (см. finishDocumentSymbols).
    connect(m_lsp, &LspManager::documentSymbols, this,
            [this](const QString &path, const QVariantList &items) {
                finishDocumentSymbols(path, items);
            });
    connect(m_lsp, &LspManager::callHierarchy, this,
            [this](const QString &path, int line, int character, const QVariantMap &hierarchy) {
                finishCallHierarchy(path, line, character, hierarchy);
            });
    connect(m_lsp, &LspManager::prepareRename, this,
            [this](const QString &path, int line, int character, const QVariantMap &info) {
                finishPrepareRename(path, line, character, info);
            });
    connect(m_lsp, &LspManager::rename, this,
            [this](const QString &path, int line, int character, const QVariantMap &edit) {
                finishRename(path, line, character, edit);
            });
    connect(m_lsp, &LspManager::rangeFormatting, this,
            [this](const QString &path, const QVariantList &edits) { finishFormat(path, edits); });
    // Быстрые правки: тем же сигналом ходит и панель «Проблемы» — по позиции
    // и номеру поколения видно, наш это ответ или чужой.
    connect(m_lsp, &LspManager::codeActions, this,
            [this](const QString &path, int line, int character, const QVariantList &actions) {
                finishCodeActions(path, line, character, actions);
            });
    connect(m_lsp, &LspManager::codeActionEdit, this,
            [this](const QString &path, int line, int character, const QVariantMap &edit) {
                finishCodeActionEdit(path, line, character, edit);
            });
    // Диагностика: push и ответ на запрос приходят разными сигналами (push —
    // в diagnostics(), его читает модель панели), поэтому вызов агента ждёт
    // именно ответ по файлу из m_diagPending (см. finishPullDiagnostics).
    connect(m_lsp, &LspManager::pullDiagnostics, this,
            [this](const QString &path, const QVariantList &items) {
                finishPullDiagnostics(path, items);
            });
}

// Диагностика принадлежит ApplicationController и живёт в UI-потоке; агенту
// нужен только срез, поэтому связи нет — есть указатель, из которого ветка
// `diagnostics` берёт список перед вызовом инструмента.
void ChatController::setDiagnostics(DiagnosticsModel *diagnostics)
{
    m_diagnostics = diagnostics;
}

ChatController::~ChatController()
{
    // Разговор — на диск: закрытие окна не должно стоить последнего хода.
    if (m_threadSaveTimer)
        m_threadSaveTimer->stop();
    saveThread();
    if (m_reply)
        m_reply->abort();
    if (m_balanceReply)
        m_balanceReply->abort();
    abortCommand();
    abortWeb();
    // Браузер агента — процесс Chrome: закрытие окна не должно оставлять его
    // жить в фоне (он держал бы и память, и соединения).
    abortBrowser();
}

int ChatController::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_messages.size();
}

// Вложения строки в виде чипов: имя, путь, тип и ссылка на превью для картинки.
// Файлов здесь не читаем: миниатюру грузит Image (sourceSize), а роль
// спрашивают на каждой пересборке вёрстки.
QVariantList ChatController::attachmentChips(const Message &message) const
{
    QVariantList chips;
    chips.reserve(message.attachments.size());
    for (const QVariant &value : message.attachments) {
        const QVariantMap file = value.toMap();
        const QString path = file.value(QStringLiteral("path")).toString();
        if (path.isEmpty())
            continue;
        const QString type = file.value(QStringLiteral("type")).toString();
        const bool image = type == QLatin1String("image");
        chips.append(QVariantMap{
            {QStringLiteral("name"), file.value(QStringLiteral("name")).toString()},
            {QStringLiteral("path"), path},
            {QStringLiteral("type"), type},
            {QStringLiteral("image"), image},
            // Пустая строка у не-картинки: такой чип показывает имя файла.
            {QStringLiteral("previewUrl"),
             image ? QUrl::fromLocalFile(path).toString() : QString()},
        });
    }
    return chips;
}

QVariant ChatController::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_messages.size())
        return {};

    const Message &message = m_messages.at(index.row());
    switch (role) {
    case KindRole: return message.kind;
    case TextRole: return message.text;
    case ThinkingRole: return message.thinking;
    case PendingRole: return message.pending;
    case BlocksRole: return message.blocks;
    case ToolNameRole: return message.toolName;
    case ToolMsRole: return message.toolMs;
    case ToolOkRole: return message.toolOk;
    case ToolExpandedRole: return message.toolExpanded;
    case ToolSummaryRole: return message.toolSummary;
    case ToolUndoRole: return message.toolUndo;
    case ToolDiffRole: return message.toolDiff;
    case ThinkingExpandedRole: return message.thinkingExpanded;
    case ThinkingMsRole: return message.thinkingMs;
    case PromptOptionsRole: return message.promptOptions;
    case PromptAnsweredRole: return message.promptAnswered;
    case PromptAnswerRole: return message.promptAnswer;
    case PromptApprovalRole: return message.promptApproval;
    case PromptCountdownRole:
        // Остаток времени есть только у висящего вопроса: у закрытой карточки
        // и у старых строк счётчика нет.
        if (message.promptAnswered || index.row() != m_promptRow)
            return QString();
        return promptCountdownText();
    case TruncatedRole: return message.truncated;
    case ToolTargetsRole: return message.toolTargets;
    case AttachmentsRole: return attachmentChips(message);
    default: return {};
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
        {ToolUndoRole, QByteArrayLiteral("toolUndo")},
        {ToolDiffRole, QByteArrayLiteral("toolDiff")},
        {ThinkingExpandedRole, QByteArrayLiteral("thinkingExpanded")},
        {ThinkingMsRole, QByteArrayLiteral("thinkingMs")},
        {PromptOptionsRole, QByteArrayLiteral("promptOptions")},
        {PromptAnsweredRole, QByteArrayLiteral("promptAnswered")},
        {PromptAnswerRole, QByteArrayLiteral("promptAnswer")},
        {PromptApprovalRole, QByteArrayLiteral("promptApproval")},
        {PromptCountdownRole, QByteArrayLiteral("promptCountdown")},
        {TruncatedRole, QByteArrayLiteral("truncated")},
        {ToolTargetsRole, QByteArrayLiteral("toolTargets")},
        {AttachmentsRole, QByteArrayLiteral("attachments")},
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
    // Смена модели руками разъехалась бы с сохранённым набором.
    m_settings.preset.clear();
    // Вместе с набором — и с профилем провайдера: он помнит модель тоже.
    syncProfileName();
    // Ручной выбор быстрой модели — это и есть та модель, в которую вернёт
    // снятие уровня: запоминаем её до того, как normalizeEffortForModel
    // погасит сам уровень (см. AiSettings::setReasoning).
    if (!reasoning())
        m_settings.prevModel = trimmed;
    normalizeEffortForModel();
    m_settings.save();
    // У другой модели другое окно — порог сжатия считается от него.
    m_contextWindow = resolveContextWindow(m_settings.model, m_windowCaps);
    emit contextChanged();
    // Модель сменилась — если про неё сервер уже сказал, понимает ли она
    // картинки, флаг подставляется сразу (если его не выставили руками).
    applyServerVision();
    emit modelChanged();
    emit settingsChanged();
    setStatus(defaultStatus());
}

QStringList ChatController::modelIds() const
{
    // /models — источник правды; запасной список из AiSettings — только пока
    // проверка связи не ответила (пустой конфиг, офлайн).
    return m_availableModels.isEmpty() ? AiSettings::knownModels() : m_availableModels;
}

bool ChatController::reasoningAvailable() const
{
    for (const QString &id : modelIds()) {
        if (isReasoningModel(id))
            return true;
    }
    return false;
}

QString ChatController::reasoningModel() const
{
    for (const QString &id : modelIds()) {
        if (isReasoningModel(id))
            return id;
    }
    return QString();
}

// Правило «модель думает» отдаётся в QML: шторка и значки композера раньше
// держали свои регулярки и расходились с C++ (o3-mini: галочка включала,
// пилюля гасла). Источник один: ответ /models (ModelCaps::thinkingModels),
// а имя — запасной путь для серверов, которые в списке отдают одни id
// (DeepSeek, Ollama): qwen3:8b думает без «reason» в имени, а «…-pro»
// у чужого провайдера может быть обычной моделью.
bool ChatController::isReasoningModel(const QString &id) const
{
    return AiSettings::isReasoningModel(id, m_thinkingCaps);
}

void ChatController::setReasoning(bool on)
{
    if (on == reasoning())
        return;

    // Переключение — это смена id модели, поэтому список берём реальный.
    if (!m_settings.setReasoning(on, modelIds(), m_thinkingCaps)) {
        setSettingsNote(
            on ? QStringLiteral("в списке нет думающей модели — ни по ответу сервера, "
                                "ни по имени; впишите её руками")
               : QStringLiteral(
                     "нет обычной модели для отключения размышлений — выберите её в списке"));
        return;
    }

    normalizeEffortForModel();
    m_settings.save();
    emit modelChanged();
    emit settingsChanged();
    setStatus(defaultStatus());
}

// Выбранная быстрая модель не умеет думать: уровень размышлений при ней
// ничего не значит, поэтому бюджет возвращается в «Авто» (maxTokens из настроек).
// true — уровень действительно сбросили: об этом надо сказать человеку.
bool ChatController::normalizeEffortForModel()
{
    if (reasoning() || m_settings.effort == QLatin1String("auto"))
        return false;
    m_settings.effort = QStringLiteral("auto");
    return true;
}

// Бюджет ответа: уровень размышлений (1024/4096/8192) или maxTokens из настроек,
// урезанный по окну модели. Раньше «Высокая» на модели с окном в 4К слала
// max_tokens=8192 и получала отказ сервера — шаг падал молча (TASKS.md).
int ChatController::responseBudget() const
{
    const int asked =
        m_settings.effortTokens() > 0 ? m_settings.effortTokens() : m_settings.maxTokens;
    return ContextBudget::fitAnswerTokens(asked, m_contextWindow, contextTokens());
}

// Сработал кламп бюджета по окну модели? Сказать человеку — один раз за ход
// (в settingsNote его видно в разделе AI, в журнале — целиком). Молча урезанный
// бюджет — это «Высокая», которая на деле думает как «Низкая» (TASKS.md).
void ChatController::noteClampedBudget()
{
    const int asked =
        m_settings.effortTokens() > 0 ? m_settings.effortTokens() : m_settings.maxTokens;
    const int budget = responseBudget();
    if (asked <= 0 || budget >= asked || m_budgetNoteShown)
        return;
    m_budgetNoteShown = true;
    qInfo("[INFO] BUDGET clamp %d -> %d по окну %d", asked, budget, m_contextWindow);
    setSettingsNote(QStringLiteral("бюджет ответа урезан по окну модели: %1 вместо %2 ток.")
                        .arg(budget)
                        .arg(asked));
}

// Цифры для подсказки пилюли уровня. Заодно видно, что окно модели может
// урезать обещанный бюджет: «1024 / 4096 / 4096 ток.» на маленьком окне.
QString ChatController::effortBudgetText() const
{
    QStringList parts;
    for (const QString &level :
         {QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")}) {
        parts.append(QString::number(ContextBudget::fitAnswerTokens(
            AiSettings::effortTokensFor(level), m_contextWindow, contextTokens())));
    }
    return QStringLiteral("%1 ток.").arg(parts.join(QStringLiteral(" / ")));
}

void ChatController::setMode(const QString &mode)
{
    const QString value = AiSettings::normalizeMode(mode);
    if (value == m_settings.mode)
        return;
    m_settings.mode = value;
    // Ручная правка — это уже свой набор: пилюля пресета не должна больше
    // показывать имя набора, состав которого разошёлся с ним.
    m_settings.preset.clear();
    m_settings.save();
    emit settingsChanged();
    // Набор инструментов зависит от режима — вместе с ним меняется цена схемы.
    emit contextChanged();
}

void ChatController::setAccess(const QString &access)
{
    const QString value = AiSettings::normalizeAccess(access);
    if (value == m_settings.access)
        return;
    m_settings.access = value;
    m_settings.preset.clear();
    m_settings.save();
    emit settingsChanged();
    // Схема инструментов зависит и от доступа (write_file только при full).
    emit contextChanged();
}

void ChatController::setEffort(const QString &effort)
{
    const QString value = AiSettings::normalizeEffort(effort);
    if (value == m_settings.effort)
        return;
    m_settings.effort = value;
    m_settings.preset.clear();
    // Глубина едет двумя путями: параметром reasoning_effort, если сервер сам
    // объявил уровни (см. buildBody), и сменой модели на reasoning-вариант
    // провайдера — для тех, у кого глубина кодируется только id (у живого
    // DeepSeek оба id думают, и модель не меняется). Без такого id уровень
    // остаётся обещанием и пилюля в композере гаснет (см. reasoningAvailable).
    if (value != QLatin1String("auto") && !reasoning() &&
        m_settings.setReasoning(true, modelIds(), m_thinkingCaps)) {
        m_contextWindow = resolveContextWindow(m_settings.model, m_windowCaps);
        applyServerVision();
        emit modelChanged();
        emit contextChanged();
        setStatus(defaultStatus());
    }
    m_settings.save();
    emit settingsChanged();
}

// Флаг vision: сервер без поддержки картинок отвечает 400 на часть image_url,
// и по имени модели этого не видно (llava понимает, deepseek — нет). Пока
// флаг выключен, картинки в запрос не идут вовсе — см. contextImageParts.
// Поставлен руками — значит главнее сервера: см. applyServerVision.
void ChatController::setVision(bool on)
{
    if (on == m_settings.vision && m_settings.visionManual)
        return;
    m_settings.vision = on;
    m_settings.visionManual = true;
    m_settings.save();
    emit settingsChanged();
}

// Уведомления — такая же настройка, как пилюли: сохраняется сразу, чтобы
// выключатель пережил перезапуск (он же в окне настроек AI).
void ChatController::setNotify(bool on)
{
    if (on == m_settings.notify)
        return;
    m_settings.notify = on;
    m_settings.save();
    emit settingsChanged();
}

bool ChatController::visionKnown() const
{
    return m_modelCaps.contains(m_settings.model);
}

// Флаг vision из ответа /models: сервер сам сказал, понимает ли выбранная
// модель картинки (см. ModelCaps). Догадок по имени нет: если сервер молчит,
// флаг остаётся ручным. Ручной выбор человека сервер не перекрывает.
bool ChatController::applyServerVision()
{
    if (m_settings.visionManual || !visionKnown())
        return false;
    const bool images = m_modelCaps.value(m_settings.model);
    if (images == m_settings.vision)
        return false;
    m_settings.vision = images;
    m_settings.save();
    emit settingsChanged();
    qInfo("[INFO] VISION %s from /models", images ? "on" : "off");
    return true;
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
    m_settings.preset.clear();
    m_settings.save();
    applyDensityToFeed(value);
    emit settingsChanged();
}

// Общая часть ручной смены плотности и пресета: «подробная» раскрывает уже
// накопленные карточки и размышления, не дожидаясь новых записей.
void ChatController::applyDensityToFeed(const QString &density)
{
    if (density != QLatin1String("detailed"))
        return;
    for (int row = 0; row < m_messages.size(); ++row) {
        Message &message = m_messages[row];
        bool changed = false;
        if (message.kind == QLatin1String("tool") && !message.toolExpanded) {
            message.toolExpanded = true;
            changed = true;
        }
        if (!message.thinking.isEmpty() && !message.thinkingExpanded) {
            message.thinkingExpanded = true;
            changed = true;
        }
        if (!changed)
            continue;
        const QModelIndex index_ = index(row);
        emit dataChanged(index_, index_, {ToolExpandedRole, ThinkingExpandedRole});
    }
}

// Пилюля пресета: «свой набор» плюс сохранённые пресеты. Ключ — имя набора
// (пусто — свой), подсказка — состав строкой: по коду модели и уровня, что
// выберешь, не догадаться.
QVariantList ChatController::presetOptions() const
{
    QVariantList options;
    options.append(
        QVariantMap{{QStringLiteral("key"), QString()},
                    {QStringLiteral("title"), QStringLiteral("свой набор")},
                    {QStringLiteral("hint"), QStringLiteral("текущие значения пилюль")}});
    for (const AiSettings::Preset &preset : m_settings.presets) {
        options.append(QVariantMap{{QStringLiteral("key"), preset.name},
                                   {QStringLiteral("title"), preset.name},
                                   {QStringLiteral("hint"), preset.summary()}});
    }
    return options;
}

// Применить пресет. Не через сеттеры: они сбрасывают имя активного набора,
// а здесь набор и есть источник значений; кроме того, save() нужен один на
// всю смену режима, а не пять.
void ChatController::setPreset(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed == m_settings.preset)
        return;
    if (trimmed.isEmpty()) {
        // «Свой набор»: состав остаётся как есть, снимается только имя.
        m_settings.preset.clear();
        m_settings.save();
        emit settingsChanged();
        return;
    }
    const AiSettings::Preset *preset = m_settings.presetByName(trimmed);
    if (!preset)
        return;

    const bool otherModel = !preset->model.isEmpty() && preset->model != m_settings.model;
    m_settings.mode = AiSettings::normalizeMode(preset->mode);
    m_settings.access = AiSettings::normalizeAccess(preset->access);
    m_settings.effort = AiSettings::normalizeEffort(preset->effort);
    m_settings.density = AiSettings::normalizeDensity(preset->density);
    if (otherModel) {
        m_settings.model = preset->model;
        // Та же логика, что у ручного выбора: быстрая модель запоминается как
        // та, в которую вернёт снятие уровня размышлений.
        if (!reasoning())
            m_settings.prevModel = m_settings.model;
        normalizeEffortForModel();
    }
    m_settings.preset = trimmed;
    m_settings.save();

    if (otherModel) {
        // У другой модели другое окно — порог сжатия считается от него.
        m_contextWindow = resolveContextWindow(m_settings.model, m_windowCaps);
        applyServerVision();
        emit modelChanged();
    }
    applyDensityToFeed(m_settings.density);
    emit contextChanged();
    emit settingsChanged();
    setStatus(defaultStatus());
}

// «Сохранить набор»: текущие пилюли под именем. Перезапись по имени — пресет
// должен обновляться, а не копиться одинаковыми именами (иначе в меню два
// «агента» и не отличить, какой свежий).
void ChatController::savePreset(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return;
    AiSettings::Preset preset;
    preset.name = trimmed;
    preset.mode = m_settings.mode;
    preset.access = m_settings.access;
    preset.model = m_settings.model;
    preset.effort = m_settings.effort;
    preset.density = m_settings.density;

    bool replaced = false;
    for (AiSettings::Preset &item : m_settings.presets) {
        if (item.name.compare(trimmed, Qt::CaseInsensitive) == 0) {
            item = preset;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        m_settings.presets.append(preset);
    m_settings.preset = trimmed;
    m_settings.save();
    emit settingsChanged();
}

bool ChatController::removePreset(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return false;
    bool removed = false;
    for (int i = m_settings.presets.size() - 1; i >= 0; --i) {
        if (m_settings.presets.at(i).name.compare(trimmed, Qt::CaseInsensitive) == 0) {
            m_settings.presets.removeAt(i);
            removed = true;
        }
    }
    if (!removed)
        return false;
    // Выбранный набор исчез — значения остались у человека в руках, имя снимаем.
    if (m_settings.preset.compare(trimmed, Qt::CaseInsensitive) == 0)
        m_settings.preset.clear();
    m_settings.save();
    emit settingsChanged();
    return true;
}

// Меню профилей: «свои настройки» плюс сохранённые. Подсказка — хост и модель:
// по имени профиля не видно, куда он ведёт, а ключ в подсказку не идёт никогда
// (её видно и на скриншоте, и в журнале).
QVariantList ChatController::profileOptions() const
{
    QVariantList options;
    options.append(
        QVariantMap{{QStringLiteral("key"), QString()},
                    {QStringLiteral("title"), QStringLiteral("свои настройки")},
                    {QStringLiteral("hint"), QStringLiteral("текущие ключ, база и модель")}});
    for (const AiSettings::Profile &profile : m_settings.profiles) {
        options.append(QVariantMap{{QStringLiteral("key"), profile.name},
                                   {QStringLiteral("title"), profile.name},
                                   {QStringLiteral("hint"), profile.summary()}});
    }
    return options;
}

// Переключение профиля — это смена сервера, а не только модели: кроме ключа,
// базы и модели сбрасывается всё, что от этого сервера узнали (/models: id,
// окна, модальности). Иначе пилюля уровня считала бы окно чужой модели.
// Не через applySettings: тот пишет ещё и лимиты ответа, а они — про человека,
// а не про сервер, и save() нужен один на всю смену.
void ChatController::setProfile(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        // «Свои настройки»: сервер остаётся тот же, снимается только имя.
        if (m_settings.profile.isEmpty())
            return;
        m_settings.profile.clear();
        m_settings.save();
        emit settingsChanged();
        return;
    }
    const AiSettings::Profile *profile = m_settings.profileByName(trimmed);
    if (!profile || profile->name == m_settings.profile)
        return;
    // Идёт ход (или висит вопрос): tool_call из ответа одного сервера другому
    // не отправить — у него свои id вызовов, и шаг упадёт на 400. Честнее
    // отказать словами, чем сломать ход.
    if (busy() || promptPending()) {
        setSettingsNote(QStringLiteral("идёт ход — профиль не переключён: "
                                       "смените его после ответа"));
        return;
    }

    const QString previousModel = m_settings.model;
    m_settings.apiKey = profile->apiKey;
    m_settings.baseUrl = AiSettings::normalizeBaseUrl(profile->baseUrl);
    m_settings.model = profile->model;
    m_settings.profile = profile->name;
    // Профиль сменил модель — пресет хода (он тоже про модель) больше не про
    // эти настройки: имя снимаем, значения остаются.
    if (m_settings.model != previousModel)
        m_settings.preset.clear();
    // Быстрая модель запоминается как та, в которую вернёт снятие уровня
    // размышлений (та же логика, что у ручного выбора).
    if (!reasoning())
        m_settings.prevModel = m_settings.model;
    normalizeEffortForModel();
    m_settings.save();

    // Другой сервер — другие модели, окна и модальности: старые ответы /models
    // к нему не относятся.
    m_availableModels.clear();
    m_modelCaps.clear();
    m_thinkingCaps.clear();
    m_effortCaps.clear();
    m_windowCaps.clear();
    m_contextWindow = resolveContextWindow(m_settings.model, m_windowCaps);

    emit availableModelsChanged();
    applyServerVision();
    emit modelChanged();
    emit contextChanged();
    emit settingsChanged();
    setStatus(defaultStatus());
    // Запрос /models нового сервера — тихий: список моделей и окно нужны чату,
    // а не отчёту о связи. В настройках «Проверить» сходит отдельно и скажет
    // словами.
    refreshModelCaps();
    setSettingsNote(QStringLiteral("профиль «%1»: %2").arg(profile->name, profile->summary()));
}

// «Сохранить профиль»: текущие ключ, база и модель под именем. Перезапись по
// имени — профиль должен обновляться, а не копиться одинаковыми пунктами.
void ChatController::saveProfile(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return;
    AiSettings::Profile profile;
    profile.name = trimmed;
    profile.baseUrl = AiSettings::normalizeBaseUrl(m_settings.baseUrl);
    profile.apiKey = m_settings.apiKey;
    profile.model = m_settings.model;

    bool replaced = false;
    for (AiSettings::Profile &item : m_settings.profiles) {
        if (item.name.compare(trimmed, Qt::CaseInsensitive) == 0) {
            // Имя берём из первого сохранения: «DeepSeek» не должен стать
            // «deepseek» только потому, что его набрали с другой раскладкой.
            profile.name = item.name;
            item = profile;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        m_settings.profiles.append(profile);
    m_settings.profile = profile.name;
    m_settings.save();
    emit settingsChanged();
}

bool ChatController::removeProfile(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return false;
    bool removed = false;
    for (int i = m_settings.profiles.size() - 1; i >= 0; --i) {
        if (m_settings.profiles.at(i).name.compare(trimmed, Qt::CaseInsensitive) == 0) {
            m_settings.profiles.removeAt(i);
            removed = true;
        }
    }
    if (!removed)
        return false;
    // Удалённый профиль был активным — ключ, база и модель остаются у человека
    // в руках, снимается только имя.
    if (m_settings.profile.compare(trimmed, Qt::CaseInsensitive) == 0)
        m_settings.profile.clear();
    m_settings.save();
    emit settingsChanged();
    return true;
}

// Ручная правка ключа, базы или модели разъезжается с выбранным профилем: имя
// снимается, а подпись перестаёт обещать не тот сервер.
void ChatController::syncProfileName()
{
    const AiSettings::Profile *active = m_settings.profileByName(m_settings.profile);
    if (!active)
        return;
    if (active->baseUrl == AiSettings::normalizeBaseUrl(m_settings.baseUrl) &&
        active->apiKey == m_settings.apiKey && active->model == m_settings.model)
        return;
    m_settings.profile.clear();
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
                                   const QString &model, int maxTokens, double temperature)
{
    // Модель из шторки могла разойтись с сохранённым набором — тогда пресет
    // больше не про эти настройки: имя снимается, значения остаются.
    const bool otherModel = model.trimmed() != m_settings.model;
    m_settings.apiKey = apiKey.trimmed();
    m_settings.baseUrl = AiSettings::normalizeBaseUrl(baseUrl);
    m_settings.model = model.trimmed();
    // Правка ключа, базы или модели руками — уже не выбранный профиль.
    syncProfileName();
    m_settings.maxTokens = maxTokens;
    m_settings.temperature = temperature;
    if (otherModel)
        m_settings.preset.clear();
    // Настройки приходят из шторки одной кучей: если там выбрана быстрая
    // модель, уровень размышлений от прежней не переносится — и об этом
    // говорим словами, а не молчим (ниже — в settingsNote).
    const bool effortReset = normalizeEffortForModel();
    m_settings.save();
    m_contextWindow = resolveContextWindow(m_settings.model, m_windowCaps);

    emit modelChanged();
    emit settingsChanged();
    emit contextChanged();
    setStatus(defaultStatus());
    QString note = effortReset ? effortResetNote()
                               : (m_settings.isCustomBase() || !m_settings.apiKey.isEmpty()
                                      ? QStringLiteral("сохранено в %1").arg(AiSettings::filePath())
                                      : QStringLiteral("ключ пуст: чат будет просить настройки"));
    if (const QString insecure = plainHttpNote(m_settings); !insecure.isEmpty())
        note = note.isEmpty() ? insecure : note + QLatin1Char('\n') + insecure;
    setSettingsNote(note);
}

void ChatController::testConnection()
{
    probeModels(false);
}

void ChatController::refreshModelCaps()
{
    // Без ключа (и без своей базы) запрос заведомо 401 — как у refreshBalance.
    if (m_settings.apiKey.isEmpty() && !m_settings.isCustomBase())
        return;
    probeModels(true);
}

// Тихая проверка при старте: нужен только ответ (id, глубины, окно, модальности),
// а не слова о связи. Заметку в настройках такой запрос не трогает: человек её
// не просил, а сбой покажет первый же ответ чата.
void ChatController::probeModels(bool silent)
{
    if (m_probe) {
        m_probe->abort();
        m_probe = nullptr;
    }
    m_probeSilent = silent;

    const QString base = m_settings.baseUrl;
    QNetworkRequest request{QUrl(base + QStringLiteral("/models"))};
    if (!m_settings.apiKey.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + m_settings.apiKey.toUtf8());
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("chui_iDE"));

    if (!silent)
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
        qInfo("[INFO] CAPS fail status=%d %s", status, qUtf8Printable(reply->errorString()));
        if (!m_probeSilent)
            setSettingsNote(
                QStringLiteral("нет связи: %1%2")
                    .arg(status > 0 ? statusHint(status) + ": " : QString(), reply->errorString()));
        return;
    }

    const QJsonObject root = QJsonDocument::fromJson(payload).object();
    const QJsonArray models = root.value(QStringLiteral("data")).toArray();
    QStringList ids;
    for (const QJsonValue &value : models)
        ids.append(value.toObject().value(QStringLiteral("id")).toString());

    if (ids.isEmpty()) {
        if (!m_probeSilent)
            setSettingsNote(QStringLiteral("сервер ответил, но моделей в ответе нет"));
        return;
    }

    // Список от сервера — источник правды для выпадушки в настройках:
    // id моделей меняются, хардкодить их не надо.
    ids.sort();
    const bool idsChanged = ids != m_availableModels;
    if (idsChanged)
        m_availableModels = ids;

    // Возможности моделей: часть серверов сообщает их прямо в /models
    // (OpenRouter — architecture.input_modalities и supported_parameters,
    // обёртки llama.cpp/vLLM/Ollama — capabilities). Молчание сервера остаётся
    // молчанием: флаг vision тогда ручной, а «думает» решает имя.
    m_modelCaps = ModelCaps::visionModels(root);
    const bool visionApplied = applyServerVision();
    // Признак «думает» берётся из того же ответа (см. isReasoningModel): от него
    // зависят пилюля уровня и смена модели, поэтому об изменении сообщаем тем же
    // сигналом, что и о списке моделей.
    const QHash<QString, bool> thinkingCaps = ModelCaps::thinkingModels(root);
    const bool capsChanged = thinkingCaps != m_thinkingCaps;
    m_thinkingCaps = thinkingCaps;
    // Уровни глубины и окно контекста — из того же ответа. Без первых уровень
    // размышлений подменялся потолком max_tokens (глубину он не задаёт), без
    // второго окно бралось из таблицы (живой deepseek: 128000 в таблице против
    // 1048576 в ответе сервера).
    m_effortCaps = ModelCaps::effortLevels(root);
    m_windowCaps = ModelCaps::contextWindows(root);
    const int window = resolveContextWindow(m_settings.model, m_windowCaps);
    if (window != m_contextWindow) {
        m_contextWindow = window;
        emit contextChanged();
    }
    if (idsChanged || capsChanged)
        emit availableModelsChanged();

    // Цифры для живого лога: что сервер сказал о моделях (глубина, окно).
    // Без этого тихий запрос при старте был бы неотличим от «ничего не пришло».
    qInfo("[INFO] CAPS model=%s effort=%s window=%d", qUtf8Printable(m_settings.model),
          qUtf8Printable(m_effortCaps.value(m_settings.model).isEmpty()
                             ? QStringLiteral("-")
                             : m_effortCaps.value(m_settings.model).join(QLatin1Char('/'))),
          m_windowCaps.value(m_settings.model));
    if (m_probeSilent)
        return;

    QString note = ids.contains(m_settings.model)
                       ? QStringLiteral("связь есть: %1").arg(ids.join(QStringLiteral(", ")))
                       : QStringLiteral("ключ живой, но модели %1 в списке нет: %2")
                             .arg(m_settings.model, ids.join(QStringLiteral(", ")));
    if (visionKnown()) {
        note += m_settings.vision ? QStringLiteral(" · сервер сообщает: %1 понимает изображения")
                                        .arg(m_settings.model)
                                  : QStringLiteral(" · сервер сообщает: %1 не понимает изображения")
                                        .arg(m_settings.model);
        if (visionApplied)
            note += QStringLiteral(" (флаг «понимает изображения» выставлен сам)");
    }
    if (m_thinkingCaps.contains(m_settings.model)) {
        note += m_thinkingCaps.value(m_settings.model)
                    ? QStringLiteral(" · сервер сообщает: %1 думает").arg(m_settings.model)
                    : QStringLiteral(" · сервер сообщает: %1 не думает").arg(m_settings.model);
    }
    // Уровни глубины и окно — словами: иначе «Высокая» на сервере, который
    // глубину не объявил, обещает то, чего не шлёт (только потолок).
    if (!m_effortCaps.value(m_settings.model).isEmpty())
        note += QStringLiteral(" · глубина: %1")
                    .arg(m_effortCaps.value(m_settings.model).join(QLatin1Char('/')));
    if (m_windowCaps.contains(m_settings.model))
        note += QStringLiteral(" · окно: %1 ток.").arg(m_windowCaps.value(m_settings.model));
    setSettingsNote(note);
}

void ChatController::setSettingsNote(const QString &note)
{
    if (note == m_settingsNote)
        return;
    m_settingsNote = note;
    emit settingsNoteChanged();
}

// Остаток на счёте. Ставки за токены не считаются: провайдер знает свой счёт
// точнее любой арифметики по usage, а у локальных баз цена всё равно нулевая.
void ChatController::refreshBalance()
{
    if (m_balanceReply) {
        m_balanceReply->abort();
        m_balanceReply = nullptr;
    }

    const QString base = m_settings.baseUrl;
    const bool keyless = m_settings.apiKey.isEmpty();
    if (keyless && !m_settings.isCustomBase()) {
        // Без ключа запрос заведомо 401: подсказка полезнее, чем ошибка сети.
        m_balanceBusy = false;
        m_balanceNote = QStringLiteral("ключ не задан: остаток спросить не у кого");
        emit balanceChanged();
        return;
    }

    QNetworkRequest request{QUrl(base + QStringLiteral("/user/balance"))};
    if (!keyless)
        request.setRawHeader("Authorization", "Bearer " + m_settings.apiKey.toUtf8());
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("chui_iDE"));

    QNetworkReply *reply = m_network->get(request);
    m_balanceReply = reply;
    m_balanceBusy = true;
    m_balanceNote = QStringLiteral("спрашиваю %1/user/balance…").arg(base);
    emit balanceChanged();

    // Устаревший ответ (его прервали новым запросом) игнорируется: у aborted-
    // реплая устройство закрыто, а его число всё равно уже неактуально.
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        if (reply != m_balanceReply) {
            reply->deleteLater();
            return;
        }
        handleBalance(reply);
    });
}

void ChatController::handleBalance(QNetworkReply *reply)
{
    if (!reply)
        return;
    reply->deleteLater();
    if (reply == m_balanceReply)
        m_balanceReply = nullptr;
    m_balanceBusy = false;

    if (!reply->isReadable()) {
        emit balanceChanged();
        return;
    }
    const QByteArray payload = reply->readAll();
    if (reply->error() != QNetworkReply::NoError) {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 404) {
            // Штатный случай для Ollama/llama.cpp/OpenAI: такого запроса у них нет.
            m_balanceNote = QStringLiteral("сервер не отдаёт остаток: /user/balance "
                                           "есть у DeepSeek, у остальных — нет");
        } else if (status == 401 || status == 403) {
            // Ключ живой, но счёта не видит: часть прокси пускает к чату и
            // закрывает служебные ручки — это не повод менять ключ.
            m_balanceNote =
                QStringLiteral("остаток закрыт: %1 — %2").arg(status).arg(reply->errorString());
        } else {
            m_balanceNote =
                QStringLiteral("нет связи: %1%2")
                    .arg(status > 0 ? statusHint(status) + ": " : QString(), reply->errorString());
        }
        // Прежний остаток остаётся на месте: он был верен на момент ответа,
        // а пояснение выше говорит, почему он не обновился.
        emit balanceChanged();
        return;
    }

    const AiBalance::Info info = AiBalance::parse(QJsonDocument::fromJson(payload).object());
    if (info.isEmpty()) {
        m_balanceNote = QStringLiteral("сервер ответил, но остатка в ответе нет");
        emit balanceChanged();
        return;
    }

    m_balance = info;
    // is_available = false уже сказано в самой строке остатка (AiBalance::format).
    m_balanceNote.clear();
    emit balanceChanged();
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
    if (prompt.isEmpty())
        return;
    // Занятый ход: вопрос не выбрасывается молча (видно было только то, что
    // стрелка стала «стоп»), а ждёт в очереди и уходит сам — см. setBusy.
    if (m_busy) {
        queueRequest(payload);
        return;
    }

    // Правка своего вопроса: лента откатывается до этой строки, а текст в ней
    // заменяется — второй пары «вопрос-ответ» не появляется (TASKS.md, «Чат»).
    const int rewind = payload.value(QStringLiteral("rewindRow"), -1).toInt();
    if (rewind >= 0) {
        // Строку откатить нельзя (лента уже другая: смена треда, clear) —
        // говорим об этом, а не отправляем вопрос в обход правки.
        if (rewindToQuestion(rewind).isEmpty()) {
            setStatus(QStringLiteral("правка вопроса не отправилась: лента уже другая"));
            return;
        }
        setMessageText(rewind, prompt, QString(), false);
    }

    m_commandHint = normalizeCommand(payload.value(QStringLiteral("command")).toString());
    // При правке контекст берётся из композера: человек правит вопрос сейчас, а
    // не тогда. «Ещё раз» идёт другим входом (retryQuestion) и работает с
    // контекстом самой строки.
    m_contextBlock = contextBlock(payload);
    // Вложения — в том виде, в каком они живут в строке вопроса: отсюда же
    // берутся картинки запроса и оценка их цены.
    m_contextAttachments = storedAttachments(payload.value(QStringLiteral("attachments")).toList());
    m_contextImages = contextImageParts(m_contextAttachments);
    // Оценка «сколько стоит картинка»: пока сервер не ответил usage, индикатор
    // хода показывает её. Тот же отбор, что и у contextImageParts.
    m_attachmentTokens = m_settings.vision ? ChatImages::estimateTokens(m_contextAttachments) : 0;
    emit turnUsageChanged();
    beginTurn(prompt, rewind < 0);
}

// Очередь хода: ровно один отложенный запрос целиком. Второй вопрос за
// прежний срок заменяет первый — его человек набрал позже, и он важнее;
// копить несколько незачем: ход всё равно идёт, и все они ждут одного и того же.
void ChatController::queueRequest(const QVariantMap &payload)
{
    m_queued = payload;
    m_queuedText = payload.value(QStringLiteral("text")).toString().trimmed();
    emit queuedChanged();
}

void ChatController::flushQueued()
{
    if (m_queued.isEmpty() || m_busy)
        return;
    // Пауза ask_user — тоже busy = false, но там ход жив: отложенный вопрос
    // ушёл бы новым ходом и снял карточку, на которую человек ещё не ответил.
    if (m_promptRow >= 0)
        return;
    const QVariantMap payload = m_queued;
    m_queued.clear();
    m_queuedText.clear();
    emit queuedChanged();
    sendRequest(payload);
}

void ChatController::beginTurn(const QString &prompt, bool appendUser)
{
    // Висящий ask_user прошлого хода закрываем: новый вопрос и есть ответ,
    // но старый шаговый цикл уже не продолжится (m_stepMessages ниже
    // обнуляется) — карточка не должна остаться «живой» навсегда.
    if (m_promptRow >= 0)
        closePrompt(QStringLiteral("вопрос снят: задан новый"));

    // Строка вопроса: у обычного хода она добавляется, у правки вопроса и
    // «ещё раз» уже стоит в ленте последней (её оставил rewindToQuestion).
    m_turnRow = appendUser ? appendMessage(QStringLiteral("user"), prompt) : m_messages.size() - 1;
    if (m_turnRow >= 0 && m_turnRow < m_messages.size()) {
        // Контекст и команда хода живут в строке вопроса: по ним правка и
        // «ещё раз» соберут тот же запрос, даже если композер уже другой.
        m_messages[m_turnRow].contextBlock = m_contextBlock;
        m_messages[m_turnRow].command = m_commandHint;
        // Вложения — тоже часть вопроса: без них «ещё раз» и правка после
        // перезапуска ушли бы без картинок (TASKS.md, P2.6).
        m_messages[m_turnRow].attachments = m_contextAttachments;
        // Заголовок разговора — из первого вопроса: в списке разговоров
        // человек ищет дело, а не «Новый разговор».
        if (m_threadTitle.isEmpty()) {
            m_threadTitle = titleFromPrompt(m_messages.at(m_turnRow).text);
            // id заводим здесь, а не при записи: список разговоров отмечает
            // открытый по id, и до первой записи он был бы не отмечен. Сам файл
            // появится с отложенной записью (m_threadSaveTimer).
            if (m_threadId.isEmpty())
                m_threadId = newThreadId();
            // Разговор начат в открытом проекте — это же уйдёт в файл.
            m_threadProject = m_projectRoot;
            emit threadsChanged();
        }
    }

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
    // Счётчик попыток шага: новый ход начинает с первой (см. scheduleRetry).
    m_tryIndex = 1;
    // Ход открыт, пока не дошёл до ответа: только у открытого хода есть что
    // продолжать после перезапуска (см. threadJson).
    m_turnOpen = true;
    // Незавершённый ход из файла этот вопрос заменил: продолжать уже нечего.
    dropResume();
    // Ожидание ссылок прошлого хода нового вопроса не касается: ответ старого
    // запроса в чужой шаг не пишется, поколение вызова сдвигается.
    m_refCall = QJsonObject();
    m_skelCall = QJsonObject();
    m_skelTimer->stop();
    m_callCall = QJsonObject();
    m_renameCall = QJsonObject();
    m_renamePrepared = false;
    // Диагностику по запросу тоже больше не ждём: ответ в отменённый шаг не
    // пойдёт (поколение сдвинуто), а таймер остановим, чтобы не сработал зря.
    m_diagCall = QJsonObject();
    m_diagPending.clear();
    m_diagTimer->stop();
    ++m_toolSeq;
    // Автопроверка правки прошлого хода к новому не относится: её ответ уже
    // не наш, а вызов, которого она ждёт, отменён новым вопросом.
    dropPostEditCheck();
    // Отложенный шаг прошлого хода нового вопроса не касается: если сводка всё
    // ещё в пути, её ответ не должен отправлять второй запрос вместо этого.
    m_compactPending = false;

    // Токены считаются по ходу: новый вопрос — новый счётчик. Замер цены
    // инструментов тоже с нуля: prompt прошлого хода к новому не относится.
    m_turnUsage = ChatUsage::Usage();
    m_stepUsage = ChatUsage::Usage();
    // Сеть — тоже по ходу: бюджет вызовов прошлого хода к новому не относится.
    m_webCalls = 0;
    m_webSpentMs = 0;
    // Браузер: тот же счёт с нуля, но счёт свой.
    m_browserCalls = 0;
    m_browserSpentMs = 0;
    // Про урезанный бюджет ответа в новом ходу говорим заново.
    m_budgetNoteShown = false;
    m_prevPrompt = 0;
    m_toolNames.clear();
    m_toolOutBytes = 0;
    m_toolOutTokens = 0;
    emit turnUsageChanged();

    m_answerRow = beginAnswerRow();
    setBusy(true);
    setStatus(QStringLiteral("думает…"));
    // Новый вопрос — новый бюджет: рабочий диалог прошлого хода уже выброшен
    // строкой выше, а видимая история и сводка остались.
    emit contextChanged();
    postStep();
}

// Откат ленты до строки вопроса — общая часть «ещё раз» и правки вопроса.
// Всё, что появилось после вопроса (ответ, карточки шагов, служебные строки),
// уходит и из ленты, и из рабочего диалога хода: ход начинается заново, и
// второй пары «вопрос-ответ» в истории не остаётся.
QString ChatController::rewindToQuestion(int row)
{
    if (row < 0 || row >= m_messages.size())
        return QString();
    if (m_messages.at(row).kind != QLatin1String("user") || m_messages.at(row).text.isEmpty())
        return QString();

    // Идущий ход сначала отменяем: правка вопроса поверх шага дала бы два хода
    // разом, а отменённый шаг уже не допишет свои карточки в ленту.
    if (m_busy)
        cancel();
    // Карточка вопроса — пауза хода (busy = false), а не его конец: висящий
    // вопрос снимаем, иначе он остался бы живым без своего шага.
    if (m_promptRow >= 0)
        closePrompt(QStringLiteral("вопрос снят: ход отменён"));
    // Ход откатывается к вопросу — незавершённое продолжение к нему не относится.
    m_turnOpen = false;
    dropResume();

    const Message question = m_messages.at(row); // копия: ниже строки удаляются
    // Контекст хода берём из самой строки: активный файл и вложения — часть
    // вопроса, а не сегодняшнее состояние композера.
    m_contextBlock = question.contextBlock;
    m_commandHint = question.command;
    // Вложения — тоже из строки: в ней пути, а не байты base64, поэтому картинки
    // собираются заново для любого вопроса, а не только для последнего.
    m_contextAttachments = question.attachments;
    m_contextImages = contextImageParts(m_contextAttachments);
    m_attachmentTokens = m_settings.vision ? ChatImages::estimateTokens(m_contextAttachments) : 0;

    if (m_messages.size() > row + 1) {
        beginRemoveRows(QModelIndex(), row + 1, m_messages.size() - 1);
        m_messages.resize(row + 1);
        endRemoveRows();
    }
    // Сжатие: вопрос обязан попасть в запрос — m_historyStart сдвигает начало
    // истории вперёд, и вопрос ниже этой границы уехал бы только в сводку.
    m_historyStart = qMin(m_historyStart, row);
    m_turnRow = row;
    m_answerRow = -1;
    emit contextChanged();
    emit turnUsageChanged();
    return question.text;
}

// Текст вопроса строки — для композера: правка начинается с него, а не с
// пустого поля.
QString ChatController::questionText(int row) const
{
    if (row < 0 || row >= m_messages.size())
        return QString();
    const Message &message = m_messages.at(row);
    return message.kind == QLatin1String("user") ? message.text : QString();
}

bool ChatController::retryQuestion(int row)
{
    const QString text = rewindToQuestion(row);
    if (text.isEmpty())
        return false;
    // Вопрос остаётся в ленте один раз: beginTurn с appendUser = false его не
    // добавляет, а ответ и карточки прошлой попытки уже убраны откатом.
    beginTurn(text, false);
    return true;
}

// «Продолжить» у оборванного ответа: досыл без повтора вопроса. Текст ответа
// уже лежит в ленте строкой assistant, значит он уже в истории запроса (см.
// composeMessages) — модели хватает короткой просьбы дописать.
bool ChatController::continueAnswer(int row)
{
    if (m_busy)
        return false;
    if (row < 0 || row >= m_messages.size())
        return false;
    Message &message = m_messages[row];
    if (message.kind != QLatin1String("assistant") || !message.truncated)
        return false;
    // Флаг снимаем: следующий ответ — уже новая строка, а эта больше не
    // обещает кнопку. Без этого она осталась бы и после досыла.
    message.truncated = false;
    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed, {TruncatedRole});
    beginTurn(QStringLiteral("продолжи с места обрыва — вопрос повторять не нужно, "
                             "допиши ответ с того места, где он оборвался"),
              true);
    return true;
}

// Ход оборван сбоем: рабочий диалог шага становится основанием для
// «продолжить». Сделанные вызовы уже в m_stepMessages, а вопрос — в строке
// m_turnRow, поэтому в памяти ход поднимается тем же путём, что и из файла
// треда (см. resumeTurn).
void ChatController::offerResume()
{
    if (m_stepMessages.isEmpty() || m_turnRow < 0 || m_turnRow >= m_messages.size())
        return;
    m_resumeSteps = m_stepMessages;
    m_resumeRow = m_turnRow;
    emit resumeChanged();
}

void ChatController::dropResume()
{
    if (m_resumeSteps.isEmpty() && m_resumeRow < 0)
        return;
    m_resumeSteps = QJsonArray();
    m_resumeRow = -1;
    emit resumeChanged();
}

QString ChatController::resumeHint() const
{
    int steps = 0;
    for (const QJsonValue &step : m_resumeSteps) {
        if (step.toObject().value(QStringLiteral("role")).toString() == QLatin1String("assistant"))
            ++steps;
    }
    return QStringLiteral("ход не доведён: шагов сделано %1").arg(steps);
}

// Продолжение оборванного хода: рабочий диалог шага уже есть (в памяти или
// из файла треда), не хватает только следующего запроса. Вопрос, контекст и
// вложения берутся из строки вопроса — той же, с которой ход начинался.
bool ChatController::resumeTurn()
{
    if (!resumeAvailable() || m_busy)
        return false;
    const int row = m_resumeRow;
    const bool rowOk =
        row >= 0 && row < m_messages.size() && m_messages.at(row).kind == QLatin1String("user");
    const QJsonArray steps = m_resumeSteps;
    // Строки нет (лента уже другая) — продолжать и обещать нечего.
    dropResume();
    if (!rowOk)
        return false;
    if (!isConfigured()) {
        setStatus(QStringLiteral("продолжать нечем: чат не подключён"));
        return false;
    }
    // Висящий ask_user — пауза брошенного хода: продолжение и есть ответ на
    // него, поэтому вопрос снимаем, а не оставляем жить без своего шага.
    if (m_promptRow >= 0)
        closePrompt(QStringLiteral("вопрос снят: ход продолжен"));

    const Message question = m_messages.at(row);
    m_turnRow = row;
    m_answerRow = -1;
    m_contextBlock = question.contextBlock;
    m_commandHint = question.command;
    m_contextAttachments = question.attachments;
    m_contextImages = contextImageParts(m_contextAttachments);
    m_attachmentTokens = m_settings.vision ? ChatImages::estimateTokens(m_contextAttachments) : 0;
    // Сделанные вызовы — из файла: повторять их незачем, иначе модель снова
    // читала бы те же файлы.
    m_stepMessages = steps;
    m_calls = QJsonArray();
    m_callIndex = 0;
    // Номер шага — по сохранённым вызовам: он виден в статусе и в карточках.
    m_step = 0;
    for (const QJsonValue &step : steps) {
        if (step.toObject().value(QStringLiteral("role")).toString() == QLatin1String("assistant"))
            ++m_step;
    }
    m_tryIndex = 1;
    // Счётчики хода начинаются заново: usage прошлых шагов в файл не пишется,
    // а сумма по разговору и так берётся из строк (threadTokens).
    m_turnUsage = ChatUsage::Usage();
    m_stepUsage = ChatUsage::Usage();
    m_webCalls = 0;
    m_webSpentMs = 0;
    m_browserCalls = 0;
    m_browserSpentMs = 0;
    m_budgetNoteShown = false;
    m_prevPrompt = 0;
    m_toolNames.clear();
    m_toolOutBytes = 0;
    m_toolOutTokens = 0;
    m_turnOpen = true;
    emit turnUsageChanged();
    emit contextChanged();

    m_answerRow = beginAnswerRow();
    setBusy(true);
    setStatus(QStringLiteral("продолжает ход…"));
    postStep();
    return true;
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

    // Шапка шага: где сейчас человек. Путь открытого файла и диапазон
    // выделения едут всегда — это снимает «какой файл ты имеешь в виду» и
    // целый read_file. Сам текст выделения приходит только тогда, когда его
    // прислал композер (при включённом контексте активного файла): выделение
    // бывает и на весь файл, а платим за него на каждом шаге.
    const QVariantMap editor = payload.value(QStringLiteral("editor")).toMap();
    const QString editorPath = editor.value(QStringLiteral("path")).toString();
    // Пришёл ли текст выделения: по нему решается, слать ли активный файл целиком.
    bool selectionSent = false;
    if (!editorPath.isEmpty()) {
        const int from = qMax(1, editor.value(QStringLiteral("from")).toInt());
        const int to = qMax(from, editor.value(QStringLiteral("to")).toInt());
        // Путь — от корня проекта, как у references: «../..» модели ничего
        // не говорит о том, куда смотреть.
        QString where = QDir(m_projectRoot).relativeFilePath(editorPath);
        if (where.startsWith(QLatin1String("../")) || QDir::isAbsolutePath(where))
            where = editorPath;
        // Без выделения «тут» — каретка: правило то же, что и у выделения, а
        // без него модель понимала бы «тут» как угодно.
        const bool caret = editor.value(QStringLiteral("empty")).toBool() || from == to;
        block += caret
                     ? QStringLiteral("Открыт файл %1, каретка на строке %2. «Тут» — это она.\n\n")
                           .arg(where)
                           .arg(from)
                     : QStringLiteral("Открыт файл %1, выделены строки %2–%3. «Тут» — это "
                                      "выделение.\n\n")
                           .arg(where)
                           .arg(from)
                           .arg(to);
        QString selection = editor.value(QStringLiteral("text")).toString();
        if (!selection.isEmpty()) {
            if (selection.size() > kSelectionLimit) {
                selection =
                    selection.left(kSelectionLimit) + QStringLiteral("\n… выделение обрезано");
            }
            selectionSent = true;
            block += QStringLiteral("Выделено:\n```\n%1\n```\n\n").arg(selection);
        }
        // «Спросить об этом» из панели «Проблемы»: путь и строка уже в шапке,
        // а без текста ошибки модель искала бы её сама — за свой счёт и не
        // всегда там же.
        const QString diagnostic = editor.value(QStringLiteral("diagnostic")).toString();
        if (!diagnostic.isEmpty())
            block += QStringLiteral("Диагностика в этом месте: %1\n\n").arg(diagnostic);
    }

    // Активный файл: текст приходит из документа, диск может отставать.
    // Если выше уже едет выделение из этого же файла, полный текст не
    // прикладываем: файл шёл бы дважды, а платим за него на каждом шаге.
    // Взамен — строка о том, что остального текста модель не видит.
    const QString activeText = payload.value(QStringLiteral("contextText")).toString();
    if (!activeText.isEmpty()) {
        const QString activeName = payload.value(QStringLiteral("contextName")).toString();
        const QString label = activeName.isEmpty() ? QStringLiteral("без имени") : activeName;
        if (selectionSent && sameContextFile(activeName, editorPath, m_projectRoot))
            block += QStringLiteral("Файл %1 целиком не приложен: выше — выделение из него. "
                                    "Нужен остальной текст — read_file.\n\n")
                         .arg(label);
        else
            block += QStringLiteral("Файл %1:\n```\n%2\n```\n\n").arg(label, activeText);
    }

    // Картинка — не текст: читать PNG как UTF-8 нельзя (в блок попал бы мусор),
    // она едет отдельной частью content (см. contextImageParts), а здесь только
    // говорим модели, что изображение приложено.
    const auto addFiles = [this, &addFile, &block](const QString &key, const QVariantMap &source) {
        const QVariantList files = source.value(key).toList();
        for (const QVariant &value : files) {
            const QVariantMap file = value.toMap();
            const QString path = file.value(QStringLiteral("path")).toString();
            if (path.isEmpty())
                continue;
            const QString name = file.value(QStringLiteral("name")).toString();
            if (file.value(QStringLiteral("type")).toString() == QLatin1String("image")) {
                const QString label = name.isEmpty() ? QFileInfo(path).fileName() : name;
                // Флаг «модель понимает изображения» выключен — картинка не едет
                // (сервер без vision ответил бы 400). Молчать нельзя: человек
                // приложил файл и ждёт, что модель его видит.
                block += m_settings.vision
                             ? QStringLiteral("Изображение %1 приложено к вопросу.\n\n").arg(label)
                             : QStringLiteral("Изображение %1 приложено, но не отправлено: "
                                              "в настройках AI у модели выключены "
                                              "изображения.\n\n")
                                   .arg(label);
                continue;
            }
            addFile(name, path);
        }
    };
    addFiles(QStringLiteral("attachments"), payload);
    addFiles(QStringLiteral("mentions"), payload);

    // Всё вместе не должно раздувать запрос: прежний предел действовал для
    // одного активного файла, теперь — на весь контекст хода. Обрезка молча
    // съела бы половину файла — модели уходит пометка, что она видит часть.
    if (block.size() > kContextLimit) {
        block = block.left(kContextLimit) +
                QStringLiteral("\n… контекст обрезан: часть вложений не влезла");
    }
    return block;
}

// Картинки идут не в текст, а отдельными частями content последнего вопроса:
// {"type":"image_url","image_url":{"url":"data:image/png;base64,…"}}. Так их
// понимает любой OpenAI-совместимый сервер с vision; сервер без него ответит
// 400 — поэтому у модели есть флаг «понимает изображения» в настройках, и при
// выключенном флаге картинки не отправляются вовсе (см. contextBlock).
// Правила потолков (число картинок, байты, токены) — в ChatImages.
QJsonArray ChatController::contextImageParts(const QVariantList &attachments) const
{
    if (!m_settings.vision)
        return QJsonArray();
    return ChatImages::parts(attachments);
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

// Срабатывание таймаута без ожидания: часы в тесте не подкрутить, а
// запоздавшее событие прошлого вопроса проверить надо (см. timeoutPrompt).
bool ChatController::debugFirePromptTimeout(bool stale)
{
    if (m_promptRow < 0)
        return false;
    // 0 не выдавался ни одному вопросу: для stale это заведомо чужое поколение.
    timeoutPrompt(stale ? 0 : m_promptSeq);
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

    // "prompt" — открытая карточка вопроса: проверка вёрстки поля ответа,
    // нумерации вариантов и автофокуса без живой модели.
    if (qEnvironmentVariable("CHUI_DEBUG_AI_FEED") == QLatin1String("prompt")) {
        m_promptRow = appendPrompt(
            QStringLiteral("Переписать `appendMessage` на общий буфер или оставить как есть?"),
            {QStringLiteral("Переписать"), QStringLiteral("Оставить"),
             QStringLiteral("Сначала покажи план")});
        emit promptPendingChanged();
        // Стадия — как в живом ходу (см. startAskUser): на снимке видно
        // селектор с подсвеченным «инструмент» и подсказку про карточку.
        // Остаток времени — как в живом ходу: на снимке видно шапку
        // карточки со счётчиком.
        m_promptSecondsLeft = m_promptTimeoutMs > 0 ? (m_promptTimeoutMs + 999) / 1000 : -1;
        emit dataChanged(index(m_promptRow), index(m_promptRow), {PromptCountdownRole});
        setTurnPhase(QStringLiteral("tool"));
        setStatus(promptWaitStatus());
        return;
    }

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
        "- после `Qt.callLater` проверяйте позицию ещё раз.\n\n"
        // Таблица: на снимке видно шапку, выравнивание колонок и границы строк.
        "| свойство | когда читать | цена |\n"
        "| :--- | :--- | ---: |\n"
        "| `contentHeight` | после вставки строки | 1 кадр |\n"
        "| `atYEnd` | перед прокруткой | 0 |\n"
        "| `contentY` | в `onContentHeightChanged` | 1 кадр |");
    const int row = appendMessage(QStringLiteral("assistant"), answer);
    m_messages[row].thinking =
        QStringLiteral("Смотрю делегат: positionViewAtEnd() двигает позицию раньше, "
                       "чем contentHeight пересчитан по новым делегатам…");
    m_messages[row].thinkingMs = 2400;
    m_messages[row].thinkingExpanded = m_settings.density == QLatin1String("detailed");
    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed, {ThinkingRole, ThinkingMsRole, ThinkingExpandedRole});

    // Строка цены шага — в том же виде, что и в живом ходе (ChatUsage):
    // на снимке проверяется её место над карточками и вёрстка.
    ChatUsage::Usage seeded;
    seeded.prompt = 4200;
    seeded.completion = 380;
    seeded.cached = 3600;
    appendMessage(QStringLiteral("usage"), ChatUsage::formatStep(2, seeded));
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

// Отладочная карточка инструмента (CHUI_DEBUG_UI=chat-tools): шапка с длинной
// сводкой и текст под ней — то, что живой web_fetch приносит с сети. Путь тот
// же, что у шага агента (appendToolResult), поэтому и вёрстка та же.
int ChatController::debugToolResult(const QString &name, const QString &output, int elapsedMs,
                                    bool ok)
{
    return appendToolResult(name, output, elapsedMs, ok);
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
    // Стадия хода — тоже в дампе: селектор в композере проверяется этим,
    // а не глазами по цвету чипа.
    out += QStringLiteral("PHASE %1\n").arg(m_turnPhase);
    // Ответ хода должен оказаться под его карточками: это и есть проверка.
    out += QStringLiteral("ORDER lastAssistant=%1 lastTool=%2 answerBelowTools=%3\n")
               .arg(lastAssistant)
               .arg(lastTool)
               .arg(int(lastAssistant < 0 || lastTool < 0 || lastAssistant > lastTool));
    return out;
}

void ChatController::clear()
{
    // Очистка — это и удаление файла разговора: пустой разговор в списке не
    // нужен, а вернуться к очищенному нечего. id забываем — новый появится с
    // первым вопросом.
    if (m_threadSaveTimer)
        m_threadSaveTimer->stop();
    const QString id = m_threadId;
    m_threadId.clear();
    m_threadTitle.clear();
    m_threadProject.clear();
    dropFeed();
    if (!id.isEmpty())
        ChatThreads::remove(id);
    emit threadsChanged();
}

// Лента и всё, что она значит: очередь, счётчики хода, сжатие, стадия. Общая
// часть «Очистить переписку» и «Новый разговор» — разница только в файле.
void ChatController::dropFeed()
{
    // Очередь — часть разговора и живёт по ленте: отложенный вопрос ушёл бы в
    // пустую ленту сразу после cancel().
    if (!m_queued.isEmpty()) {
        m_queued.clear();
        m_queuedText.clear();
        emit queuedChanged();
    }
    cancel();
    if (!m_messages.isEmpty()) {
        beginResetModel();
        m_messages.clear();
        endResetModel();
    }
    // Чистим и счётчики хода: лента пустая — индикатору токенов считаться не по чему.
    m_turnUsage = ChatUsage::Usage();
    m_stepUsage = ChatUsage::Usage();
    m_attachmentTokens = 0;
    m_turnRow = -1;
    m_answerRow = -1;
    m_promptRow = -1;
    m_contextBlock.clear();
    m_contextAttachments.clear();
    m_contextImages = QJsonArray();
    emit turnUsageChanged();
    // Сжатие живёт по ленте: лента пустая — и сводки больше не нужны.
    m_historyStart = 0;
    m_contextSummary.clear();
    m_compactBefore = 0;
    emit contextChanged();
    // Лента пустая — и хода нет: селектор стадии не должен показывать вчерашнюю.
    setTurnPhase(QStringLiteral("idle"));
    setStatus(defaultStatus());
}

void ChatController::newThread()
{
    // Текущий разговор — на диск: новый начинается с пустой ленты, и вернуться
    // к прежнему можно только через файл.
    if (m_threadSaveTimer)
        m_threadSaveTimer->stop();
    saveThread();
    dropFeed();
    m_threadId.clear();
    m_threadTitle.clear();
    m_threadProject.clear();
    emit threadsChanged();
}

bool ChatController::openThread(const QString &id)
{
    if (id.isEmpty())
        return false;
    if (id == m_threadId)
        return true;

    QString error;
    const QJsonObject root = ChatThreads::read(id, &error);
    if (root.isEmpty()) {
        setStatus(QStringLiteral("разговор не открылся: %1").arg(error));
        return false;
    }

    // Сначала сохраняем и закрываем текущий: переключение не должно терять его ход.
    if (m_busy)
        cancel();
    if (m_threadSaveTimer)
        m_threadSaveTimer->stop();
    saveThread();
    // Отложенный вопрос принадлежал прежнему разговору: в новый он не уйдёт.
    if (!m_queued.isEmpty()) {
        m_queued.clear();
        m_queuedText.clear();
        emit queuedChanged();
    }

    m_threadId = id;
    if (!loadThreadJson(root)) {
        m_threadId.clear();
        m_threadProject.clear();
        setStatus(QStringLiteral("разговор %1 не читается: в файле нет шапки").arg(id));
        return false;
    }
    // Всё, что считается по ходу, к другому разговору не относится: хода здесь
    // нет, а итог по треду берётся из строк (threadTokens).
    m_turnUsage = ChatUsage::Usage();
    m_stepUsage = ChatUsage::Usage();
    m_attachmentTokens = 0;
    m_turnRow = -1;
    m_answerRow = -1;
    m_promptRow = -1;
    m_compactBefore = 0;
    m_contextBlock.clear();
    m_contextAttachments.clear();
    m_contextImages = QJsonArray();
    m_stepMessages = QJsonArray();
    m_calls = QJsonArray();
    setTurnPhase(QStringLiteral("idle"));
    setStatus(defaultStatus());
    emit turnUsageChanged();
    emit threadsChanged();
    return true;
}

bool ChatController::removeThread(const QString &id)
{
    if (id.isEmpty())
        return false;
    const bool removed = ChatThreads::remove(id);
    // Удалили открытый разговор — лента уходит вместе с ним: показывать нечего.
    if (id == m_threadId) {
        if (m_threadSaveTimer)
            m_threadSaveTimer->stop();
        m_threadId.clear();
        m_threadTitle.clear();
        dropFeed();
    }
    emit threadsChanged();
    return removed;
}

// Переименование: заголовок — это первый вопрос, а разговор ищут по смыслу.
// Открытый разговор живёт в памяти (и в его файле), закрытый — только в файле:
// второй путь — «прочитать шапку, поменять одну строку, записать обратно».
bool ChatController::renameThread(const QString &id, const QString &title)
{
    const QString clean = cappedThreadTitle(title);
    if (id.isEmpty() || clean.isEmpty())
        return false;
    if (id == m_threadId) {
        if (m_threadTitle == clean)
            return true;
        m_threadTitle = clean;
        // Пустая лента на диск не пишется — это не ошибка имени (см. saveThread).
        saveThread();
        emit threadsChanged();
        return true;
    }
    QString error;
    QJsonObject root = ChatThreads::read(id, &error);
    if (root.isEmpty())
        return false;
    QJsonObject meta = root.value(QStringLiteral("meta")).toObject();
    meta.insert(QStringLiteral("title"), clean);
    root.insert(QStringLiteral("meta"), meta);
    if (!ChatThreads::write(id, root, &error)) {
        qInfo("[ERROR] THREAD rename %s: %s", qUtf8Printable(id), qUtf8Printable(error));
        return false;
    }
    emit threadsChanged();
    return true;
}

QVariantList ChatController::threads(bool allProjects) const
{
    return threadRows(QString(), allProjects);
}

QVariantList ChatController::searchThreads(const QString &needle, bool allProjects) const
{
    const QString query = needle.trimmed();
    // Пустой запрос — не поиск: список остаётся списком, а не «найдено всё».
    return query.isEmpty() ? threads(allProjects) : threadRows(query, allProjects);
}

// Один путь для списка и для поиска по разговорам: строка списка одна и та же,
// иначе поиск показывал бы свой формат, а список — свой.
// Поиск читает файлы целиком (шапка и лента лежат в одном JSON) — это дешевле,
// чем держать индекс на десяток-другой разговоров, но дороже простого списка,
// поэтому пустой запрос файлы не читает вовсе.
QVariantList ChatController::threadRows(const QString &needle, bool allProjects) const
{
    const bool searching = !needle.isEmpty();
    QVariantList list;
    for (const QString &id : ChatThreads::ids()) {
        const QJsonObject root = ChatThreads::read(id);
        // Испорченный файл в списке не показываем: открыть его всё равно нельзя.
        if (root.isEmpty())
            continue;
        const QJsonObject meta = root.value(QStringLiteral("meta")).toObject();
        // Проект разговора: свои — только своего корня. Разговор без записанного
        // проекта (файл старше поля) виден всегда: иначе после обновления список
        // оказался бы пустым, а разговоры — целыми.
        const QString project = meta.value(QStringLiteral("project")).toString();
        const bool foreign = !project.isEmpty() && project != m_projectRoot;
        if (foreign && !allProjects)
            continue;
        const QString title = meta.value(QStringLiteral("title")).toString();
        QVariantMap row{
            {QStringLiteral("id"), id},
            {QStringLiteral("title"), title.isEmpty() ? QStringLiteral("Новый разговор") : title},
            {QStringLiteral("tokens"), meta.value(QStringLiteral("tokens")).toInt()},
            {QStringLiteral("updated"),
             ChatThreads::formatStamp(meta.value(QStringLiteral("updated")).toString())},
            {QStringLiteral("current"), id == m_threadId},
            // Имя проекта — коротко (последний каталог корня), путь целиком —
            // в подсказке: строка списка и так тесная.
            {QStringLiteral("project"),
             project.isEmpty() ? QString() : QFileInfo(project).fileName()},
            {QStringLiteral("projectPath"), project},
            {QStringLiteral("foreign"), foreign},
            // Строка первого совпадения (−1 — совпадение в заголовке): по ней
            // открытый разговор прокручивается к найденному, а не к началу.
            {QStringLiteral("row"), -1},
            {QStringLiteral("snippet"), QString()},
            {QStringLiteral("html"), QString()},
        };
        if (searching) {
            LineHit hit;
            int matchRow = -1;
            const QJsonArray feed = root.value(QStringLiteral("messages")).toArray();
            for (int i = 0; i < feed.size(); ++i) {
                if (!findLineHit(feed.at(i).toObject().value(QStringLiteral("text")).toString(),
                                 needle, &hit))
                    continue;
                matchRow = i;
                break;
            }
            const bool inTitle = title.contains(needle, Qt::CaseInsensitive);
            if (matchRow < 0 && !inTitle)
                continue;
            if (matchRow >= 0) {
                row.insert(QStringLiteral("row"), matchRow);
                row.insert(QStringLiteral("snippet"), hit.line);
                row.insert(QStringLiteral("html"), hitHtml(hit));
            } else {
                row.insert(QStringLiteral("snippet"),
                           QStringLiteral("совпадение в заголовке разговора"));
            }
        }
        list.append(row);
    }
    return list;
}

// Поиск по переписке: строки ленты с совпадением. Размышления тоже ищем —
// они лежат в том же тексте строки, что видит человек, когда разворачивает
// карточку, и «где я это читал» относится к ним не меньше.
QVariantList ChatController::searchMessages(const QString &needle) const
{
    QVariantList hits;
    const QString query = needle.trimmed();
    if (query.isEmpty())
        return hits;
    for (int row = 0; row < m_messages.size(); ++row) {
        const Message &message = m_messages.at(row);
        LineHit hit;
        if (!findLineHit(message.text, query, &hit) && !findLineHit(message.thinking, query, &hit))
            continue;
        hits.append(QVariantMap{
            {QStringLiteral("row"), row},
            {QStringLiteral("kind"), message.kind},
            {QStringLiteral("tool"), message.toolName},
            {QStringLiteral("snippet"), hit.line},
            {QStringLiteral("html"), hitHtml(hit)},
        });
        if (hits.size() >= kSearchLimit)
            break;
    }
    return hits;
}

int ChatController::threadTokens() const
{
    int total = 0;
    for (const Message &message : m_messages)
        total += message.turnTokens;
    return total;
}

QString ChatController::threadUsageText() const
{
    const int total = threadTokens();
    return total > 0 ? QStringLiteral("тред: %1 ток.").arg(total) : QString();
}

QString ChatController::titleFromPrompt(const QString &prompt) const
{
    const QString line = cappedThreadTitle(prompt);
    return line.isEmpty() ? QStringLiteral("Новый разговор") : line;
}

QString ChatController::newThreadId() const
{
    const QString stamp =
        QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    // Хвост из случайных цифр: два разговора в одну секунду (тест, два окна) иначе
    // перезаписали бы друг друга.
    return stamp + QLatin1Char('-') +
           QString::number(QRandomGenerator::global()->bounded(0x100000), 16);
}

void ChatController::scheduleThreadSave()
{
    if (m_threadSaveTimer && !m_messages.isEmpty())
        m_threadSaveTimer->start();
}

bool ChatController::saveThread()
{
    if (m_threadSaveTimer)
        m_threadSaveTimer->stop();
    // Пустой разговор на диск не пишем: иначе каждый «новый разговор» оставлял
    // бы в списке пустую строку.
    if (m_messages.isEmpty())
        return false;
    if (m_threadId.isEmpty())
        m_threadId = newThreadId();
    // Записанный сейчас разговор принадлежит открытому проекту: свойство
    // шапки (threadProject) и файл говорят одно и то же.
    m_threadProject = m_projectRoot;
    QString error;
    if (!ChatThreads::write(m_threadId, threadJson(), &error)) {
        qInfo("[ERROR] THREAD save %s: %s", qUtf8Printable(m_threadId), qUtf8Printable(error));
        return false;
    }
    emit threadsChanged();
    return true;
}

QJsonObject ChatController::threadJson() const
{
    QJsonArray feed;
    for (const Message &message : m_messages) {
        QJsonObject entry{{QStringLiteral("kind"), message.kind},
                          {QStringLiteral("text"), message.text}};
        if (!message.thinking.isEmpty())
            entry.insert(QStringLiteral("thinking"), message.thinking);
        if (message.thinkingMs > 0)
            entry.insert(QStringLiteral("thinkingMs"), message.thinkingMs);
        if (!message.toolName.isEmpty()) {
            entry.insert(QStringLiteral("tool"), message.toolName);
            entry.insert(QStringLiteral("toolMs"), message.toolMs);
            entry.insert(QStringLiteral("toolOk"), message.toolOk);
            entry.insert(QStringLiteral("toolSummary"), message.toolSummary);
        }
        // Снимок правки: панель «правки хода» работает и после перезапуска —
        // файл и снимок на диске те же, id снимка не менялся.
        if (!message.toolUndo.isEmpty()) {
            entry.insert(QStringLiteral("undo"),
                         QJsonObject{{QStringLiteral("path"), message.toolUndo},
                                     {QStringLiteral("snapshot"), message.toolUndoSnapshot},
                                     {QStringLiteral("stamp"), message.toolUndoStamp}});
        }
        if (!message.promptOptions.isEmpty()) {
            entry.insert(QStringLiteral("promptOptions"),
                         QJsonArray::fromStringList(message.promptOptions));
            entry.insert(QStringLiteral("promptAnswered"), message.promptAnswered);
            entry.insert(QStringLiteral("promptAnswer"), message.promptAnswer);
            // Подтверждение вызова в перечитанном разговоре должно остаться
            // подтверждением, а не превратиться в «вопрос агента».
            if (message.promptApproval)
                entry.insert(QStringLiteral("promptApproval"), true);
        }
        if (message.preamble)
            entry.insert(QStringLiteral("preamble"), true);
        if (message.turnTokens > 0)
            entry.insert(QStringLiteral("turnTokens"), message.turnTokens);
        // Контекст хода и команда: правка вопроса после перезапуска должна
        // собрать тот же запрос.
        if (!message.contextBlock.isEmpty())
            entry.insert(QStringLiteral("context"), message.contextBlock);
        if (!message.command.isEmpty())
            entry.insert(QStringLiteral("command"), message.command);
        // Вложения: пути и размеры, без байтов. Без них «ещё раз» после
        // перезапуска ушёл бы без картинок (TASKS.md, P2.6).
        if (!message.attachments.isEmpty())
            entry.insert(QStringLiteral("attachments"),
                         QJsonArray::fromVariantList(message.attachments));
        feed.append(entry);
    }

    QJsonObject meta{
        {QStringLiteral("title"),
         m_threadTitle.isEmpty() ? QStringLiteral("Новый разговор") : m_threadTitle},
        {QStringLiteral("updated"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {QStringLiteral("tokens"), threadTokens()},
        // Проект разговора: по нему список показывает свои разговоры и прячет
        // чужие. Пишется текущим корнем — разговор, продолженный в другом
        // проекте, переезжает в него, а не остаётся в старом списке.
        {QStringLiteral("project"), m_projectRoot},
        // Границы сжатия — часть разговора: без сводки перечитанная лента
        // отправила бы модели не то, что отправляла до перезапуска.
        {QStringLiteral("historyStart"), m_historyStart},
        {QStringLiteral("summary"), m_contextSummary},
    };
    // Незавершённый ход: рабочий диалог шага (assistant(tool_calls) и ответы
    // инструментов). Пишется только на границе шага — очередь вызовов пуста,
    // иначе в файл попал бы assistant(tool_calls) без ответов инструментов, а
    // такой запрос сервер отвергает. По этому полю resumeTurn продолжает ход
    // после перезапуска (TASKS.md, P2.6).
    // Очередь вызовов должна быть отработана до конца (m_callIndex), а не просто
    // пуста: массив шага живёт до следующего ответа сервера.
    // Живая пауза (вопрос ask_user или подтверждение вызова) — та же дыра:
    // вызов уже снят из очереди (m_callIndex), а ответа инструмента ещё нет.
    // Такой диалог сервер отверг бы на «tool_calls missing», поэтому пауза
    // пишется не как граница шага, а после неё (см. runNextCall).
    // Пачка read-only вызовов — та же дыра: номер в очереди уже сдвинут, а
    // ответов инструментов ещё нет (parallelBusy).
    if (m_turnOpen && m_promptRow < 0 && m_callIndex >= m_calls.size() && !parallelBusy() &&
        !m_stepMessages.isEmpty() && m_turnRow >= 0) {
        meta.insert(QStringLiteral("turn"), QJsonObject{{QStringLiteral("row"), m_turnRow},
                                                        {QStringLiteral("steps"), m_stepMessages}});
    }
    return QJsonObject{{QStringLiteral("v"), 1},
                       {QStringLiteral("meta"), meta},
                       {QStringLiteral("messages"), feed}};
}

bool ChatController::loadThreadJson(const QJsonObject &root)
{
    const QJsonObject meta = root.value(QStringLiteral("meta")).toObject();
    if (meta.isEmpty())
        return false;

    const QJsonArray feed = root.value(QStringLiteral("messages")).toArray();
    QVector<int> longRows;
    beginResetModel();
    m_messages.clear();
    for (const QJsonValue &value : feed) {
        const QJsonObject entry = value.toObject();
        if (entry.isEmpty())
            continue;
        Message message;
        message.kind = entry.value(QStringLiteral("kind")).toString();
        message.text = entry.value(QStringLiteral("text")).toString();
        message.thinking = entry.value(QStringLiteral("thinking")).toString();
        message.thinkingMs = entry.value(QStringLiteral("thinkingMs")).toInt();
        // Живого хода в прочитанном разговоре нет: индикатор «думает…» и
        // счётчик вопроса ask_user к сохранённой ленте не относятся.
        message.pending = false;
        message.toolName = entry.value(QStringLiteral("tool")).toString();
        message.toolMs = entry.value(QStringLiteral("toolMs")).toInt();
        message.toolOk = entry.value(QStringLiteral("toolOk")).toBool(true);
        message.toolSummary = entry.value(QStringLiteral("toolSummary")).toString();
        const QJsonObject undo = entry.value(QStringLiteral("undo")).toObject();
        message.toolUndo = undo.value(QStringLiteral("path")).toString();
        message.toolUndoSnapshot = undo.value(QStringLiteral("snapshot")).toString();
        message.toolUndoStamp = undo.value(QStringLiteral("stamp")).toString();
        message.promptOptions =
            entry.value(QStringLiteral("promptOptions")).toVariant().toStringList();
        message.promptAnswered = entry.value(QStringLiteral("promptAnswered")).toBool();
        message.promptAnswer = entry.value(QStringLiteral("promptAnswer")).toString();
        message.promptApproval = entry.value(QStringLiteral("promptApproval")).toBool();
        message.preamble = entry.value(QStringLiteral("preamble")).toBool();
        message.turnTokens = entry.value(QStringLiteral("turnTokens")).toInt();
        message.contextBlock = entry.value(QStringLiteral("context")).toString();
        message.command = entry.value(QStringLiteral("command")).toString();
        message.attachments =
            storedAttachments(entry.value(QStringLiteral("attachments")).toArray().toVariantList());
        // Развёрнутость — по плотности ленты, как у нового сообщения: свёрнутое
        // в файле не хранится, это состояние показа.
        message.toolExpanded = m_settings.density == QLatin1String("detailed");
        if (message.text.size() <= kSyncMarkdownLimit)
            message.blocks = Markdown::blocks(message.text);
        else
            longRows.append(m_messages.size());
        m_messages.append(message);
    }
    endResetModel();

    m_historyStart = meta.value(QStringLiteral("historyStart")).toInt();
    m_contextSummary = meta.value(QStringLiteral("summary")).toString();
    m_threadTitle = meta.value(QStringLiteral("title")).toString();
    // Проект, с которым работал агент в этом разговоре (пусто — файл старше
    // поля): по нему список делит разговоры на свои и чужие.
    m_threadProject = meta.value(QStringLiteral("project")).toString();
    // Незавершённый ход из файла: его рабочий диалог — основание для
    // «продолжить». Строка вопроса могла не дойти до файла (запись отложена) —
    // тогда продолжать некуда: ход без своего вопроса не соберётся.
    const QJsonObject turn = meta.value(QStringLiteral("turn")).toObject();
    m_resumeSteps = turn.value(QStringLiteral("steps")).toArray();
    m_resumeRow = turn.value(QStringLiteral("row")).toInt(-1);
    const bool resumable = !m_resumeSteps.isEmpty() && m_resumeRow >= 0 &&
                           m_resumeRow < m_messages.size() &&
                           m_messages.at(m_resumeRow).kind == QLatin1String("user");
    if (!resumable)
        dropResume();
    else
        emit resumeChanged();
    // Ведёт ход не этот процесс: загруженный разговор сам ничего не пишет.
    m_turnOpen = false;
    // Длинные тексты разбираются в пуле агента, как у живого хода: лента уже на
    // экране, а блоки доезжают следом.
    for (int row : longRows)
        updateBlocks(row, m_messages.at(row).text);
    emit contextChanged();
    return true;
}

void ChatController::cancel()
{
    // Пауза перед повтором — часть хода: «стоп» снимает и её, а не только
    // висящий запрос (см. scheduleRetry).
    m_retryTimer->stop();
    // Накопленный стрим отменённого шага в ленту больше не поедет.
    resetStream();
    if (m_reply) {
        // Сначала обнуляем: лямбда ответа по этому признаку поймёт, что он устарел.
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        reply->abort();
        reply->deleteLater();
    }
    // Сводка сжатия — тоже ответ сервера, и она тоже устарела вместе с ходом.
    if (m_compactReply) {
        QNetworkReply *reply = m_compactReply;
        m_compactReply = nullptr;
        reply->abort();
        reply->deleteLater();
    }
    // Ждать сводку больше не для кого: отложенный шаг отменён вместе с ходом.
    m_compactPending = false;
    // Команда агента тоже должна умереть: иначе «стоп» оставлял бы дочерний
    // процесс (и всех его потомков) работать в фоне.
    abortCommand();
    // GET сетевого инструмента — тоже: ответ отменённого шага в ленту не нужен,
    // а соединение ни к чему держать открытым после «стоп».
    abortWeb();
    // Браузер после «стоп» гасится целиком: оставленный в фоне Chrome — это
    // сотни мегабайт и живая чужая страница после отменённого хода.
    abortBrowser();
    // Новое поколение хода: готовая карточка/ответ, посчитанные в потоке агента
    // для отменённого шага, в ленту уже не попадут (см. applyAnswer,
    // appendToolCardAsync, completeCallAsync).
    // Висящий вопрос закрываем до чистки шага: карточка в ленте останется,
    // но кнопки в ней больше не должны отвечать за отменённый ход.
    if (m_promptRow >= 0)
        closePrompt(QStringLiteral("прервано"));
    ++m_toolSeq;
    // Запрос ссылок, если он в полёте, уже не наш: его ответ в ленту не нужен.
    m_refCall = QJsonObject();
    m_skelCall = QJsonObject();
    m_skelTimer->stop();
    m_callCall = QJsonObject();
    m_renameCall = QJsonObject();
    m_renamePrepared = false;
    // Диагностику по запросу тоже больше не ждём: ответ в отменённый шаг не
    // пойдёт (поколение сдвинуто), а таймер остановим, чтобы не сработал зря.
    m_diagCall = QJsonObject();
    m_diagPending.clear();
    m_diagTimer->stop();
    // Автопроверку правки тоже больше не ждём: вызов отменён вместе с ходом.
    dropPostEditCheck();
    m_calls = QJsonArray();
    m_stepMessages = QJsonArray();
    // Считающуюся пачку отменяем вместе с шагом: её результаты придут с чужим
    // поколением и в ленту не попадут.
    m_parallel.clear();
    // Картинки хода — это base64 на мегабайты: после отмены держать их незачем.
    // Сами вложения остаются в строке вопроса, так что «ещё раз» их поднимет.
    m_contextImages = QJsonArray();
    m_contextAttachments.clear();
    // «Стоп» — это решение человека: продолжать отменённый ход не предлагаем,
    // и в файл он больше не пишется.
    m_turnOpen = false;
    dropResume();
    // Отменённый ход ни на какой стадии не находится: селектор в покое.
    setTurnPhase(QStringLiteral("idle"));
    setBusy(false);

    // Индикатор у недописанного ответа гасим, иначе он крутится вечно.
    for (int row = 0; row < m_messages.size(); ++row) {
        if (!m_messages.at(row).pending)
            continue;
        const QString text = m_messages.at(row).text.isEmpty() ? QStringLiteral("остановлено")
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
    // Строка ленты — то же, что строка запроса: бюджет контекста изменился.
    emit contextChanged();
    // Разговор на диск — отложенно (см. m_threadSaveTimer).
    scheduleThreadSave();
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
    scheduleThreadSave();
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

    // Массив — обычный путь, но модель присылает и строку «да | нет»: без
    // мягкого разбора кнопок не было бы вовсе (см. PromptOptions::parse).
    const QStringList options = PromptOptions::parse(arguments.value(QStringLiteral("options")));

    // Пустая заглушка «думает…» перед карточкой вопроса не нужна: она висела
    // бы над вопросом до самого ответа пользователя.
    removeEmptyAnswerRow();
    m_promptRow = appendPrompt(question, options);
    m_pendingCall = call;
    emit promptPendingChanged();
    // busy = false: индикатор шага гаснет, композер снова живой — вопрос
    // пользователю это пауза хода, а не работа модели.
    setBusy(false);
    // Таймер ставится одноразово на номер этого вопроса: отменять его при
    // ответе не нужно — запоздавшее срабатывание само увидит чужое
    // поколение и ничего не закроет (см. timeoutPrompt).
    const quint64 seq = ++m_promptSeq;
    // Остаток времени виден и в статусе, и в шапке карточки: человек должен
    // знать, что вопрос не вечный. Карточка получает его ролью
    // PromptCountdownRole, а тик раз в секунду его уменьшает (см. tickPrompt).
    m_promptSecondsLeft = m_promptTimeoutMs > 0 ? (m_promptTimeoutMs + 999) / 1000 : -1;
    const QModelIndex promptIndex = index(m_promptRow);
    emit dataChanged(promptIndex, promptIndex, {PromptCountdownRole});
    if (m_promptTimeoutMs > 0) {
        m_promptTick->start();
        QTimer::singleShot(m_promptTimeoutMs, this, [this, seq] { timeoutPrompt(seq); });
    }
    setStatus(promptWaitStatus());
    qInfo("[INFO] TOOL ask_user options=%d timeout=%dms", int(options.size()), m_promptTimeoutMs);
}

// Единая точка закрытия карточки вопроса: ответ, пропуск или отмена хода.
// Висящего вызова после неё нет — шаговый цикл продолжается только из
// answerPrompt, поэтому клик по уже закрытой карточке ничего не сломает.
void ChatController::closePrompt(const QString &answer)
{
    const int row = m_promptRow;
    m_promptRow = -1;
    m_pendingCall = QJsonObject();
    // Висящее подтверждение снимается вместе с карточкой: клик по закрытой
    // карточке не должен выполнить вызов брошенного шага (см. finishApproval).
    m_approvalCall = QJsonObject();
    m_approvalName.clear();
    m_approvalArguments = QJsonObject();
    // Остаток времени гаснет вместе с вопросом: тикать больше нечему, а
    // карточка не должна показывать чужой счётчик у закрытого вопроса.
    m_promptTick->stop();
    m_promptSecondsLeft = -1;
    // Одноразовый таймаут (singleShot) не останавливаем: он привязан к
    // поколению вопроса и сам поймёт, что отвечать уже некому
    // (m_promptRow < 0 или номер другой).
    if (row >= 0 && row < m_messages.size()) {
        Message &message = m_messages[row];
        message.pending = false;
        message.promptAnswered = true;
        message.promptAnswer = answer;
        const QModelIndex changed = index(row);
        emit dataChanged(changed, changed,
                         {PendingRole, PromptAnsweredRole, PromptAnswerRole, PromptCountdownRole});
    }
    emit promptPendingChanged();
    scheduleThreadSave();
}

// Ответ на ask_user: строку проверяем — карточку могли закрыть отменой хода
// или новым вопросом, а клик по ней всё ещё приходит из QML.
void ChatController::answerPrompt(int row, const QString &answer)
{
    if (m_promptRow < 0 || row != m_promptRow || row >= m_messages.size())
        return;

    const QString value = answer.trimmed().left(kPromptAnswerLimit);
    // Карточка подтверждения вызова: ответ читается не как текст для модели,
    // а как решение — разрешено или нет (см. finishApproval).
    if (!m_approvalCall.isEmpty()) {
        finishApproval(value, value);
        return;
    }
    // Пустой ответ — это «пропустить»: модели уходит честное «не ответил».
    finishPrompt(value.isEmpty() ? kNoAnswerText : value, value);
}

// Общий хвост закрытия вопроса. Вызов берём до closePrompt: она обнуляет
// m_pendingCall. Ответ пользователя (или отметка о таймауте) — это вывод
// инструмента: без tool-сообщения следующий запрос упадёт на «tool_calls
// missing», а с ним шаг продолжается с того же места очереди.
void ChatController::finishPrompt(const QString &toolContent, const QString &cardAnswer)
{
    const QJsonObject call = m_pendingCall;
    closePrompt(cardAnswer);

    m_stepMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), call.value(QStringLiteral("id")).toString()},
        {QStringLiteral("content"), toolContent},
    });

    setBusy(true);
    setStatus(QStringLiteral("продолжаю…"));
    runNextCall();
}

// Что в режиме «Спрашивать у каждого вызова» ждёт разрешения: ровно те
// инструменты, которые доступ «Спрашивать» запрещает целиком. Чтение, поиск,
// диагностика и git_diff идут без вопросов: карточка на каждый read_file —
// это не контроль, а помеха (ход в двадцать чтений дал бы двадцать карточек),
// и ничего в мире она не меняет.
bool ChatController::approvalRequired(const QString &tool)
{
    // Список живёт в ToolSchema: по нему же строится схема доступа, и два
    // списка разъехались бы — инструмент оказался бы разрешён без вопроса.
    static const QStringList gated = ToolSchema::approvalTools();
    return gated.contains(tool);
}

// Ответ человека = разрешение? Кнопка «Разрешить», «разрешаю»/«да»/«ок» своим
// ответом — да. Пустое, «Отклонить» и любое пояснение — нет: пояснение уйдёт
// модели причиной отказа.
bool ChatController::approvalAllowed(const QString &answer)
{
    const QString value = answer.trimmed().toLower();
    if (value.isEmpty())
        return false;
    return value == kApprovalAllow.toLower() || value.startsWith(QStringLiteral("разреш")) ||
           value == QStringLiteral("да") || value == QStringLiteral("ok") ||
           value == QStringLiteral("ок");
}

// Что именно разрешают, одной строкой. Без цели карточка «Разрешить вызов?»
// ничего не говорит: разрешают не инструмент вообще, а правку конкретного
// файла, конкретную команду или конкретный адрес.
QString ChatController::approvalText(const QString &name, const QJsonObject &arguments)
{
    QString target;
    if (name == QLatin1String("run_command")) {
        target = arguments.value(QStringLiteral("command")).toString();
    } else if (name == QLatin1String("web_fetch")) {
        target = arguments.value(QStringLiteral("url")).toString();
    } else if (name == QLatin1String("web_answer")) {
        target = arguments.value(QStringLiteral("query")).toString();
    } else if (name == QLatin1String("browser")) {
        // Действие и его цель: «browser · open · https://…», «browser · click ·
        // элемент 3». «Разрешить browser?» без цели — это разрешение на
        // бесконечность.
        target = BrowserTools::describeAction(arguments.value(QStringLiteral("action")).toString(),
                                              arguments);
    } else if (name == QLatin1String("move_file")) {
        target = arguments.value(QStringLiteral("path")).toString() + QStringLiteral(" → ") +
                 arguments.value(QStringLiteral("destination")).toString();
    } else if (name == QLatin1String("rename_symbol")) {
        target = arguments.value(QStringLiteral("path")).toString();
        const QString fresh = arguments.value(QStringLiteral("new_name")).toString();
        if (!fresh.isEmpty())
            target += QStringLiteral(" → ") + fresh;
    } else {
        target = arguments.value(QStringLiteral("path")).toString();
    }
    // Переводы строк в команде схлопываем: шапка карточки — одна строка.
    target = target.simplified();
    if (target.size() > kApprovalTargetLimit)
        target = target.left(kApprovalTargetLimit - 1) + QChar(0x2026);
    return target.isEmpty() ? name : name + QStringLiteral(" · ") + target;
}

// Карточка подтверждения: та же форма, что у ask_user (варианты кнопками и
// поле своего ответа — «разрешаю, но не трогай тесты»), но ответ читается как
// решение по вызову. Стоит в m_promptRow: тем самым её снимают cancel(), новый
// вопрос и продолжение хода — ровно как висящий вопрос.
void ChatController::startApproval(const QJsonObject &call, const QString &name,
                                   const QJsonObject &arguments)
{
    // Пустая заглушка «думает…» перед карточкой не нужна: она висела бы над ней
    // до самого ответа человека.
    removeEmptyAnswerRow();
    m_promptRow =
        appendPrompt(QStringLiteral("Разрешить вызов? %1").arg(approvalText(name, arguments)),
                     {kApprovalAllow, kApprovalDeny});
    m_messages[m_promptRow].promptApproval = true;
    m_approvalCall = call;
    m_approvalName = name;
    m_approvalArguments = arguments;
    emit dataChanged(index(m_promptRow), index(m_promptRow),
                     {PromptApprovalRole, PromptCountdownRole});
    emit promptPendingChanged();
    // busy = false: подтверждение — пауза хода, а не работа модели. Композер
    // при этом живой, но отложенный вопрос уйдёт только после ответа
    // (см. flushQueued).
    setBusy(false);
    // Таймер тот же, что у вопроса, но молчание здесь не согласие: по таймауту
    // вызов отклоняется (см. timeoutPrompt). Ждать вечно — значит держать ход
    // открытым до закрытия окна.
    const quint64 seq = ++m_promptSeq;
    m_promptSecondsLeft = m_promptTimeoutMs > 0 ? (m_promptTimeoutMs + 999) / 1000 : -1;
    if (m_promptTimeoutMs > 0) {
        m_promptTick->start();
        QTimer::singleShot(m_promptTimeoutMs, this, [this, seq] { timeoutPrompt(seq); });
    }
    setStatus(QStringLiteral("ждёт подтверждения · %1").arg(name));
    qInfo("[INFO] TOOL approval %s %s", qUtf8Printable(name),
          qUtf8Printable(approvalText(name, arguments)));
}

// Хвост подтверждения. Вызов и аргументы берём до closePrompt: она обнуляет
// состояние карточки. Разрешено — вызов идёт ровно тем путём, что и обычный
// (dispatchCall). Отклонено — модели уходит отказ решением человека, а не
// ошибкой инструмента: иначе она решит, что инструмент сломан, и повторит его.
void ChatController::finishApproval(const QString &answer, const QString &cardAnswer)
{
    const QJsonObject call = m_approvalCall;
    const QString name = m_approvalName;
    const QJsonObject arguments = m_approvalArguments;
    closePrompt(cardAnswer);

    // Шаг был на паузе: и разрешение, и отказ возвращают его в работу.
    setBusy(true);
    if (approvalAllowed(answer)) {
        qInfo("[INFO] TOOL approval allowed %s", qUtf8Printable(name));
        dispatchCall(call, name, arguments);
        return;
    }

    const QString reason = answer.trimmed();
    QString refusal = QStringLiteral("вызов %1 отклонён человеком").arg(name);
    if (reason.isEmpty() || reason.compare(kApprovalDeny, Qt::CaseInsensitive) == 0)
        refusal += QStringLiteral(", без пояснения");
    else
        refusal += QStringLiteral(": ") + reason;
    refusal += QStringLiteral(". Не повторяй его: предложи другой путь или спроси, что делать.");
    qInfo("[INFO] TOOL approval denied %s", qUtf8Printable(name));
    setStatus(QStringLiteral("отклонено · %1").arg(name));
    // ok = true: отказ — решение человека, а не сбой инструмента. Карточка
    // в ленте остаётся обычной, а текст читают и человек, и модель.
    completeCallAsync(call, refusal, 0, true);
}

// Секунды в «м:сс» — одна склейка на карточку и на статус: две разные
// разъехались бы на округлении.
namespace {
QString clockText(int seconds)
{
    return QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
}
} // namespace

// Остаток времени строкой: «осталось 14:59». Пустая строка — таймаута нет
// (CHUI_AI_PROMPT_TIMEOUT=0) или вопрос уже закрыт.
QString ChatController::promptCountdownText() const
{
    if (m_promptSecondsLeft < 0)
        return QString();
    return QStringLiteral("осталось %1").arg(clockText(m_promptSecondsLeft));
}

QString ChatController::promptWaitStatus() const
{
    if (m_promptSecondsLeft < 0)
        return QStringLiteral("ждёт ответа");
    return QStringLiteral("ждёт ответа · пропущу через %1").arg(clockText(m_promptSecondsLeft));
}

// Тик остатка времени: карточка и статус обновляются раз в секунду. Вопрос
// к этому моменту могли закрыть (ответ, отмена, новый ход) — тогда тик
// просто останавливает таймер: счётчика без вопроса не существует.
void ChatController::tickPrompt()
{
    if (m_promptRow < 0 || m_promptSecondsLeft <= 0) {
        m_promptTick->stop();
        return;
    }
    --m_promptSecondsLeft;
    const QModelIndex changed = index(m_promptRow);
    emit dataChanged(changed, changed, {PromptCountdownRole});
    setStatus(promptWaitStatus());
    if (m_promptSecondsLeft <= 0)
        m_promptTick->stop(); // дальше сработает timeoutPrompt
}

// Таймаут вопроса: ход не должен замирать навсегда (busy = false, шаг не
// продолжается). Вопрос закрывается как пропущенный, а шаговый цикл едет
// дальше — так же, как если бы человек нажал «пропустить».
void ChatController::timeoutPrompt(quint64 seq)
{
    // Запоздавшее срабатывание: вопрос уже закрыт ответом или отменой, либо
    // на его месте уже следующий. Без сверки номеров такой таймер закрыл бы
    // чужой вопрос как пропущенный и увёл бы ход не туда.
    if (m_promptRow < 0 || seq != m_promptSeq) {
        qInfo("[INFO] TOOL ask_user timeout stale seq=%llu current=%llu", qulonglong(seq),
              qulonglong(m_promptSeq));
        return;
    }
    // Сколько ждали — тем же счётом, что и остаток на карточке: «15 мин» и
    // «0:15» — одно и то же время (в тестах таймаут задаётся секундами).
    const QString waited = clockText(qMax(0, m_promptTimeoutMs / 1000));
    // У подтверждения таймаут — отказ, а не «пропустить»: молчание человека не
    // бывает согласием на правку файла или запуск команды (см. startApproval).
    if (!m_approvalCall.isEmpty()) {
        qInfo("[INFO] TOOL approval timeout=%dms", m_promptTimeoutMs);
        finishApproval(QStringLiteral("не дождался ответа за %1").arg(waited),
                       QStringLiteral("вызов отклонён: нет ответа за %1").arg(waited));
        return;
    }
    qInfo("[INFO] TOOL ask_user timeout=%dms", m_promptTimeoutMs);
    finishPrompt(QStringLiteral("пользователь не ответил за %1 — вопрос пропущен; "
                                "действуй по своему разумению или предложи план")
                     .arg(waited),
                 QStringLiteral("пропущено: нет ответа за %1").arg(waited));
}

// Текст и его блоки markdown не должны разъезжаться: пишем их только здесь.
// Параметры — по значению, чтобы вызов вида setMessageText(row, msg.text, …)
// не присваивал строке её же саму.
void ChatController::setMessageText(int row, const QString &text, const QString &thinking,
                                    bool pending, int thinkingMs)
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
    emit dataChanged(
        changed, changed,
        {TextRole, ThinkingRole, PendingRole, BlocksRole, ThinkingMsRole, ThinkingExpandedRole});
    scheduleThreadSave();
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
    connect(watcher, &QFutureWatcher<QVariantList>::finished, this, [this, watcher, row, text] {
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
                if (m_messages.at(row).kind != QLatin1String("assistant") ||
                    !m_messages.at(row).pending)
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
                                 {TextRole, ThinkingRole, PendingRole, BlocksRole, ThinkingMsRole,
                                  ThinkingExpandedRole});
                scheduleThreadSave();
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
    // Сжатие запомнило начало истории индексом — после удаления строки перед
    // ним оно съехало бы на сообщение назад.
    if (row < m_historyStart)
        --m_historyStart;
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
    // Отложенный вопрос уходит по концу хода, а не в этом же стеке: вызывающий
    // (cancel, конец хода) ещё дочищает состояние хода после setBusy(false),
    // и новый ход из середины чужой чистки испортил бы ленту.
    if (!busy && !m_queued.isEmpty())
        QTimer::singleShot(0, this, &ChatController::flushQueued);
}

void ChatController::setStatus(const QString &status)
{
    if (m_statusText == status)
        return;
    m_statusText = status;
    emit statusTextChanged();
}

// Ставится в тех же местах, что и busy: отправка запроса — «думает»,
// запуск вызова — «инструмент», финальный ответ — «ответ», конец хода — idle.
// Значение строкой, как и пилюли композера: QML только сравнивает и рисует.
void ChatController::setTurnPhase(const QString &phase)
{
    if (m_turnPhase == phase)
        return;
    m_turnPhase = phase;
    emit turnPhaseChanged();
}

// Токены хода: после ответа — сумма usage по шагам, до ответа — оценка
// вложений. Складывать оценку с usage нельзя: серверный prompt_tokens
// картинки уже посчитал, иначе «стоимость» удвоилась бы.
int ChatController::turnTokens() const
{
    return m_turnUsage.isEmpty() ? m_attachmentTokens : m_turnUsage.total();
}

QString ChatController::turnUsageText() const
{
    return ChatUsage::formatTurn(m_turnUsage, m_attachmentTokens);
}

// usage приезжает и в шаге с tool_calls, и в финальном ответе — копим по ходу.
// Разбирается один раз здесь (ChatUsage::fromReply), чтобы handleStep не парсил
// ответ второй раз: он и так держит разобранный root.
ChatUsage::Usage ChatController::addUsage(const QJsonObject &root)
{
    const ChatUsage::Usage step = ChatUsage::fromReply(root);
    if (step.isEmpty())
        return step;
    m_turnUsage += step;
    m_stepUsage = step;
    // Цена хода — в строку вопроса: итог по разговору считается суммой по
    // строкам (threadTokens), поэтому он переживает и смену треда, и перезапуск.
    if (m_turnRow >= 0 && m_turnRow < m_messages.size())
        m_messages[m_turnRow].turnTokens = m_turnUsage.total();
    // est — оценка того же массива, что ушёл модели (contextTokens на момент
    // ответа: шаг ещё не добавил новых сообщений). Пара prompt/est в логе и есть
    // калибровка ChatUsage::estimateTokens по живому счёту сервера, а tools —
    // цена схемы инструментов, которая платится на каждом шаге цикла (TASKS.md).
    const int est = contextTokens();
    qInfo("[INFO] USAGE step=%d prompt=%d completion=%d cached=%d reasoning=%d est≈%d "
          "tools≈%d turn=%d",
          m_step + 1, step.prompt, step.completion, step.cached, step.reasoning, est, toolsTokens(),
          m_turnUsage.total());
    // Калибровка оценки токенов по живому счёту: одна пара est/prompt шумит,
    // а отношение накопленных сумм на десятке шагов и есть та поправка,
    // которую стоит внести в ChatUsage::estimateTokens (TASKS.md). Считается
    // за весь сеанс: ход — слишком короткая выборка для коэффициента.
    //
    // spread — разброс одиночных пар за сеанс. Он нужен вместе с cum: широкий
    // разброс при cum у 100% значит, что веса верны, а гуляет состав шага
    // (длинный вывод инструмента против короткой реплики), и подгонять веса по
    // одной паре нельзя — только по накопленному отношению.
    if (est > 0 && step.prompt > 0) {
        const int ratio = int(qint64(est) * 100 / step.prompt);
        m_calibEst += est;
        m_calibPrompt += step.prompt;
        // Первая пара задаёт обе границы: сравнивать с нулём значило бы
        // показывать в разбросе несуществующий ноль.
        m_calibLow = m_calibLow == 0 ? ratio : qMin(m_calibLow, ratio);
        m_calibHigh = qMax(m_calibHigh, ratio);
        qInfo("[INFO] CALIB steps=%d est≈%lld prompt=%lld ratio=%d%% spread=%d..%d%% cum=%d%%",
              m_step + 1, m_calibEst, m_calibPrompt, ratio, m_calibLow, m_calibHigh,
              calibrationPercent());
    }
    // Цена вывода инструментов по живому usage: prompt шага вырос на их
    // tool-сообщения (плюс ответ ассистента). delta и есть фактическая цена
    // вывода предыдущего шага — по ней подбираются пороги read_file,
    // file_skeleton и потолок правки (см. TASKS.md), а не на глаз.
    if (step.prompt > 0 && !m_toolNames.isEmpty()) {
        const int delta = m_prevPrompt > 0 ? step.prompt - m_prevPrompt : 0;
        qInfo("[INFO] BUDGET step=%d tools=%s outBytes=%d outTokens≈%d prompt=%d delta=%d",
              m_step + 1, qUtf8Printable(m_toolNames.join(QLatin1Char(','))), m_toolOutBytes,
              m_toolOutTokens, step.prompt, delta);
    }
    if (step.prompt > 0) {
        m_prevPrompt = step.prompt;
        m_toolNames.clear();
        m_toolOutBytes = 0;
        m_toolOutTokens = 0;
    }
    emit turnUsageChanged();
    return step;
}

// Вывод инструмента, который реально уйдёт модели: байты и оценка токенов
// копятся за шаг и попадают в лог вместе с usage следующего запроса.
void ChatController::noteToolOutput(const QString &name, const QString &content)
{
    m_toolNames.append(name.isEmpty() ? QStringLiteral("tool") : name);
    m_toolOutBytes += int(content.toUtf8().size());
    m_toolOutTokens += ChatUsage::estimateTokens(content);
}

// Инструкция для system: режим, доступ, команда композера. Отдельно от
// composeMessages: это единственная часть запроса, которая не сжимается
// никогда — терять её нельзя, а историю можно.
QString ChatController::systemPrompt() const
{
    // Пилюли композера (режим/доступ) влияют и на текст инструкции, и на набор
    // инструментов: файлы правит только «Агент» при полном доступе.
    QString system = QStringLiteral("Ты помогаешь в редакторе кода chui_iDE. "
                                    "Отвечай по-русски, коротко, код — в ```-блоках.");
    if (m_settings.mode == QLatin1String("plan"))
        system += QStringLiteral(" Режим «План»: сначала план шагами, код — после согласования.");
    else if (m_settings.mode == QLatin1String("agent"))
        system += QStringLiteral(" Режим «Агент»: разбирайся в проекте инструментами, "
                                 "правки — только через edit_file или write_file и только "
                                 "при полном доступе. Если задача допускает разные "
                                 "толкования — спроси пользователя инструментом ask_user и дождись "
                                 "ответа, а не угадывай.");
    else
        system += QStringLiteral(" Режим «Вопрос»: объясняй и показывай код, файлы не меняй.");
    // Три режима — три фразы: в режиме подтверждения агент должен знать, что
    // пауза перед вызовом — норма, а не помеха, которую надо обойти.
    if (m_settings.access == QLatin1String("full"))
        system += QStringLiteral(" Доступ полный: действуй без подтверждений.");
    else if (m_settings.access == QLatin1String("confirm"))
        system += QStringLiteral(" Доступ с подтверждением: каждый вызов, который меняет файлы, "
                                 "запускает команды или идёт в сеть, человек разрешает отдельно — "
                                 "жди решения, а отказ принимай как ответ и не повторяй вызов.");
    else
        system += QStringLiteral(" Доступ «Спрашивать»: перед правками перечисли шаги.");
    // Правила работы с инструментами — одним блоком здесь, а не в описаниях
    // каждого инструмента: схема едет на каждом шаге цикла, и повторять в ней
    // одно и то же семь раз дорого (замер — в тесте TestToolSchema).
    if (toolsEnabled())
        system += QLatin1Char(' ') + ToolSchema::rules(m_settings.access, m_commandHint);
    // Команда композера уточняет задачу на весь ход, не меняя режим.
    if (!m_commandHint.isEmpty())
        system += QLatin1Char(' ') + commandInstruction(m_commandHint);
    // Правила проекта (AGENTS.md в корне) — последними словами инструкции, но с
    // оговоркой о старшинстве: режим и доступ сказаны выше и решают при
    // расхождении. Файл правил не включает запись файлов в режиме «Вопрос».
    const QString rules = ProjectRules::text(m_projectRoot);
    if (!rules.isEmpty()) {
        system += QStringLiteral("\n\nПравила проекта (AGENTS.md). Если они расходятся с "
                                 "режимом и доступом выше — главнее режим и доступ:\n");
        system += rules;
    }
    return system;
}

// Сообщения запроса как есть. Один источник правды и для тела запроса, и для
// оценки бюджета: «счётчик контекста», считающийся по другой копии данных,
// рано или поздно разошёлся бы с тем, что реально уходит модели.
QJsonArray ChatController::composeMessages() const
{
    QJsonArray history;
    history.append(QJsonObject{{"role", "system"}, {"content", systemPrompt()}});

    // Сводка выпавшей истории — вторым system: лента показывает переписку
    // целиком, а модели едет пересказ. Именно system, а не user: это не реплика
    // человека, и спорить с ней модель не должна.
    if (!m_contextSummary.isEmpty())
        history.append(
            QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                        {QStringLiteral("content"),
                         QStringLiteral("Сводка предыдущей работы (часть переписки сжата): ") +
                             m_contextSummary}});

    // Окно истории — по сообщениям, которые реально уходят модели, а не по
    // строкам ленты (TASKS.md, «Чат»): служебные строки (usage, error,
    // notice) и карточки шагов в запрос не едут, но раньше съедали окно —
    // и предыдущий вопрос молча выпадал. Преамбулы и пустые заглушки тоже
    // не в счёт. m_historyStart сдвигает начало вперёд после сжатия.
    QVector<int> rows;
    rows.reserve(m_messages.size());
    for (int i = qMax(0, m_historyStart); i < m_messages.size(); ++i) {
        const Message &message = m_messages.at(i);
        if (message.kind != QLatin1String("user") && message.kind != QLatin1String("assistant"))
            continue;
        if (message.text.isEmpty() || message.preamble)
            continue;
        rows.append(i);
    }
    int from = 0;
    if (rows.size() > kHistoryLimit)
        from = rows.at(rows.size() - kHistoryLimit);
    int lastUser = -1;
    for (const int i : rows) {
        if (i >= from && m_messages.at(i).kind == QLatin1String("user"))
            lastUser = i;
    }
    for (const int i : rows) {
        if (i < from)
            continue;
        const Message &message = m_messages.at(i);
        QString content = message.text;
        // Контекст (активный файл, вложения, упоминания) прикладываем к
        // последнему вопросу пользователя. Сравнивать с m_messages.size()-1
        // нельзя: после вопроса уже добавлена строка «assistant» с pending.
        if (i == lastUser && !m_contextBlock.isEmpty())
            content = m_contextBlock + content;
        // Картинки — только у последнего вопроса: строка их не выражает, поэтому
        // content становится массивом частей [текст, image_url, …].
        if (i == lastUser && !m_contextImages.isEmpty()) {
            QJsonArray parts;
            parts.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                     {QStringLiteral("text"), content}});
            for (const QJsonValue &image : m_contextImages)
                parts.append(image);
            history.append(QJsonObject{{"role", message.kind}, {"content", parts}});
            continue;
        }
        history.append(QJsonObject{{"role", message.kind}, {"content", content}});
    }

    // Рабочая часть хода агента: assistant(tool_calls) и ответы инструментов.
    // В m_messages такие роли не складываются — модель бы их отфильтровала.
    for (const QJsonValue &step : m_stepMessages)
        history.append(step.toObject());
    return history;
}

QByteArray ChatController::buildBody() const
{
    QJsonObject body{
        {"model", m_settings.model}, {"messages", composeMessages()}, {"stream", true}};
    // usage в стриме приходит только по запросу (последний чанк с пустым
    // choices): без него счётчик хода молчал бы. Сервер, который поля не знает,
    // ответит 400 — тогда m_usageOptOut снимает его со следующей попытки
    // (см. handleStep), а текст всё равно приедет.
    if (!m_usageOptOut)
        body.insert(QStringLiteral("stream_options"),
                    QJsonObject{{QStringLiteral("include_usage"), true}});
    if (toolsEnabled()) {
        const QJsonArray tools = toolsSchema();
        if (!tools.isEmpty())
            body.insert(QStringLiteral("tools"), tools);
    }
    // Глубина размышлений — отдельный параметр, если сервер объявил его уровни
    // в /models (живой DeepSeek: effort.supported_levels low/high/max, а сам
    // reasoning_effort валидируется строго — 422 на чужое значение). Уровень
    // «Авто» и молчание сервера — параметра нет: не навязывать.
    const QString reasoningEffort =
        AiSettings::effortParam(m_settings.effort, m_effortCaps.value(m_settings.model));
    if (!reasoningEffort.isEmpty())
        body.insert(QStringLiteral("reasoning_effort"), reasoningEffort);
    // Потолок ответа остаётся: глубину он не задаёт, но длину цепочки режет
    // (живой deepseek-v4-pro на простом вопросе ушёл в 2000 токенов и оборвался
    // по max_tokens). Потолок уже урезан по окну модели (см. responseBudget):
    // иначе локальная модель с окном в 4К получала бы 8192 и отказывала, а шаг
    // падал бы молча.
    const int tokens = responseBudget();
    if (tokens > 0)
        body.insert(QStringLiteral("max_tokens"), tokens);
    // Reasoning-модели не поддерживают temperature/top_p — параметры игнорируются, лишнее не шлём.
    if (m_settings.temperature >= 0 && !reasoning())
        body.insert(QStringLiteral("temperature"), m_settings.temperature);
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

// Сколько токенов займёт следующий запрос: обвязка запроса, сообщения и схема
// инструментов. Оценка, а не серверный счётчик: своего токенизатора в IDE нет,
// но обвязку, которую сервер считает сверх текста, прибавляем по живому замеру
// (ContextBudget::kRequestOverhead, kToolOverhead) — иначе бюджет врёт в
// большую сторону на сотни токенов и сжатие опаздывает.
int ChatController::contextTokens() const
{
    return ContextBudget::kRequestOverhead + ContextBudget::messagesTokens(composeMessages()) +
           toolsTokens();
}

int ChatController::contextPercent() const
{
    return ContextBudget::percentOf(contextTokens(), m_contextWindow);
}

// Отношение накопленных est и prompt сервера в процентах — та же цифра, что
// cum в строке CALIB, но доступная снаружи: по ней живая сверка
// (TestChatController::liveEditThenDiagnosticsAndTests) говорит, врёт ли
// оценка токенов. 0 — живого счёта ещё не было, и судить не о чем.
int ChatController::calibrationPercent() const
{
    return m_calibPrompt > 0 ? int(m_calibEst * 100 / m_calibPrompt) : 0;
}

QString ChatController::contextText() const
{
    if (m_contextWindow <= 0)
        return QString();
    // «≈» не для красоты: цифра — оценка, а не usage сервера.
    return QStringLiteral("≈ %1 / %2 ток. · %3%")
        .arg(contextTokens())
        .arg(m_contextWindow)
        .arg(contextPercent());
}

// Сжимать есть что, когда есть что выкинуть: переписка или рабочий диалог хода.
bool ChatController::canCompact() const
{
    return isConfigured() && (m_messages.size() > 2 || !m_stepMessages.isEmpty());
}

// Цена схемы инструментов: JSON уходит модели на каждом шаге цикла, поэтому
// его надо учитывать в бюджете, иначе оценка «сколько осталось» врёт в большую
// сторону. Правила работы (ToolSchema::rules) едут в system и считаются там же
// через composeMessages — дважды одни и те же токены не складываются.
int ChatController::toolsTokens() const
{
    if (!toolsEnabled())
        return 0;
    // Команда входит в ключ: тот же проект в новом ходу может прийти
    // с /explain — схема там короче, и старая цифра соврала бы в бюджете.
    const QString key = m_settings.mode + QLatin1Char('|') + m_settings.access + QLatin1Char('|') +
                        m_commandHint + QLatin1Char('|') + m_projectRoot;
    if (m_toolsTokensKey == key)
        return m_toolsTokens;
    m_toolsTokensKey = key;
    const QJsonArray schema = toolsSchema();
    // Не только JSON текстом: сервер берёт ещё и обвязку на каждый инструмент
    // (ContextBudget::kToolOverhead) — по живому замеру это 13 токенов на
    // инструмент, плюс 200 разово за само наличие tools: ≈450 на полный набор
    // из девятнадцати сверх текста схемы.
    m_toolsTokens = ContextBudget::toolSchemaTokens(schema);
    // Цифра для живого лога: сколько инструментов и токенов стоит схема этого
    // хода. Сравнивать с полной (TestToolSchema печатает её потолок) — и есть
    // замер выигрыша подмножества той же линейкой, что у остального бюджета.
    qInfo("[INFO] SCHEMA scope=%s tools=%d tokens≈%d",
          qUtf8Printable(m_commandHint.isEmpty() ? QStringLiteral("-") : m_commandHint),
          int(schema.size()), m_toolsTokens);
    return m_toolsTokens;
}

// Сжатие контекста: из запроса уходят самые старые сообщения, вместо них —
// сводка модели. Лента не меняется: сжимается то, что уйдёт, а не то, что уже
// показано. force — кнопка «Сжать контекст» (без ожидания порога).
// true — что-то выпало и ждёт сводку (запрос надо отложить).
bool ChatController::compactContext(bool force)
{
    // Сеть не настроена или сводка уже в пути: вторую не просим.
    if (!isConfigured() || m_compactReply)
        return false;

    const int before = contextTokens();
    const int trigger = int(qint64(m_contextWindow) * ContextBudget::kTriggerPercent / 100);
    if (!force && before <= trigger)
        return false;

    // Сколько токенов оставляем в запросе: доля окна минус запас на ответ
    // и цена схемы инструментов — она уходит целиком, её не сжать.
    int budget = int(qint64(m_contextWindow) * ContextBudget::kTargetPercent / 100) -
                 toolsTokens() - ContextBudget::kAnswerReserve;
    if (budget < 512)
        budget = 512;

    // 1. Видимая история: всё до последнего вопроса заменяется сводкой.
    //    Держать в запросе и пересказ, и оригинал значило бы платить дважды.
    int lastUser = -1;
    for (int i = m_messages.size() - 1; i >= qMax(0, m_historyStart); --i) {
        if (m_messages.at(i).kind == QLatin1String("user")) {
            lastUser = i;
            break;
        }
    }
    QVector<int> droppable;
    if (lastUser > m_historyStart) {
        for (int i = m_historyStart; i < lastUser; ++i) {
            const Message &message = m_messages.at(i);
            if (message.kind != QLatin1String("user") && message.kind != QLatin1String("assistant"))
                continue;
            // Пустые заглушки и преамбулы шага в запрос и так не едут.
            if (message.text.isEmpty() || message.preamble)
                continue;
            droppable.append(i);
        }
    }

    // 2. Рабочий диалог хода. Считаем, сколько токенов уже занято тем, что
    //    точно поедет: инструкция, сводка, оставшаяся история.
    int kept = ContextBudget::textTokens(systemPrompt()) + 4;
    if (!m_contextSummary.isEmpty())
        kept += ContextBudget::textTokens(m_contextSummary) + 4;
    for (int i = droppable.isEmpty() ? m_historyStart : lastUser; i < m_messages.size(); ++i) {
        const Message &message = m_messages.at(i);
        if (message.kind != QLatin1String("user") && message.kind != QLatin1String("assistant"))
            continue;
        if (message.text.isEmpty() || message.preamble)
            continue;
        kept += ContextBudget::textTokens(message.text) + 4;
    }
    const int stepBudget = qMax(512, budget - kept);
    const ContextBudget::Cut cut = ContextBudget::dropOldest(m_stepMessages, stepBudget);

    if (droppable.isEmpty() && cut.empty())
        return false; // резать нечего: запрос и так уйдёт как есть

    const QString dump = dumpForSummary(droppable, cut.dropped);
    if (!droppable.isEmpty())
        m_historyStart = lastUser;
    // Пустой cut — это «в рабочий диалог не влезло ничего лишнего»: kept
    // в нём пуст, и присваивать его без проверки значило бы стереть шаг.
    if (!cut.empty())
        m_stepMessages = cut.kept;
    m_compactBefore = before;
    qInfo("[INFO] CONTEXT compact start before=%d stepDropped=%d historyDropped=%d window=%d",
          before, int(cut.dropped.size()), int(droppable.size()), m_contextWindow);
    requestCompaction(dump);
    emit contextChanged();
    return true;
}

// Что именно выпало — текстом для сводки. Прежняя сводка идёт первой: новая
// её заменяет, и без этого факты, сжатые в прошлый раз, потерялись бы.
QString ChatController::dumpForSummary(const QVector<int> &historyRows,
                                       const QJsonArray &stepMessages) const
{
    QString dump;
    if (!m_contextSummary.isEmpty())
        dump += QStringLiteral("Сводка, сделанная раньше:\n%1\n\n").arg(m_contextSummary);

    for (int row : historyRows) {
        if (row < 0 || row >= m_messages.size())
            continue;
        const Message &message = m_messages.at(row);
        const QString text = message.text.left(kCompactEntryLimit).trimmed();
        if (text.isEmpty())
            continue;
        dump += (message.kind == QLatin1String("user") ? QStringLiteral("Пользователь: ")
                                                       : QStringLiteral("Ассистент: ")) +
                text + QStringLiteral("\n\n");
    }

    for (const QJsonValue &value : stepMessages) {
        const QJsonObject message = value.toObject();
        const QString role = message.value(QStringLiteral("role")).toString();
        const QString content = message.value(QStringLiteral("content")).toString().trimmed();
        if (role == QLatin1String("tool")) {
            dump +=
                QStringLiteral("Вывод инструмента: %1\n\n").arg(content.left(kCompactEntryLimit));
            continue;
        }
        const QJsonArray calls = message.value(QStringLiteral("tool_calls")).toArray();
        QStringList names;
        for (const QJsonValue &call : calls) {
            const QJsonObject function =
                call.toObject().value(QStringLiteral("function")).toObject();
            names.append(QStringLiteral("%1(%2)").arg(
                function.value(QStringLiteral("name")).toString(),
                function.value(QStringLiteral("arguments")).toString().left(300)));
        }
        if (!names.isEmpty())
            dump += QStringLiteral("Агент вызвал: %1\n\n").arg(names.join(QStringLiteral(", ")));
        if (!content.isEmpty())
            dump += QStringLiteral("Ассистент: %1\n\n").arg(content.left(kCompactEntryLimit));
    }
    return dump.left(kCompactDumpLimit);
}

// Запрос сводки: тот же /chat/completions, но вне шагового цикла — в историю
// шага он не попадает и в счётчики токенов хода не идёт (это не ответ на
// вопрос). Ошибка связи не ломает ход: см. applyCompaction.
void ChatController::requestCompaction(const QString &dump)
{
    const QString system =
        QStringLiteral("Ты сжимаешь историю работы агента в редакторе кода. Верни только сводку на "
                       "русском языке: что просил пользователь, какие файлы читались и правились, "
                       "что выяснилось, какие решения приняты и что осталось несделанным. Пути, "
                       "имена, номера строк и найденные причины — дословно. Не пересказывай ход "
                       "рассуждений и не повторяй вывод инструментов. Не больше 200 слов.");

    QJsonArray messages;
    messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                                {QStringLiteral("content"), system}});
    messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                {QStringLiteral("content"), dump}});
    QJsonObject body{{QStringLiteral("model"), m_settings.model},
                     {QStringLiteral("messages"), messages},
                     {QStringLiteral("stream"), false},
                     {QStringLiteral("max_tokens"), kCompactMaxTokens}};
    if (m_settings.temperature >= 0 && !reasoning())
        body.insert(QStringLiteral("temperature"), m_settings.temperature);

    QNetworkRequest request{QUrl(m_settings.baseUrl + QStringLiteral("/chat/completions"))};
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!m_settings.apiKey.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + m_settings.apiKey.toUtf8());

    setStatus(QStringLiteral("сжимаю контекст…"));
    QNetworkReply *reply =
        m_network->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_compactReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        // Ответ устарел (новый вопрос или cancel) — молча уходим.
        if (reply != m_compactReply) {
            reply->deleteLater();
            return;
        }
        m_compactReply = nullptr;
        applyCompaction(reply);
        reply->deleteLater();
    });
}

// Сводка пришла (или не пришла). Выпавшие сообщения уже не поедут — отказаться
// от сжатия на этом шаге нельзя, поэтому неудачная сводка превращается
// в честную пометку, а не в откат истории.
void ChatController::applyCompaction(QNetworkReply *reply)
{
    const QByteArray payload = reply->readAll();
    const QJsonObject root = QJsonDocument::fromJson(payload).object();
    QString summary;
    if (reply->error() == QNetworkReply::NoError) {
        const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
        if (!choices.isEmpty())
            summary = choices.first()
                          .toObject()
                          .value(QStringLiteral("message"))
                          .toObject()
                          .value(QStringLiteral("content"))
                          .toString()
                          .trimmed();
    }
    if (summary.isEmpty())
        summary = QStringLiteral("часть переписки опущена: сводку получить не удалось "
                                 "(ошибка связи или пустой ответ)");

    m_contextSummary = summary;
    const int after = contextTokens();
    qInfo("[INFO] CONTEXT compact done before=%d after=%d window=%d", m_compactBefore, after,
          m_contextWindow);

    // Строка в ленте — только когда лента свободна: вставить служебную запись
    // ПОД «думает…» значит показать её не на месте.
    const QString note = QStringLiteral("Контекст сжат: ≈ %1 → ≈ %2 ток. Лента целиком "
                                        "осталась на экране, из запроса ушла часть истории.")
                             .arg(m_compactBefore)
                             .arg(after);
    if (!m_busy && m_answerRow < 0)
        appendMessage(QStringLiteral("notice"), note);
    else
        setStatus(note);
    emit contextChanged();

    // Автосжатие откладывало шаг — самое время его отправить.
    if (m_compactPending) {
        m_compactPending = false;
        postStep();
    }
}

// Ступень перед postStep: ушли за порог — сжимаем и ждём сводку.
bool ChatController::compactBeforeStep()
{
    if (!compactContext(false))
        return false;
    m_compactPending = true;
    return true;
}

// Кнопка «Сжать контекст» в окне «Информация о сессии».
void ChatController::compactNow()
{
    if (m_compactReply) {
        setStatus(QStringLiteral("сжатие уже идёт…"));
        return;
    }
    if (compactContext(true))
        return;
    appendMessage(QStringLiteral("notice"),
                  QStringLiteral("Сжимать нечего: переписка короткая, из запроса ничего не "
                                 "выкинуть без потери текущего шага."));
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
        const QJsonObject message =
            choices.first().toObject().value(QStringLiteral("message")).toObject();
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
        // 400 при картинках в запросе — чаще всего сервер без vision: он видит
        // неизвестную часть content. Говорим это прямо, а не «неверный формат»,
        // и подсказываем, где лечится (флаг в настройках AI).
        if (status == 400 && !m_contextImages.isEmpty()) {
            reason += QStringLiteral(" (в вопросе были изображения: похоже, эта модель их "
                                     "не понимает — выключите «Модель понимает "
                                     "изображения» в настройках AI)");
        }
        // Подсказка статуса уже начинается со сло́ва «ошибка» — не двоим.
        const QString hint = statusHint(status);
        answer = QStringLiteral("%1%2%3").arg(hint,
                                              hint.startsWith(QStringLiteral("ошибка"))
                                                  ? QStringLiteral(": ")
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
    // Размышления приезжают вместе с ответом (в стриме — дельтами по ходу),
    // поэтому их длительность — это время всего запроса: модель сначала думает,
    // потом пишет.
    const int thinkingMs =
        thinking.trimmed().isEmpty() || !m_stepClock.isValid() ? 0 : int(m_stepClock.elapsed());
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
    // Индекс search_text привязан к корню: без сброса новый проект искался бы
    // по путям старого.
    ProjectIndex::invalidate(m_projectRoot);
    m_projectRoot = clean;
    // Свежесть полнотекстового индекса search_text держат события файловой
    // системы: контроллер живёт в UI-потоке с циклом событий, а инвалидация
    // после записи и run_command остаётся вторым путём.
    if (!m_projectRoot.isEmpty())
        ProjectIndex::attachWatcher();
    emit projectRootChanged();
    // Без проекта инструментов нет — цена схемы в бюджете меняется.
    emit contextChanged();
}

bool ChatController::toolsEnabled() const
{
    return m_settings.mode == QLatin1String("agent") && !m_projectRoot.isEmpty() &&
           QFileInfo(m_projectRoot).isDir();
}

// Схема инструментов: имена, аргументы и правила живут в ToolSchema (там же
// замер их цены в токенах), контроллер только решает, когда их давать.
QJsonArray ChatController::toolsSchema() const
{
    // Род задачи — команда композера на этот ход (/explain, /review, /plan,
    // /tests): подмножество схемы вместо всех инструментов, потому что цена
    // схемы платится на каждом шаге цикла. Без команды — вся схема.
    return ToolSchema::definitions(m_settings.access, m_commandHint);
}

// Карточка инструмента. Сводка и блоки приходят готовыми из ToolFeed: весь
// разбор markdown живёт в потоке агента, а UI-поток только вставляет строку.
int ChatController::appendToolCard(const QString &name, const ToolFeed &feed, int elapsedMs,
                                   bool ok, const UndoInfo &undo)
{
    const int row = m_messages.size();
    beginInsertRows(QModelIndex(), row, row);
    Message message;
    message.kind = QStringLiteral("tool");
    message.text = feed.text;
    message.blocks = feed.blocks;
    message.toolName = name;
    message.toolSummary = feed.summary;
    // Куда ведёт вывод: «перейти» в шапке карточки. Считается здесь, один раз
    // на карточку (см. toolTargetsFor).
    message.toolTargets = toolTargetsFor(feed.text);
    message.toolMs = elapsedMs;
    message.toolOk = ok;
    // Откат живёт на строке, а не в карточке: reuseItems иначе перенёс бы
    // кнопку на соседний вызов (та же причина, что у toolExpanded).
    message.toolUndo = undo.path;
    message.toolUndoSnapshot = undo.snapshot;
    message.toolUndoStamp = undo.stamp;
    // В «Подробной» плотности карточки раскрыты сразу — состояние всё равно
    // в модели, делегат его только читает (reuseItems).
    message.toolExpanded = m_settings.density == QLatin1String("detailed");
    m_messages.append(message);
    endInsertRows();
    // Вывод инструмента уехал в рабочий диалог шага — контекст вырос.
    emit contextChanged();
    return row;
}

// Синхронный путь — только для отладочной ленты (CHUI_DEBUG_AI_FEED): в рабочем
// цикле агента вывод всегда готовится в его потоке.
int ChatController::appendToolResult(const QString &name, const QString &output, int elapsedMs,
                                     bool ok)
{
    return appendToolCard(name, prepareToolFeed(output), elapsedMs, ok);
}

// Где в выводе карточки «путь:строка» — по ним в шапке появляется «перейти»
// (TASKS.md, «Чат»). Разбор здесь, а не в QML: форматов два десятка
// (search_text, diagnostics, git_diff, шапка read_file), а делегат не должен
// разбирать текст на каждой пересборке вёрстки. Путь сразу абсолютный —
// открывать его будет редактор.
QVariantList ChatController::toolTargetsFor(const QString &text) const
{
    QVariantList targets;
    if (text.isEmpty() || m_projectRoot.isEmpty())
        return targets;
    // Шапка read_file: «src/main.cpp (строки 5-20 из 100, sha1=…)».
    static const QRegularExpression head(QStringLiteral(R"(^\s*(\S[^\n(]*?)\s+\(строки\s+(\d+)-)"));
    // Строка вывода: «путь/файл.cpp:12: текст» или «файл.cpp:12:5» — колонка
    // в переходе не участвует, её только надо не съесть как строку.
    static const QRegularExpression hit(QStringLiteral(R"(([\w./+-]+\.[A-Za-z0-9_+-]+):(\d+))"));
    const QDir root(m_projectRoot);
    QSet<QString> seen;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        QString rawPath;
        int lineNumber = 0;
        const QRegularExpressionMatch headMatch = head.match(line);
        if (headMatch.hasMatch()) {
            rawPath = headMatch.captured(1).trimmed();
            lineNumber = headMatch.captured(2).toInt();
        } else {
            const QRegularExpressionMatch hitMatch = hit.match(line);
            if (!hitMatch.hasMatch())
                continue;
            rawPath = hitMatch.captured(1);
            lineNumber = hitMatch.captured(2).toInt();
        }
        if (rawPath.isEmpty() || lineNumber <= 0)
            continue;
        bool inside = false;
        const QString absolute = FileTools::resolveInProject(m_projectRoot, rawPath, &inside);
        if (!inside)
            continue;
        const QString key = absolute + QLatin1Char(':') + QString::number(lineNumber);
        if (seen.contains(key))
            continue;
        seen.insert(key);
        targets.append(QVariantMap{
            {QStringLiteral("path"), absolute},
            {QStringLiteral("line"), lineNumber},
            {QStringLiteral("label"),
             root.relativeFilePath(absolute) + QLatin1Char(':') + QString::number(lineNumber)}});
        // Три цели — уже выбор; больше в шапку карточки не влезает.
        if (targets.size() >= 3)
            break;
    }
    return targets;
}

// Вывод готовится в потоке агента, карточка вставляется по его finished.
// UI-поток за это время свободен: лента и редактор не замирают ни на шаге
// «прочитай файл», ни на `run_command`, вернувшем мегабайт лога.
void ChatController::appendToolCardAsync(const QString &name, const QString &output, int elapsedMs,
                                         bool ok, const UndoInfo &undo)
{
    const quint64 seq = ++m_toolSeq;
    auto *watcher = new QFutureWatcher<ToolFeed>(this);
    connect(watcher, &QFutureWatcher<ToolFeed>::finished, this,
            [this, watcher, seq, name, elapsedMs, ok, undo] {
                const ToolFeed feed = watcher->result();
                watcher->deleteLater();
                if (seq != m_toolSeq)
                    return; // ход отменён или начался новый — карточка устарела
                appendToolCard(name, feed, elapsedMs, ok, undo);
            });
    watcher->setFuture(QtConcurrent::run(m_agentPool, prepareToolFeed, output));
}

// find_references — «кто это использует»: одна позиция вместо чтения кучи
// файлов через search_text (там шум в комментариях и лишние read_file).
// Ответ приходит не сразу, поэтому у вызова свой путь: запрос серверу, затем
// чтение строк-контекста и completeCallAsync, как у остальных инструментов.
void ChatController::startReferences(const QJsonObject &call, const QJsonObject &arguments)
{
    const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
    // Строка — с 1, как у read_file; колонка — тоже с 1 и необязательна:
    // объявление символа почти всегда одно на строке.
    const int line = arguments.value(QStringLiteral("line")).toInt(0);
    const int character = qMax(1, arguments.value(QStringLiteral("character")).toInt(1));

    bool inside = false;
    const QString absolute = FileTools::resolveInProject(m_projectRoot, path, &inside);
    if (!inside) {
        completeCallAsync(call, QStringLiteral("путь вне проекта: %1").arg(path), 0, false);
        return;
    }
    if (line < 1) {
        completeCallAsync(call,
                          QStringLiteral("нужна строка с 1: find_references ищет символ в позиции"),
                          0, false);
        return;
    }
    if (!m_lsp) {
        completeCallAsync(call,
                          QStringLiteral("языкового сервера нет: кто это использует — ищи "
                                         "search_text"),
                          0, false);
        return;
    }
    // Файл, которого сервер не знает, менеджер откроет сам (этап 0): иначе
    // запрос ушёл бы в пустоту, а «ссылок нет» было бы ложью.
    const QString relative = QDir(m_projectRoot).relativeFilePath(absolute);
    if (!m_lsp->prepareDocument(absolute)) {
        completeCallAsync(
            call,
            QStringLiteral("%1: языкового сервера для файла нет — ищи search_text").arg(relative),
            0, false);
        return;
    }
    // Сервер поднимается отдельным процессом: честнее сказать «повтори», чем
    // выдать «не умеет» на сервер, который ещё не ответил на initialize.
    if (m_lsp->serverState(absolute) == QLatin1String("starting")) {
        completeCallAsync(call,
                          QStringLiteral("сервер ещё запускается: повтори вызов через пару секунд"),
                          0, false);
        return;
    }
    if (!m_lsp->supportsReferences(absolute)) {
        completeCallAsync(call,
                          QStringLiteral("сервер не умеет references: кто это использует — ищи "
                                         "search_text"),
                          0, false);
        return;
    }

    // Ожидание ответа: позиция запоминается (по ней отличаем свой ответ от
    // чужого), номер поколения — чтобы «стоп» или новый ход его отменили.
    m_refCall = call;
    m_refPath = absolute;
    m_refLine = line - 1;
    m_refCharacter = character - 1;
    m_refSeq = ++m_toolSeq;
    m_lsp->requestReferences(absolute, m_refLine, m_refCharacter);
}

void ChatController::finishReferences(const QString &path, int line, int character,
                                      const QVariantList &locations)
{
    if (m_refCall.isEmpty() || !m_busy || m_refSeq != m_toolSeq)
        return;
    // Ответ мог прийти на запрос редактора (он спрашивает тем же сигналом) —
    // чужое место вызов агента не завершает.
    if (path != m_refPath || line != m_refLine || character != m_refCharacter)
        return;
    const QJsonObject call = m_refCall;
    m_refCall = QJsonObject();
    const int elapsedMs = int(m_toolClock.elapsed());
    qInfo("[INFO] TOOL find_references ok=1 %dms refs=%d", elapsedMs, int(locations.size()));
    // Карточка готовится в фоне, как у остальных инструментов: шаговый цикл
    // продолжается из её finished.
    completeCallAsync(call, FileTools::formatReferences(m_projectRoot, locations), elapsedMs, true);
}

// find_symbol — «где объявлен»: имя спрашивают у сервера (workspace/symbol),
// а не ищут чтением файлов. Позиция не нужна, документ открывать не надо:
// сервер отвечает по своему индексу проекта.
void ChatController::startFindSymbol(const QJsonObject &call, const QJsonObject &arguments)
{
    const QString query = arguments.value(QStringLiteral("query")).toString().trimmed();
    if (query.isEmpty()) {
        completeCallAsync(call, QStringLiteral("нужно имя: query (например, ChatController::send)"),
                          0, false);
        return;
    }
    if (!m_lsp) {
        completeCallAsync(call,
                          QStringLiteral("языкового сервера нет: где объявлен символ — "
                                         "file_skeleton или search_text"),
                          0, false);
        return;
    }
    // prepare поднимает сервер, если ни один ещё не запущен: без него поиск
    // по имени молчал бы, и «где объявлен» превращалось бы в отказ новичку.
    if (!m_lsp->prepareWorkspaceSymbols()) {
        completeCallAsync(call,
                          QStringLiteral("сервер не ищет по имени (workspace/symbol) или ещё "
                                         "запускается: повтори или ищи file_skeleton/search_text"),
                          0, false);
        return;
    }
    m_symbolCall = call;
    m_symbolQuery = query;
    m_symbolSeq = ++m_toolSeq;
    m_lsp->requestWorkspaceSymbols(query);
}

void ChatController::finishWorkspaceSymbols(const QString &query, const QVariantList &items)
{
    if (m_symbolCall.isEmpty() || !m_busy || m_symbolSeq != m_toolSeq)
        return;
    // Сервер отвечает тем же сигналом на чужие запросы — сверяем имя.
    if (query != m_symbolQuery)
        return;
    const QJsonObject call = m_symbolCall;
    m_symbolCall = QJsonObject();
    const int elapsedMs = int(m_toolClock.elapsed());
    qInfo("[INFO] TOOL find_symbol ok=1 %dms symbols=%d", elapsedMs, int(items.size()));
    completeCallAsync(call, FileTools::formatWorkspaceSymbols(m_projectRoot, query, items),
                      elapsedMs, true);
}

// file_skeleton: карта файла от сервера (documentSymbol) — сигнатуры, типы и
// вложенность по документации сервера, а не по отступам. false — сервера нет,
// файл ему незнаком или он ещё стартует: тогда работает своя карта (Skeleton).
bool ChatController::startSkeletonFromServer(const QJsonObject &call, const QJsonObject &arguments)
{
    if (!m_lsp)
        return false;
    const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
    if (path.isEmpty())
        return false;
    bool inside = false;
    const QString absolute = FileTools::resolveInProject(m_projectRoot, path, &inside);
    if (!inside)
        return false; // отказ и его текст — те же, что у FileTools
    // prepareDocument и поднимает сервер, и открывает документ: documentSymbol
    // спрашивает открытый документ, а не диск.
    if (!m_lsp->prepareDocument(absolute) || !m_lsp->supportsDocumentSymbol(absolute))
        return false;
    m_skelCall = call;
    m_skelPath = absolute;
    m_skelArguments = arguments;
    m_skelSeq = ++m_toolSeq;
    m_skelTimer->start();
    m_lsp->requestDocumentSymbol(absolute);
    return true;
}

void ChatController::finishDocumentSymbols(const QString &path, const QVariantList &items)
{
    if (m_skelCall.isEmpty() || path != m_skelPath)
        return;
    m_skelTimer->stop();
    const QJsonObject call = m_skelCall;
    m_skelCall = QJsonObject();
    const int elapsedMs = int(m_toolClock.elapsed());
    qInfo("[INFO] TOOL file_skeleton ok=1 %dms server=1 symbols=%d", elapsedMs, int(items.size()));
    // Путь — от корня проекта, как у остальных инструментов: абсолютный путь
    // модели ничего не говорит о проекте.
    const QString relative = QDir(m_projectRoot).relativeFilePath(path);
    completeCallAsync(call, FileTools::formatDocumentSymbols(relative, items), elapsedMs, true);
}

// Сервер промолчал: карту строит своя ветка (FileTools + Skeleton), а не
// пустота. Таймер один — второй вызов шага его перезапускает.
void ChatController::timeoutSkeleton()
{
    if (m_skelCall.isEmpty())
        return;
    const QJsonObject call = m_skelCall;
    const QJsonObject arguments = m_skelArguments;
    m_skelCall = QJsonObject();
    qInfo("[INFO] TOOL file_skeleton server timeout %dms", kSkeletonTimeoutMs);
    startFileTool(call, QStringLiteral("file_skeleton"), arguments);
}

// call_hierarchy — «кто это зовёт» и обратный ход «кого зовёт»: уводит вверх
// или вниз по символу. Путь тот же: запрос серверу, два его ответа
// (prepareCallHierarchy, затем incomingCalls/outgoingCalls) и completeCallAsync
// с готовым списком — без чтения файлов моделью.
void ChatController::startCallHierarchy(const QJsonObject &call, const QJsonObject &arguments)
{
    const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
    const int line = arguments.value(QStringLiteral("line")).toInt(0);
    const int character = qMax(1, arguments.value(QStringLiteral("character")).toInt(1));
    // Направление — одна строка в аргументах, а не второй инструмент: протокол
    // тот же, и второй инструмент стоил бы ~100 токенов схемы на каждом шаге.
    // Пусто — привычное «кто зовёт»: так велит себя call_hierarchy в правиле.
    const QString direction =
        arguments.value(QStringLiteral("direction")).toString().trimmed().toLower();
    const bool outgoing =
        direction == QLatin1String("outgoing") || direction == QLatin1String("out");
    if (!direction.isEmpty() && !outgoing && direction != QLatin1String("incoming") &&
        direction != QLatin1String("in")) {
        completeCallAsync(call,
                          QStringLiteral("direction: incoming (кто зовёт) или outgoing "
                                         "(кого зовёт), а не «%1»")
                              .arg(direction),
                          0, false);
        return;
    }

    bool inside = false;
    const QString absolute = FileTools::resolveInProject(m_projectRoot, path, &inside);
    if (!inside) {
        completeCallAsync(call, QStringLiteral("путь вне проекта: %1").arg(path), 0, false);
        return;
    }
    if (line < 1) {
        completeCallAsync(call,
                          QStringLiteral("нужна строка с 1: call_hierarchy ищет символ в позиции"),
                          0, false);
        return;
    }
    if (!m_lsp) {
        completeCallAsync(call,
                          outgoing ? QStringLiteral("языкового сервера нет: кого зовёт символ — "
                                                    "ищи search_text")
                                   : QStringLiteral("языкового сервера нет: кто это зовёт — ищи "
                                                    "search_text"),
                          0, false);
        return;
    }
    const QString relative = QDir(m_projectRoot).relativeFilePath(absolute);
    if (!m_lsp->prepareDocument(absolute)) {
        completeCallAsync(
            call,
            QStringLiteral("%1: языкового сервера для файла нет — ищи search_text").arg(relative),
            0, false);
        return;
    }
    if (m_lsp->serverState(absolute) == QLatin1String("starting")) {
        completeCallAsync(call,
                          QStringLiteral("сервер ещё запускается: повтори вызов через пару секунд"),
                          0, false);
        return;
    }
    // Направления проверяются отдельно: сервер вправе объявить один ход и не
    // объявить другой, и молчание вернулось бы как «вызовов нет».
    const bool supported =
        outgoing ? m_lsp->supportsOutgoingCalls(absolute) : m_lsp->supportsIncomingCalls(absolute);
    if (!supported) {
        completeCallAsync(
            call,
            outgoing ? QStringLiteral("сервер не умеет искать исходящие вызовы "
                                      "(callHierarchy/outgoingCalls): кого зовёт символ — ищи "
                                      "search_text")
                     : QStringLiteral("сервер не умеет искать вызовы "
                                      "(callHierarchy/incomingCalls): кто это зовёт — ищи "
                                      "search_text"),
            0, false);
        return;
    }

    m_callCall = call;
    m_callPath = absolute;
    m_callLine = line - 1;
    m_callCharacter = character - 1;
    m_callOutgoing = outgoing;
    m_callSeq = ++m_toolSeq;
    m_lsp->requestCallHierarchy(absolute, m_callLine, m_callCharacter, m_callOutgoing);
}

void ChatController::finishCallHierarchy(const QString &path, int line, int character,
                                         const QVariantMap &hierarchy)
{
    if (m_callCall.isEmpty() || !m_busy || m_callSeq != m_toolSeq)
        return;
    // Тем же сигналом отвечает сервер и на запрос редактора — чужое место
    // вызов агента не завершает.
    if (path != m_callPath || line != m_callLine || character != m_callCharacter)
        return;
    const QJsonObject call = m_callCall;
    m_callCall = QJsonObject();
    const int elapsedMs = int(m_toolClock.elapsed());
    const bool available = hierarchy.value(QStringLiteral("available")).toBool();
    const int count = hierarchy.value(QStringLiteral("calls")).toList().size();
    qInfo("[INFO] TOOL call_hierarchy ok=%d %dms calls=%d direction=%s", int(available), elapsedMs,
          count, m_callOutgoing ? "outgoing" : "incoming");
    // available=false — вызов закрывается ошибкой с причиной в тексте: модель
    // должна знать, что ответа нет, а не считать пустой список «никто не зовёт».
    completeCallAsync(call, FileTools::formatCallHierarchy(m_projectRoot, hierarchy), elapsedMs,
                      available);
}

// diagnostics — срез модели панели «Проблемы». Push-диагностика приходит когда
// захочет сервер, а агент пишет файлы мимо редактора: у clangd 3.17 после такой
// правки шаг видел бы прежнее «чисто». Поэтому сначала спрашиваем сервер сами
// (textDocument/diagnostic), и только потом берём срез — ждём не дольше
// kDiagnosticsTimeoutMs, без сервера ответ тот же, что раньше.
void ChatController::startDiagnostics(const QJsonObject &call, const QJsonObject &arguments)
{
    const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
    QString filter;
    if (!path.isEmpty()) {
        bool inside = false;
        filter = FileTools::resolveInProject(m_projectRoot, path, &inside);
        if (!inside) {
            completeCallAsync(call, QStringLiteral("путь вне проекта: %1").arg(path), 0, false);
            return;
        }
    }
    if (!m_diagnostics) {
        completeCallAsync(call, QStringLiteral("диагностики нет: панель «Проблемы» не подключена"),
                          0, false);
        return;
    }

    // Кого спрашивать: конкретный файл или всё, что сервер держит открытым.
    // Закрытые файлы спросить нельзя — их у сервера нет, и это честно.
    QStringList targets;
    if (m_lsp)
        targets = filter.isEmpty() ? m_lsp->openDocuments() : QStringList{filter};

    QSet<QString> pending;
    for (const QString &target : std::as_const(targets)) {
        // prepareDocument открывает файл у сервера (или говорит, что языка
        // без сервера нет) — без этого запрос ушёл бы в пустоту.
        if (!m_lsp->prepareDocument(target))
            continue;
        if (!m_lsp->supportsPullDiagnostics(target))
            continue;
        pending.insert(target);
    }

    m_diagCall = call;
    m_diagFilter = filter;
    m_diagPending.clear();
    if (pending.isEmpty()) {
        // Спрашивать некого: сервера нет, он ещё поднимается или не умеет pull.
        completeDiagnostics();
        return;
    }
    for (const QString &target : std::as_const(pending))
        m_lsp->requestDiagnostics(target);
    m_diagPending = pending;
    m_diagSeq = ++m_toolSeq;
    m_diagTimer->start();
}

void ChatController::finishPullDiagnostics(const QString &path, const QVariantList &items)
{
    Q_UNUSED(items)
    // Автопроверка правки ждёт ответа по своему файлу и живёт вне вызова
    // `diagnostics`: свой хвост, свой таймер (см. startPostEditCheck).
    if (!m_checkPath.isEmpty() && path == m_checkPath) {
        // Модель панели обновляется сигналом diagnostics — он идёт раньше
        // pullDiagnostics, но полагаться на порядок подключений не будем:
        // срез читаем следующим витком, когда модель уже обновлена.
        QTimer::singleShot(0, this, [this, path]() {
            if (m_checkPath == path)
                completePostEditCheck();
        });
        return;
    }
    if (m_diagCall.isEmpty() || m_diagSeq != m_toolSeq)
        return;
    // Ответ мог прийти на запрос редактора — он идёт тем же путём
    // (`LspManager::pullDiagnostics`), поэтому чужой файл вызов не завершает.
    // Push сюда не попадает вовсе: он приходит в `diagnostics()`.
    if (!m_diagPending.remove(path))
        return;
    if (!m_diagPending.isEmpty())
        return;
    // Модель панели обновляется тем же сигналом (ApplicationController подключён
    // раньше), но полагаться на порядок подключений не будем: срез берём
    // следующим витком цикла, когда обработчики сигнала уже отработали.
    const quint64 seq = m_diagSeq;
    QTimer::singleShot(0, this, [this, seq]() {
        if (m_diagSeq == seq && m_toolSeq == seq)
            completeDiagnostics();
    });
}

void ChatController::completeDiagnostics()
{
    m_diagTimer->stop();
    m_diagPending.clear();
    const QJsonObject call = m_diagCall;
    m_diagCall = QJsonObject();
    if (call.isEmpty() || !m_diagnostics)
        return;
    const QVariantList all = m_diagnostics->allDiagnostics();
    const int elapsedMs = int(m_toolClock.elapsed());
    qInfo("[INFO] TOOL diagnostics ok=1 %dms items=%d file=%s", elapsedMs, int(all.size()),
          m_diagFilter.isEmpty() ? "project" : qUtf8Printable(QFileInfo(m_diagFilter).fileName()));
    completeCallAsync(call, FileTools::formatDiagnostics(m_projectRoot, m_diagFilter, all),
                      elapsedMs, true);
}

void ChatController::timeoutPullDiagnostics()
{
    if (m_diagCall.isEmpty() || m_diagSeq != m_toolSeq)
        return;
    // Сервер молчит: отдаём то, что уже есть в модели. «Пусто» лучше висящего
    // шага — агент хотя бы увидит, что сервер не ответил вовремя (в логе).
    qInfo("[INFO] TOOL diagnostics pull timeout %dms pending=%d", kDiagnosticsTimeoutMs,
          int(m_diagPending.size()));
    completeDiagnostics();
}

// Журнал чтения после вызова: обзор по маске приносит отпечатки сразу по
// многим файлам, остальные вызовы — один (stampPath/stamp). Запись на диск ещё
// и сбрасывает индекс проекта: search_text должен видеть файлы как есть.
void ChatController::mergeReadStamps(const QHash<QString, QString> &stamps, bool wrote)
{
    if (stamps.isEmpty())
        return;
    for (auto it = stamps.constBegin(); it != stamps.constEnd(); ++it) {
        // Журнал не растёт бесконечно: длинный ход читает десятки файлов, а
        // старые записи уже не спасают ни от чего — история чтения
        // восстанавливается по требованию.
        if (m_readStamps.size() >= kReadStampsMax && !m_readStamps.contains(it.key()))
            m_readStamps.clear();
        m_readStamps.insert(it.key(), it.value());
    }
    if (wrote)
        ProjectIndex::invalidate(m_projectRoot);
}

void ChatController::notifyLspFilesChanged(const QStringList &paths)
{
    if (!m_lsp || paths.isEmpty())
        return;
    // Список может прийти и от отменённого вызова: запись на диск уже была,
    // и сервер обязан её увидеть. Поэтому вызов не сверяется с m_toolSeq.
    m_lsp->notifyFilesChanged(paths);
}

// «Вернуть как было» в карточке шага: файл возвращается к снимку, который
// сделала эта правка (см. ai/FileHistory.h). Откат отказывает, если файл
// правили ещё раз или снимок уже израсходован — молча затирать чужие правки
// нельзя, а именно их в файле и бывает.
QString ChatController::revertToolWrite(int row)
{
    return revertToolWriteImpl(row, nullptr);
}

QString ChatController::revertToolWriteImpl(int row, bool *ok)
{
    if (ok)
        *ok = false;
    if (row < 0 || row >= m_messages.size())
        return {};
    Message &message = m_messages[row];
    if (message.toolUndo.isEmpty() || message.toolUndoSnapshot.isEmpty())
        return {};

    const QString relative = message.toolUndo;
    // Шаг назад: у файла стек снимков, и до отката надо узнать, есть ли под
    // текущим слоем ещё один. Взять его после отката нельзя — текущий слой к
    // тому времени уже израсходован и из стека убран.
    const QString older = FileHistory::previous(m_projectRoot, relative, message.toolUndoSnapshot);
    QString absolute;
    QString sha1;
    // Откат перемещения трогает два пути: файл возвращается на старое место и
    // исчезает с нового — серверу надо сказать про оба.
    QStringList alsoChanged;
    const QString error =
        FileHistory::restore(m_projectRoot, relative, message.toolUndoSnapshot,
                             message.toolUndoStamp, &absolute, &sha1, &alsoChanged);
    if (!error.isEmpty()) {
        const QString text = QStringLiteral("вернуть %1 не удалось: %2").arg(relative, error);
        setStatus(text);
        return text;
    }
    if (ok)
        *ok = true;

    // Журнал чтения: текст в файле теперь тот, что был до правки, — по нему
    // и сверяется следующая правка без base_sha1. Удалённый файл из журнала
    // убирается: сверять будет нечего.
    if (sha1.isEmpty()) {
        m_readStamps.remove(relative);
        ProjectIndex::invalidate(m_projectRoot);
    } else {
        mergeReadStamps(QHash<QString, QString>{{relative, sha1}}, true);
    }
    // Открытая вкладка перечитает файл сама (наблюдатель в ApplicationController),
    // а серверу сказать надо: откат прошёл мимо него.
    notifyLspFilesChanged(QStringList{absolute} + alsoChanged);

    // Слой израсходован — но под ним может быть ещё один: тогда карточка
    // предлагает следующий шаг назад, и отпечатком считается то, что только
    // что легло на диск. Файла нет — шагов назад больше нет: до правки его
    // тоже не было, и возвращать по шагам нечего.
    message.toolDiff.clear();
    if (!older.isEmpty() && !sha1.isEmpty()) {
        message.toolUndoSnapshot = older;
        message.toolUndoStamp = sha1;
        message.toolSummary =
            QStringLiteral("%1 · возвращено как было · есть ещё шаг назад").arg(relative);
    } else {
        message.toolUndo.clear();
        message.toolUndoSnapshot.clear();
        message.toolUndoStamp.clear();
        message.toolSummary = sha1.isEmpty()
                                  ? QStringLiteral("%1 · удалён как до правки").arg(relative)
                                  : QStringLiteral("%1 · возвращено как было").arg(relative);
    }
    const QModelIndex changed = index(row, 0);
    emit dataChanged(changed, changed, {ToolUndoRole, ToolDiffRole, ToolSummaryRole});
    scheduleThreadSave();

    const QString text = QStringLiteral("вернул как было: %1").arg(relative);
    setStatus(text);
    return text;
}

// Начало «этого хода» в ленте — строка последнего вопроса. Всё, что ниже неё,
// и есть правки хода: выше — прошлые ходы, и трогать их ревизией нельзя.
int ChatController::turnStart() const
{
    for (int row = m_messages.size() - 1; row >= 0; --row) {
        if (m_messages.at(row).kind == QLatin1String("user"))
            return row;
    }
    return 0;
}

QVariantList ChatController::turnWrites() const
{
    QVariantList writes;
    for (int row = turnStart(); row < m_messages.size(); ++row) {
        const Message &message = m_messages.at(row);
        // Живой снимок: у откатанной карточки его уже нет, и обещать откат
        // второй раз нельзя.
        if (message.toolUndo.isEmpty() || message.toolUndoSnapshot.isEmpty())
            continue;
        writes.append(QVariantMap{{"row", row},
                                  {"path", message.toolUndo},
                                  {"summary", message.toolSummary},
                                  {"stamp", message.toolUndoStamp}});
    }
    return writes;
}

QString ChatController::turnWriteDiff(int row) const
{
    if (row < 0 || row >= m_messages.size())
        return QString();
    const Message &message = m_messages.at(row);
    if (message.toolUndo.isEmpty() || message.toolUndoSnapshot.isEmpty())
        return QStringLiteral("снимка нет: правку уже вернули или файл правился ещё раз");

    bool absent = false;
    QString error;
    const QString before = FileHistory::preview(m_projectRoot, message.toolUndo,
                                                message.toolUndoSnapshot, &absent, &error);
    if (!error.isEmpty())
        return error;

    // Что лежит на диске сейчас: дифф считается против снимка, а не против
    // записи вызова — файл мог измениться и после агента.
    QFile file(QDir(m_projectRoot).absoluteFilePath(message.toolUndo));
    const bool exists = file.exists();
    QString after;
    if (exists && file.open(QIODevice::ReadOnly))
        after = QString::fromUtf8(file.read(kContextFileLimit));
    else if (exists)
        return QStringLiteral("%1 не читается: %2").arg(message.toolUndo, file.errorString());

    // Файла до правки не было: дифф не нужен, важен сам факт — откат его удалит.
    if (absent)
        return QStringLiteral("%1 создан этим ходом: до правки файла не было%2")
            .arg(message.toolUndo, exists ? QStringLiteral(", сейчас он на диске")
                                          : QStringLiteral(", и сейчас его тоже нет"));
    if (!exists)
        return QStringLiteral("%1 удалён после правки — откат вернёт его из снимка")
            .arg(message.toolUndo);

    const QString diff = FileTools::changedDiff(before, after);
    return diff.isEmpty() ? QStringLiteral("%1 с тех пор не менялся: на диске ровно то, что было "
                                           "до правки")
                                .arg(message.toolUndo)
                          : diff;
}

// Дифф у самой карточки шага: тот же текст, что у панели «Правки хода», но
// рядом с сообщением, которое правило файл. Считается по требованию: чтение
// файла и дифф на каждую вставку строки в ленту — это работа в UI-потоке на
// каждое действие агента, а нужен он только тому, кто его открыл.
QString ChatController::toggleToolDiff(int row)
{
    if (row < 0 || row >= m_messages.size())
        return QString();
    Message &message = m_messages[row];
    if (message.toolUndo.isEmpty() || message.toolUndoSnapshot.isEmpty())
        return QString();

    // Открыт — закрываем: второй клик по «дифф» не должен оставлять блок
    // висеть на экране.
    if (!message.toolDiff.isEmpty()) {
        message.toolDiff.clear();
        const QModelIndex changed = index(row, 0);
        emit dataChanged(changed, changed, {ToolDiffRole});
        return QString();
    }

    message.toolDiff = turnWriteDiff(row);
    const QModelIndex changed = index(row, 0);
    emit dataChanged(changed, changed, {ToolDiffRole});
    return message.toolDiff;
}

// «Оставить как есть»: решение человека, а не правка файла — на диске уже то,
// что записал агент. Снимок при этом забывается: откат после «оставить»
// предлагать нельзя, иначе кнопка «вернуть как было» спорит с решением.
QString ChatController::acceptToolWrite(int row)
{
    if (row < 0 || row >= m_messages.size())
        return QString();
    Message &message = m_messages[row];
    if (message.toolUndo.isEmpty())
        return QString();

    const QString relative = message.toolUndo;
    message.toolUndo.clear();
    message.toolUndoSnapshot.clear();
    message.toolUndoStamp.clear();
    message.toolDiff.clear();
    message.toolSummary = QStringLiteral("%1 · оставлено как есть").arg(relative);
    const QModelIndex changed = index(row, 0);
    emit dataChanged(changed, changed, {ToolUndoRole, ToolDiffRole, ToolSummaryRole});
    scheduleThreadSave();

    const QString text = QStringLiteral("оставил как есть: %1").arg(relative);
    setStatus(text);
    return text;
}

QString ChatController::revertTurnWrites()
{
    QVector<int> rows;
    for (int row = turnStart(); row < m_messages.size(); ++row) {
        const Message &message = m_messages.at(row);
        if (!message.toolUndo.isEmpty() && !message.toolUndoSnapshot.isEmpty())
            rows.append(row);
    }
    if (rows.isEmpty()) {
        const QString text = QStringLiteral("этот ход файлов не трогал — возвращать нечего");
        setStatus(text);
        return text;
    }

    // Обратный порядок: последняя правка откатывается первой. Для разных файлов
    // это не важно, а для одного — единственный порядок, в котором откат может
    // сработать: слои стека снимаются сверху (см. ai/FileHistory.h).
    int done = 0;
    QStringList failed;
    for (int i = rows.size() - 1; i >= 0; --i) {
        const int row = rows.at(i);
        const QString relative = m_messages.at(row).toolUndo;
        bool reverted = false;
        revertToolWriteImpl(row, &reverted);
        if (reverted)
            ++done;
        else
            failed.append(relative);
    }

    // Соседняя правка того же файла могла забрать слой, на который карточка
    // теперь показывает «шаг назад»: такого снимка уже нет — не обещаем его.
    for (int row : rows) {
        Message &message = m_messages[row];
        if (message.toolUndo.isEmpty() || message.toolUndoSnapshot.isEmpty())
            continue;
        if (FileHistory::snapshots(m_projectRoot, message.toolUndo)
                .contains(message.toolUndoSnapshot))
            continue;
        message.toolUndo.clear();
        message.toolUndoSnapshot.clear();
        message.toolUndoStamp.clear();
        message.toolDiff.clear();
        const QModelIndex changed = index(row, 0);
        emit dataChanged(changed, changed, {ToolUndoRole, ToolDiffRole});
    }

    QString text = done > 0 ? QStringLiteral("вернул файлов: %1").arg(done) : QString();
    if (!failed.isEmpty()) {
        if (!text.isEmpty())
            text += QStringLiteral("; ");
        // Честная граница: изменённый после агента файл не возвращается вовсе,
        // а правки, которых больше нет в стеке истории, вернуть нечем.
        text += QStringLiteral("не вышло вернуть: %1").arg(failed.join(QStringLiteral(", ")));
    }
    setStatus(text);
    return text;
}

// Форматирование сразу после своей правки. Диапазон приходит из FileTools
// (общий префикс/суффикс двух версий текста), а применяет его сервер: своё
// форматирование уже есть у clang-format, которое агент и так зовёт через
// run_command, а серверное знает стиль проекта.
//
// Сначала документ переоткрывается: агент пишет файл мимо редактора, и сервер
// иначе считал бы диапазоны по старому тексту (и выровнял бы не то).
bool ChatController::startFormatAfterEdit(const QJsonObject &call, const QString &output,
                                          const QString &stampPath, int startLine, int endLine,
                                          const UndoInfo &undo)
{
    if (!m_lsp || stampPath.isEmpty() || startLine < 0)
        return false;
    const QString absolute = QDir(m_projectRoot).absoluteFilePath(stampPath);
    // Сервер ещё поднимается: запрос ушёл бы в пустоту, и шаг агента ждал бы
    // таймаут. Правка уже на диске — завершаем без форматирования.
    if (m_lsp->serverState(absolute) == QLatin1String("starting"))
        return false;
    m_lsp->closeDocument(absolute);
    // prepareDocument читает файл с диска: это уже новый текст (правка только
    // что легла). false — языка без сервера нет, форматировать некому.
    if (!m_lsp->prepareDocument(absolute))
        return false;
    if (!m_lsp->supportsRangeFormatting(absolute))
        return false;

    m_formatCall = call;
    m_formatPath = absolute;
    m_formatOutput = output;
    m_formatUndo = undo;
    m_formatOk = true;
    m_formatElapsedMs = int(m_toolClock.elapsed());
    m_formatSeq = ++m_toolSeq;
    m_formatTimer->start();
    // Конец диапазона — начало строки после изменённой: так сервер видит
    // последнюю строку целиком, а не до её начала. Если такая строка уже за
    // концом файла, сервер ответит null — тогда форматирования не будет.
    m_lsp->requestRangeFormatting(absolute, startLine, 0, endLine + 1, 0);
    return true;
}

void ChatController::finishFormat(const QString &path, const QVariantList &edits)
{
    if (m_formatCall.isEmpty() || path != m_formatPath)
        return;
    m_formatTimer->stop();
    const QJsonObject call = m_formatCall;
    m_formatCall = QJsonObject();
    const QString output = m_formatOutput;
    const int elapsedMs = m_formatElapsedMs;
    const bool ok = m_formatOk;

    // Сервер промолчал (null): выравнивать нечего, вызов завершается как обычно.
    if (edits.isEmpty()) {
        const UndoInfo undo = m_formatUndo;
        m_formatUndo = UndoInfo();
        // Файл уже записан — автопроверка правки всё равно нужна.
        if (!startPostEditCheck(call, output, elapsedMs, ok, undo, path))
            completeCallAsync(call, output, elapsedMs, ok, undo);
        return;
    }

    // Правки форматирования пишутся тем же путём, что переименование:
    // проверка диапазонов, QSaveFile, отпечатки в журнал чтения. Неудача
    // форматирования не делает вызов ошибочным: правка уже на диске.
    FileTools::Context context{m_projectRoot, m_settings.access};
    context.readStamps = m_readStamps;
    const QVariantList files{
        QVariantMap{{QStringLiteral("path"), QDir(m_projectRoot).relativeFilePath(m_formatPath)},
                    {QStringLiteral("edits"), edits}}};

    auto *watcher = new QFutureWatcher<FileTools::Result>(this);
    connect(
        watcher, &QFutureWatcher<FileTools::Result>::finished, this,
        [this, watcher, call, output, elapsedMs, ok, path, count = int(edits.size())] {
            const FileTools::Result formatted = watcher->result();
            watcher->deleteLater();
            mergeReadStamps(formatted.stamps, !formatted.stamps.isEmpty());
            notifyLspFilesChanged(formatted.writtenPaths);
            const QString text =
                formatted.ok
                    ? output + QStringLiteral("\nотформатировано сервером")
                    : output +
                          QStringLiteral("\nформатирование пропущено: %1").arg(formatted.output);
            qInfo("[INFO] TOOL format ok=%d edits=%d", int(formatted.ok), count);
            if (!m_busy)
                return;
            // Сервер переписал файл ещё раз: откат сверяется с тем, что
            // лежит на диске теперь, иначе он всегда отказывал бы «файл
            // изменён после правки». Снимок при этом тот же — текст до
            // правки агента, а не после форматирования.
            if (formatted.ok && !formatted.stamp.isEmpty())
                m_formatUndo.stamp = formatted.stamp;
            const int doneMs = int(m_toolClock.elapsed());
            const UndoInfo undo = m_formatUndo;
            m_formatUndo = UndoInfo();
            // Форматирование переписало файл ещё раз — проверку делаем
            // после него: иначе ошибки считались бы по другому тексту.
            if (!startPostEditCheck(call, text, doneMs, ok, undo, path))
                completeCallAsync(call, text, doneMs, ok, undo);
        });
    watcher->setFuture(QtConcurrent::run(
        m_agentPool, [context, files]() { return FileTools::applyServerEdits(context, files); }));
}

// Сервер не ответил за kFormatTimeoutMs: вызов завершается без выравнивания,
// с пометкой в выводе — иначе шаг агента висел бы на упавшем сервере.
void ChatController::timeoutFormat()
{
    if (m_formatCall.isEmpty())
        return;
    const QJsonObject call = m_formatCall;
    const QString path = m_formatPath;
    const QString output = m_formatOutput + QStringLiteral("\nформатирование: сервер не ответил");
    const int elapsedMs = m_formatElapsedMs;
    const bool ok = m_formatOk;
    const UndoInfo undo = m_formatUndo;
    m_formatCall = QJsonObject();
    m_formatUndo = UndoInfo();
    // Файл записан — автопроверка правки нужна и без форматирования.
    if (!startPostEditCheck(call, output, elapsedMs, ok, undo, path))
        completeCallAsync(call, output, elapsedMs, ok, undo);
}

// Автопроверка правки: после edit_file/write_file модель видит ошибки файла
// в том же ответе инструмента. Раньше о сломанном коде она узнавала только
// следующим `diagnostics` — отдельным шагом, которого могло и не быть.
// Спрашиваем сервер тем же pull-запросом, что и инструмент `diagnostics`:
// push после чужой записи приходит не всегда, а ждать его внутри шага нечем.
bool ChatController::startPostEditCheck(const QJsonObject &call, const QString &output,
                                        int elapsedMs, bool ok, const UndoInfo &undo,
                                        const QString &absolutePath)
{
    if (!ok || absolutePath.isEmpty() || !m_diagnostics)
        return false;

    // Сервер ещё поднимается или не умеет pull: спрашивать некого — берём
    // готовый срез модели и не держим шаг таймаутом.
    bool pull = false;
    if (m_lsp && m_lsp->prepareDocument(absolutePath) &&
        m_lsp->serverState(absolutePath) != QLatin1String("starting") &&
        m_lsp->supportsPullDiagnostics(absolutePath))
        pull = true;

    m_checkCall = call;
    m_checkOutput = output;
    m_checkElapsedMs = elapsedMs;
    m_checkOk = ok;
    m_checkUndo = undo;
    m_checkPath = absolutePath;
    // -1 — до правки было неизвестно (панель файла ещё не видела): считаем, что
    // ошибок не было, и честно отдаём все сегодняшние как «новые».
    m_checkBefore = qMax(0, m_editBaseline);
    m_editBaseline = -1;
    if (!pull) {
        completePostEditCheck();
        return true;
    }
    m_checkTimer->start();
    m_lsp->requestDiagnostics(absolutePath);
    return true;
}

// Строка проверки — в тексте ответа, а не отдельной карточкой: модель читает
// тот же tool-вывод, что и раньше, только со свежими ошибками файла.
void ChatController::completePostEditCheck()
{
    m_checkTimer->stop();
    if (m_checkPath.isEmpty())
        return;
    const QJsonObject call = m_checkCall;
    QString text = m_checkOutput;
    const int elapsedMs = m_checkElapsedMs;
    const bool ok = m_checkOk;
    const UndoInfo undo = m_checkUndo;
    const QString absolute = m_checkPath;
    const int before = m_checkBefore;
    m_checkPath.clear();
    m_checkCall = QJsonObject();
    m_checkOutput.clear();
    m_checkUndo = UndoInfo();
    m_checkBefore = 0;

    const QString relative = QDir(m_projectRoot).relativeFilePath(absolute);
    // Счёт — в модели: у неё записи под рукой и сверка каноническая.
    const int after = m_diagnostics ? m_diagnostics->errorCountFor(absolute) : 0;
    const int added = after > before ? after - before : 0;
    if (after == 0) {
        text += QStringLiteral("\nпроверка: ошибок в %1 нет").arg(relative);
    } else if (added == 0) {
        text += QStringLiteral("\nпроверка: новых ошибок нет (в файле %1)").arg(after);
    } else {
        text += QStringLiteral("\nпроверка: новых ошибок %1 (в %2 — всего %3)")
                    .arg(added)
                    .arg(relative)
                    .arg(after);
    }
    qInfo("[INFO] TOOL check ok=%d errors=%d new=%d file=%s", int(ok), after, added,
          qUtf8Printable(relative));
    completeCallAsync(call, text, elapsedMs, ok, undo);
}

void ChatController::dropPostEditCheck()
{
    m_checkTimer->stop();
    m_checkPath.clear();
    m_checkCall = QJsonObject();
    m_checkOutput.clear();
    m_checkUndo = UndoInfo();
    m_checkBefore = 0;
    m_editBaseline = -1;
}

// rename_symbol — переименование символа по всему проекту средствами сервера.
// Своими силами это была бы серия edit_file, и одноимённые чужие символы
// переименовались бы заодно; сервер знает, где именно тот же символ.
// Шагов три: подготовка (можно ли и какое слово имя), правки, запись.
void ChatController::startRename(const QJsonObject &call, const QJsonObject &arguments)
{
    const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
    // Строка и колонка — с 1, как у read_file и find_references: колонка
    // здесь нужнее, чем там — по ней сервер отличает одноимённые символы.
    const int line = arguments.value(QStringLiteral("line")).toInt(0);
    const int character = qMax(1, arguments.value(QStringLiteral("character")).toInt(1));
    const QString newName = arguments.value(QStringLiteral("new_name")).toString().trimmed();

    bool inside = false;
    const QString absolute = FileTools::resolveInProject(m_projectRoot, path, &inside);
    if (!inside) {
        completeCallAsync(call, QStringLiteral("путь вне проекта: %1").arg(path), 0, false);
        return;
    }
    if (line < 1) {
        completeCallAsync(call,
                          QStringLiteral("нужна строка с 1: переименование ищет символ в позиции"),
                          0, false);
        return;
    }
    if (newName.isEmpty()) {
        completeCallAsync(call, QStringLiteral("пустое new_name: нужно новое имя символа"), 0,
                          false);
        return;
    }
    if (!m_lsp) {
        completeCallAsync(call,
                          QStringLiteral("языкового сервера нет: переименование — через "
                                         "edit_file с точными вхождениями"),
                          0, false);
        return;
    }
    const QString relative = QDir(m_projectRoot).relativeFilePath(absolute);
    if (!m_lsp->prepareDocument(absolute)) {
        completeCallAsync(call,
                          QStringLiteral("%1: языкового сервера для файла нет — переименование "
                                         "через edit_file")
                              .arg(relative),
                          0, false);
        return;
    }
    if (m_lsp->serverState(absolute) == QLatin1String("starting")) {
        completeCallAsync(call,
                          QStringLiteral("сервер ещё запускается: повтори вызов через пару секунд"),
                          0, false);
        return;
    }
    if (!m_lsp->supportsRename(absolute)) {
        completeCallAsync(call,
                          QStringLiteral("%1: сервер не умеет переименование — правь через "
                                         "edit_file")
                              .arg(relative),
                          0, false);
        return;
    }

    m_renameCall = call;
    m_renamePath = absolute;
    m_renameLine = line - 1;
    m_renameCharacter = character - 1;
    m_renameNewName = newName;
    m_renamePrepared = false;
    m_renameSeq = ++m_toolSeq;
    m_lsp->requestPrepareRename(absolute, m_renameLine, m_renameCharacter);
}

void ChatController::finishPrepareRename(const QString &path, int line, int character,
                                         const QVariantMap &info)
{
    if (m_renameCall.isEmpty() || !m_busy || m_renamePrepared || m_renameSeq != m_toolSeq)
        return;
    // Чужой ответ (этим сигналом может пользоваться и редактор) вызов не завершает.
    if (path != m_renamePath || line != m_renameLine || character != m_renameCharacter)
        return;

    if (!info.value(QStringLiteral("available")).toBool()) {
        const QJsonObject call = m_renameCall;
        m_renameCall = QJsonObject();
        QString message = info.value(QStringLiteral("message")).toString();
        if (message.isEmpty())
            message = QStringLiteral("в этой позиции переименовать нельзя");
        const QString relative = QDir(m_projectRoot).relativeFilePath(path);
        completeCallAsync(call, QStringLiteral("%1: %2").arg(relative, message),
                          int(m_toolClock.elapsed()), false);
        return;
    }

    // Позиция годная — просим сами правки. m_renamePrepared отличает ответ
    // rename от ответа подготовки: сигналом приходят оба и подряд.
    m_renamePrepared = true;
    m_lsp->requestRename(m_renamePath, m_renameLine, m_renameCharacter, m_renameNewName);
}

void ChatController::finishRename(const QString &path, int line, int character,
                                  const QVariantMap &edit)
{
    if (m_renameCall.isEmpty() || !m_busy || !m_renamePrepared || m_renameSeq != m_toolSeq)
        return;
    if (path != m_renamePath || line != m_renameLine || character != m_renameCharacter)
        return;

    const QJsonObject call = m_renameCall;
    m_renameCall = QJsonObject();
    m_renamePrepared = false;

    if (!edit.value(QStringLiteral("available")).toBool()) {
        QString message = edit.value(QStringLiteral("message")).toString();
        if (message.isEmpty())
            message = QStringLiteral("сервер не вернул правок");
        const QString relative = QDir(m_projectRoot).relativeFilePath(path);
        completeCallAsync(call, QStringLiteral("%1: %2").arg(relative, message),
                          int(m_toolClock.elapsed()), false);
        return;
    }

    // Правки по десяткам файлов: чтение, проверка диапазонов и запись — в пуле
    // агента, как у edit_file. Пути приходят абсолютные — их проверит
    // applyServerEdits (границы проекта и размеры файлов).
    const QVariantList files = edit.value(QStringLiteral("files")).toList();
    const QString newName = m_renameNewName;
    FileTools::Context context{m_projectRoot, m_settings.access};
    context.readStamps = m_readStamps;

    auto *watcher = new QFutureWatcher<FileTools::Result>(this);
    connect(watcher, &QFutureWatcher<FileTools::Result>::finished, this,
            [this, watcher, call, newName] {
                const FileTools::Result result = watcher->result();
                watcher->deleteLater();
                // Запись могла состояться и у отменённого вызова: журнал чтения
                // обновляем до проверки состояния.
                mergeReadStamps(result.stamps, !result.stamps.isEmpty());
                notifyLspFilesChanged(result.writtenPaths);
                const int elapsedMs = int(m_toolClock.elapsed());
                qInfo("[INFO] TOOL rename_symbol ok=%d %dms name=%s", int(result.ok), elapsedMs,
                      qUtf8Printable(newName));
                if (!m_busy) {
                    ToolFeed stopped;
                    stopped.text = QStringLiteral("```\n[остановлено]\n```");
                    stopped.blocks = Markdown::blocks(stopped.text);
                    appendToolCard(QStringLiteral("rename_symbol"), stopped, elapsedMs, false);
                    return;
                }
                completeCallAsync(call, result.output, elapsedMs, result.ok);
            });
    watcher->setFuture(QtConcurrent::run(m_agentPool, [context, files, newName]() {
        FileTools::Result result = FileTools::applyServerEdits(context, files);
        if (result.ok)
            result.output = QStringLiteral("переименовано в %1: %2").arg(newName, result.output);
        return result;
    }));
}

// code_action — быстрые правки, которые сервер предлагает к диагностике:
// добавить #include, импорт, Q_OBJECT. Своими силами это угадывание: сервер
// знает и вид ошибки, и что именно он умеет исправить.
//
// Два ответа подряд, как у rename: сначала список действий, затем правки
// выбранного. Модель номеров не знает, поэтому вызов без index возвращает
// список с номерами, а второй вызов (с index) применяет выбранное.
void ChatController::startCodeAction(const QJsonObject &call, const QJsonObject &arguments)
{
    const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
    // Строка и колонка — с 1, как у read_file и find_references.
    const int line = arguments.value(QStringLiteral("line")).toInt(0);
    const int character = qMax(1, arguments.value(QStringLiteral("character")).toInt(1));
    const int index = arguments.value(QStringLiteral("index")).toInt(0);

    bool inside = false;
    const QString absolute = FileTools::resolveInProject(m_projectRoot, path, &inside);
    if (!inside) {
        completeCallAsync(call, QStringLiteral("путь вне проекта: %1").arg(path), 0, false);
        return;
    }
    if (line <= 0) {
        completeCallAsync(call, QStringLiteral("нужна строка с 1: у диагностики есть позиция"), 0,
                          false);
        return;
    }
    const QString relative = QDir(m_projectRoot).relativeFilePath(absolute);
    if (!m_lsp || !m_lsp->prepareDocument(absolute)) {
        completeCallAsync(
            call,
            QStringLiteral("%1: языкового сервера для файла нет — править вручную").arg(relative),
            0, false);
        return;
    }
    if (m_lsp->serverState(absolute) == QLatin1String("starting")) {
        completeCallAsync(call,
                          QStringLiteral("сервер ещё запускается: повтори вызов через пару секунд"),
                          0, false);
        return;
    }
    if (!m_lsp->supportsCodeActions(absolute)) {
        completeCallAsync(call, QStringLiteral("%1: сервер не умеет быстрые правки").arg(relative),
                          0, false);
        return;
    }

    // Диагностика этой строки: по ней сервер выбирает действия (без неё многие
    // отвечают пустым списком). Модель хранит строки панели, а сервер ждёт
    // LSP-диагностику — перевод в его форму живёт в модели, чтобы им
    // пользовалась и панель «Проблемы».
    const QVariantList diagnostics =
        m_diagnostics ? m_diagnostics->codeActionContext(absolute, line - 1) : QVariantList();

    m_actionCall = call;
    m_actionPath = absolute;
    m_actionLine = line - 1;
    m_actionCharacter = character - 1;
    m_actionIndex = index;
    m_actionApplied = false;
    m_actionSeq = ++m_toolSeq;
    m_actionTimer->start();
    m_lsp->requestCodeActions(absolute, m_actionLine, m_actionCharacter, diagnostics);
}

void ChatController::finishCodeActions(const QString &path, int line, int character,
                                       const QVariantList &actions)
{
    if (m_actionCall.isEmpty() || !m_busy || m_actionApplied || m_actionSeq != m_toolSeq)
        return;
    // Чужой ответ (этим сигналом может пользоваться и редактор) вызов не завершает.
    if (path != m_actionPath || line != m_actionLine || character != m_actionCharacter)
        return;

    const QString relative = QDir(m_projectRoot).relativeFilePath(path);
    if (m_actionIndex <= 0) {
        m_actionTimer->stop();
        const QJsonObject call = m_actionCall;
        m_actionCall = QJsonObject();
        const int elapsedMs = int(m_toolClock.elapsed());
        if (actions.isEmpty()) {
            completeCallAsync(call,
                              QStringLiteral("%1:%2 — сервер не предложил быстрых правок")
                                  .arg(relative)
                                  .arg(m_actionLine + 1),
                              elapsedMs, false);
            return;
        }
        QStringList lines;
        for (const QVariant &entry : actions) {
            const QVariantMap map = entry.toMap();
            QString text = QStringLiteral("%1. %2")
                               .arg(map.value(QStringLiteral("index")).toInt())
                               .arg(map.value(QStringLiteral("title")).toString());
            const QString kind = map.value(QStringLiteral("kind")).toString();
            if (!kind.isEmpty())
                text += QStringLiteral(" [%1]").arg(kind);
            const QString disabled = map.value(QStringLiteral("disabled")).toString();
            if (!disabled.isEmpty())
                text += QStringLiteral(" — недоступно: %1").arg(disabled);
            lines.append(text);
        }
        completeCallAsync(call,
                          QStringLiteral("%1:%2 — быстрые правки:\n%3\n"
                                         "повтори вызов с index, чтобы применить выбранное")
                              .arg(relative)
                              .arg(m_actionLine + 1)
                              .arg(lines.join(QLatin1Char('\n'))),
                          elapsedMs, true);
        return;
    }

    // Номер выбран — просим сами правки. m_actionApplied отличает ответ
    // применения от списка: сигналы разные, а проверка позиции у них общая.
    m_actionApplied = true;
    m_actionTimer->start();
    m_lsp->requestApplyCodeAction(m_actionPath, m_actionLine, m_actionCharacter, m_actionIndex);
}

void ChatController::finishCodeActionEdit(const QString &path, int line, int character,
                                          const QVariantMap &edit)
{
    if (m_actionCall.isEmpty() || !m_busy || !m_actionApplied || m_actionSeq != m_toolSeq)
        return;
    if (path != m_actionPath || line != m_actionLine || character != m_actionCharacter)
        return;

    m_actionTimer->stop();
    const QJsonObject call = m_actionCall;
    m_actionCall = QJsonObject();
    m_actionApplied = false;

    const QString relative = QDir(m_projectRoot).relativeFilePath(path);
    if (!edit.value(QStringLiteral("available")).toBool()) {
        QString message = edit.value(QStringLiteral("message")).toString();
        if (message.isEmpty())
            message = QStringLiteral("сервер не вернул правок");
        completeCallAsync(call, QStringLiteral("%1: %2").arg(relative, message),
                          int(m_toolClock.elapsed()), false);
        return;
    }

    const QVariantList files = edit.value(QStringLiteral("files")).toList();
    // Сервер выполнил команду сам (executeCommand вернул null): править файлы
    // нечего, но действие состоялось.
    if (files.isEmpty()) {
        QString message = edit.value(QStringLiteral("message")).toString();
        if (message.isEmpty())
            message = QStringLiteral("сервер выполнил действие сам");
        completeCallAsync(call, QStringLiteral("%1: %2").arg(relative, message),
                          int(m_toolClock.elapsed()), true);
        return;
    }

    // Правки пишутся тем же путём, что переименование: проверка диапазонов,
    // QSaveFile, отпечатки в журнал чтения — в пуле агента.
    FileTools::Context context{m_projectRoot, m_settings.access};
    context.readStamps = m_readStamps;

    auto *watcher = new QFutureWatcher<FileTools::Result>(this);
    connect(watcher, &QFutureWatcher<FileTools::Result>::finished, this, [this, watcher, call] {
        const FileTools::Result result = watcher->result();
        watcher->deleteLater();
        // Запись могла состояться и у отменённого вызова: журнал чтения
        // обновляем до проверки состояния.
        mergeReadStamps(result.stamps, !result.stamps.isEmpty());
        notifyLspFilesChanged(result.writtenPaths);
        const int elapsedMs = int(m_toolClock.elapsed());
        qInfo("[INFO] TOOL code_action ok=%d %dms", int(result.ok), elapsedMs);
        if (!m_busy)
            return;
        completeCallAsync(call, result.output, elapsedMs, result.ok);
    });
    watcher->setFuture(QtConcurrent::run(
        m_agentPool, [context, files]() { return FileTools::applyServerEdits(context, files); }));
}

// Сервер не ответил за kCodeActionTimeoutMs: вызов завершается без правки —
// иначе шаг агента висел бы на промолчавшем сервере.
void ChatController::timeoutCodeAction()
{
    if (m_actionCall.isEmpty())
        return;
    const QJsonObject call = m_actionCall;
    m_actionCall = QJsonObject();
    m_actionApplied = false;
    completeCallAsync(
        call,
        QStringLiteral("быстрые правки: сервер не ответил за %1 мс").arg(kCodeActionTimeoutMs),
        int(m_toolClock.elapsed()), false);
}

// Файловые инструменты считаются в пуле потоков, а не в UI-потоке: search_text
// обходит тысячи файлов, read_file читает мегабайты — синхронный вызов замирал
// бы на всё это время. Шаговый цикл продолжается из finished, как и у run_command.
void ChatController::startFileTool(const QJsonObject &call, const QString &name,
                                   const QJsonObject &arguments)
{
    // Снимок контекста: рабочий поток не имеет права читать поля контроллера.
    // Журнал чтения идёт копией: по нему edit_file/write_file отличают свежее
    // чтение от устаревшего (файл могла изменить команда run_command).
    FileTools::Context context{m_projectRoot, m_settings.access};
    context.readStamps = m_readStamps;
    const quint64 seq = ++m_toolSeq;

    // Автопроверка правки: сколько ошибок было в файле до записи. Снимаем
    // здесь, в UI-потоке и до пула: после записи сервер придёт с новым срезом,
    // а прежнего уже не спросишь. -1 — снимать было нечего.
    m_editBaseline = -1;
    if (m_diagnostics &&
        (name == QLatin1String("edit_file") || name == QLatin1String("write_file"))) {
        bool inside = false;
        const QString target = FileTools::resolveInProject(
            m_projectRoot, arguments.value(QStringLiteral("path")).toString().trimmed(), &inside);
        if (inside)
            m_editBaseline = m_diagnostics->errorCountFor(target);
    }

    auto *watcher = new QFutureWatcher<FileToolOutcome>(this);
    connect(watcher, &QFutureWatcher<FileToolOutcome>::finished, this, [this, watcher, seq, call] {
        const FileToolOutcome outcome = watcher->result();
        watcher->deleteLater();

        // Журнал чтения обновляем до проверки номера: запись на диск могла
        // состояться даже у вызова, чей результат уже не нужен, и следующая
        // правка обязана это знать.
        QHash<QString, QString> stamps = outcome.stamps;
        if (!outcome.stampPath.isEmpty())
            stamps.insert(outcome.stampPath, outcome.stamp);
        mergeReadStamps(stamps, !stamps.isEmpty());
        // Правка агента прошла мимо редактора: говорим серверу, а не ждём,
        // что он заметит файл сам (правка заголовка меняет диагностику .cpp).
        notifyLspFilesChanged(outcome.writtenPaths);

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
        // Снимок прежнего текста есть только у правок файла (FileHistory), и
        // путь у него тот же, что у журнала чтения: относительно корня.
        UndoInfo undo;
        if (outcome.ok && !outcome.snapshotId.isEmpty()) {
            undo.path = outcome.stampPath;
            undo.snapshot = outcome.snapshotId;
            undo.stamp = outcome.stamp;
        }
        // Успешная правка — повод выровнять тронутые строки сервером (если он
        // это умеет): после чужого форматтера дословный find в следующем
        // edit_file перестал бы совпадать. Вызов тогда завершается из
        // finishFormat, а не здесь.
        if ((toolName == QLatin1String("edit_file") || toolName == QLatin1String("write_file")) &&
            outcome.ok &&
            startFormatAfterEdit(call, outcome.output, outcome.stampPath, outcome.changeStartLine,
                                 outcome.changeEndLine, undo)) {
            return;
        }
        // Автопроверка правки: ошибки файла — в том же ответе, а не отдельным
        // `diagnostics` (TASKS.md). Тогда вызов завершится из
        // completePostEditCheck, и шаг продолжится оттуда же.
        if ((toolName == QLatin1String("edit_file") || toolName == QLatin1String("write_file")) &&
            outcome.ok &&
            startPostEditCheck(call, outcome.output, elapsedMs, outcome.ok, undo,
                               QDir(m_projectRoot).absoluteFilePath(outcome.stampPath))) {
            return;
        }
        completeCall(call, outcome.output, outcome.feed, elapsedMs, outcome.ok, undo);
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
                                  const ToolFeed &feed, int elapsedMs, bool ok,
                                  const UndoInfo &undo)
{
    const QString name =
        call.value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString();
    // Шум команды снимаем ДО потолка: иначе повторы съели бы бюджет, а полезное
    // в конец уже не влезло бы (см. ContextBudget::compactCommandOutput).
    const QString content = clipForModel(compactToolOutput(name, output));
    m_stepMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), call.value(QStringLiteral("id")).toString()},
        {QStringLiteral("content"), content},
    });
    noteToolOutput(name, content);
    appendToolCard(name.isEmpty() ? QStringLiteral("tool") : name, feed, elapsedMs, ok, undo);
}

// run_command: вывод бывает в сотни килобайт — карточка готовится в фоне,
// шаговый цикл продолжается из finished (порядок шага не меняется).
void ChatController::completeCallAsync(const QJsonObject &call, const QString &output,
                                       int elapsedMs, bool ok, const UndoInfo &undo)
{
    const QString name =
        call.value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString();
    const QString content = clipForModel(compactToolOutput(name, output));
    m_stepMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), call.value(QStringLiteral("id")).toString()},
        {QStringLiteral("content"), content},
    });
    noteToolOutput(name, content);

    const quint64 seq = ++m_toolSeq;
    auto *watcher = new QFutureWatcher<ToolFeed>(this);
    connect(watcher, &QFutureWatcher<ToolFeed>::finished, this,
            [this, watcher, seq, name, elapsedMs, ok, undo] {
                const ToolFeed feed = watcher->result();
                watcher->deleteLater();
                if (seq == m_toolSeq)
                    appendToolCard(name.isEmpty() ? QStringLiteral("tool") : name, feed, elapsedMs,
                                   ok, undo);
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
QString ChatController::commandRefusal(const QString &command, bool trusted) const
{
    const QString trimmed = command.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("пустая команда");
    // trusted — команда собрана инструментом (git_diff), а не моделью: запрет
    // «Спрашивать» существует потому, что run_command исполняет чужой текст,
    // а у git_diff текст свой и фиксированный. Иначе инструмент был бы
    // объявлен доступным в этом режиме и всегда отказывал. Режим подтверждения
    // сюда доходит уже разрешённым на конкретный вызов (см. runNextCall).
    if (!trusted && m_settings.access == QLatin1String("ask"))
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

void ChatController::startCommand(const QString &command, const QJsonObject &call, int timeoutMs,
                                  bool trusted)
{
    const QString refusal = commandRefusal(command, trusted);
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
    m_commandPid = 0;
    m_command->setWorkingDirectory(m_projectRoot);
    m_command->setProcessEnvironment(commandEnvironment());
    // stdout и stderr в один поток: модели важен порядок, а не канал.
    m_command->setProcessChannelMode(QProcess::MergedChannels);
#ifdef Q_OS_UNIX
    // Своя группа процессов: «стоп» и таймаут убивают и потомков — make → gcc
    // не должны доживать до конца сборки после того, как пользователь ушёл.
    m_command->setChildProcessModifier([] { ::setsid(); });
    // pid — он же pgid: setsid сделал ребёнка лидером группы, и kill(-pid)
    // гасит именно её (см. abortCommand).
    connect(m_command, &QProcess::started, this, [this] {
        if (m_command)
            m_commandPid = qint64(m_command->processId());
    });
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
    m_command->start(shellProgram(), shellArguments(command));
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
        m_commandPid = 0;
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
    // Команда могла создать, удалить или переименовать файлы (git checkout,
    // генераторы, сборка) — индекс search_text обязан это заметить.
    ProjectIndex::invalidate(m_projectRoot);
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
#ifdef Q_OS_UNIX
    // Группа целиком: setsid сделал sh её лидером, поэтому -pid — это и есть
    // make со всеми его gcc. Одиночный kill() гасил только sh, а потомки
    // продолжали сборку после «стоп».
    if (m_commandPid > 0)
        ::kill(-pid_t(m_commandPid), SIGKILL);
#endif
    m_commandPid = 0;
    process->kill();
    process->deleteLater();
}

// Сеть: web_fetch читает страницу по адресу, web_answer — короткий факт из
// DuckDuckGo Instant Answer. Проверки адреса, кодировки и разбор HTML живут в
// WebTools (тестируются без сети); здесь только транспорт: таймаут, потолок
// тела, редиректы по одному и возврат результата в шаг.
void ChatController::startWeb(const QJsonObject &call, const QString &name,
                              const QJsonObject &arguments)
{
    // Сеть — исходящий трафик: вопрос уходит наружу, страница приходит внутрь.
    // Как run_command, инструменты запрещены только при доступе «Спрашивать»;
    // отказ нужен и здесь, а не только в схеме: шаг мог начаться до смены
    // режима. Режим подтверждения доходит сюда уже разрешённым.
    if (m_settings.access == QLatin1String("ask")) {
        completeCallAsync(call,
                          QStringLiteral("сеть запрещена: доступ «Спрашивать». "
                                         "Предложи, что открыть, текстом."),
                          0, false);
        return;
    }

    // Бюджет сети на ход. Кончился — вызов закрывается ошибкой, а не «стоп»:
    // прочитанное уже у модели, и шаг должен дойти до ответа, а не замереть.
    if (m_webCalls >= m_webCallBudget) {
        completeCallAsync(call,
                          QStringLiteral("бюджет сети на ход исчерпан: %1 вызовов из %2. "
                                         "Дальше — отвечай по уже прочитанному или спроси "
                                         "человека, что открыть.")
                              .arg(m_webCalls)
                              .arg(m_webCallBudget),
                          0, false);
        return;
    }
    // Бюджет времени на ход: вызовов может остаться много, а секунд — нет.
    // Три медленных сайта по 19 с иначе держали бы шаг около минуты, и видно
    // это было бы только по выросшему счёту.
    if (m_webBudgetMs > 0 && m_webSpentMs >= m_webBudgetMs) {
        completeCallAsync(call,
                          QStringLiteral("бюджет времени сети на ход исчерпан: %1 с из %2. "
                                         "Дальше — отвечай по уже прочитанному или спроси "
                                         "человека, что открыть.")
                              .arg(m_webSpentMs / 1000)
                              .arg(m_webBudgetMs / 1000),
                          0, false);
        return;
    }
    ++m_webCalls;

    QUrl url;
    m_webQuery.clear();
    if (name == QLatin1String("web_answer")) {
        const QString query = arguments.value(QStringLiteral("query")).toString().trimmed();
        if (query.isEmpty()) {
            completeCallAsync(call, QStringLiteral("пустой query: нужен вопрос или термин"), 0,
                              false);
            return;
        }
        QUrlQuery params;
        params.addQueryItem(QStringLiteral("q"), query);
        params.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
        // no_html=1 — Instant Answer приходит текстом: разметку внутри JSON
        // разбирать незачем, а skip_disambig — без страниц неоднозначностей.
        params.addQueryItem(QStringLiteral("no_html"), QStringLiteral("1"));
        params.addQueryItem(QStringLiteral("skip_disambig"), QStringLiteral("1"));
        url = QUrl(QStringLiteral("https://api.duckduckgo.com/"));
        url.setQuery(params);
        m_webQuery = query;
        m_webAnswer = true;
    } else {
        const QString raw = arguments.value(QStringLiteral("url")).toString();
        // Адрес из checkUrl — уже кодированный (пробел в пути стал %20):
        // в сеть уходит ровно то, что проверили, а не «как разберётся QUrl».
        QString normalized;
        const QString refusal = WebTools::checkUrl(raw, &normalized);
        if (!refusal.isEmpty()) {
            completeCallAsync(call, refusal, 0, false);
            return;
        }
        url = QUrl(normalized);
        m_webAnswer = false;
    }

    m_webCall = call;
    m_webTimedOut = false;
    // Часы вызова идут весь вызов, включая редиректы: бюджет хода — про время
    // в сети, а не про число хопов.
    m_webClock.start();
    m_webBody.clear();
    m_webTruncated = false;
    m_webHop = 0;
    m_webStatus = 0;
    m_webContentType.clear();
    requestWeb(url, 0);
}

void ChatController::requestWeb(const QUrl &url, int hop)
{
    m_webUrl = url;
    m_webHop = hop;

    QNetworkRequest request{url};
    // Редиректы — вручную: NoLessSafeRedirectPolicy сходил бы по адресу, который
    // WebTools не проверял (публичная ссылка на localhost обошла бы запрет).
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,
                         QNetworkRequest::PreferNetwork);
    // Свой User-Agent обязателен: на пустой серверы отвечают 403, а этот ещё и
    // честно говорит, кто пришёл.
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("chui_iDE/1.0 (+agent web tools)"));
    request.setRawHeader("Accept", "text/html,application/json;q=0.9,text/plain;q=0.8,*/*;q=0.5");

    // Таймер создаётся один раз; взводится он ниже и живёт весь вызов, включая
    // редиректы.
    if (!m_webTimeout) {
        m_webTimeout = new QTimer(this);
        m_webTimeout->setSingleShot(true);
        connect(m_webTimeout, &QTimer::timeout, this, [this] {
            // Пустой вызов означает, что закрывать нечего: таймер остался от
            // прошлого раза. Проверка по m_webReply не годится — между
            // редиректами ответа в руках нет, а вызов идёт.
            if (m_webCall.isEmpty())
                return;
            qInfo("[INFO] WEB timeout %s", qUtf8Printable(m_webUrl.toString()));
            m_webTimedOut = true;
            abortWeb();
            finishWeb(QStringLiteral("таймаут %1 с: %2")
                          .arg(m_webTimerMs / 1000)
                          .arg(m_webUrl.toString()),
                      false);
        });
    }
    // Таймаут — на весь вызов, а не на каждый хоп: иначе пять редиректов
    // растянули бы шаг на пять раз по двадцать секунд. Остаток бюджета времени
    // хода режет его: вызов, начатый на последней секунде, не тянет свои 20 с.
    m_webTimerMs = m_webTimeoutMs;
    if (m_webBudgetMs > 0 && m_webTimerMs > 0) {
        const qint64 leftMs = m_webBudgetMs - m_webSpentMs;
        m_webTimerMs = int(qMin<qint64>(m_webTimerMs, qMax<qint64>(1, leftMs)));
    }
    if (m_webTimerMs > 0 && !m_webTimeout->isActive())
        m_webTimeout->start(m_webTimerMs);

    m_webReply = m_network->get(request);
    QNetworkReply *reply = m_webReply;
    // Тело копим порциями: страница в сотни мегабайт не должна оказаться в
    // памяти целиком, а 12 КБ модели от этого не меняются.
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
        if (reply != m_webReply)
            return;
        m_webBody += reply->readAll();
        if (m_webBody.size() <= WebTools::kFetchMaxBytes)
            return;
        m_webBody.truncate(WebTools::kFetchMaxBytes);
        m_webTruncated = true;
        // Дальше качать незачем: обрываем, а finished с OperationCanceledError
        // разберётся как наше усечение, а не как ошибка сети (см. handleWebReply).
        reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] { handleWebReply(reply); });
}

void ChatController::handleWebReply(QNetworkReply *reply)
{
    if (reply != m_webReply) {
        reply->deleteLater();
        return; // ответ устарел: вызов оборвали и, возможно, начали новый
    }
    m_webReply = nullptr;
    // Таймер здесь не останавливаем: если это редирект, бюджет вызова
    // продолжает идти (см. requestWeb). Закроет его finishWeb/abortWeb.

    // Хвост тела: последняя порция могла прийти вместе с finished.
    m_webBody += reply->readAll();
    if (m_webBody.size() > WebTools::kFetchMaxBytes) {
        m_webBody.truncate(WebTools::kFetchMaxBytes);
        m_webTruncated = true;
    }

    const QVariant redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute);
    if (!m_webTruncated && redirect.isValid() && !redirect.toUrl().isEmpty()) {
        const QUrl next = reply->url().resolved(redirect.toUrl());
        if (m_webHop >= WebTools::kFetchRedirects) {
            reply->deleteLater();
            finishWeb(QStringLiteral("слишком много редиректов (больше %1)")
                          .arg(WebTools::kFetchRedirects),
                      false);
            return;
        }
        // Проверяем и идём дальше по каноническому адресу (toEncoded):
        // QUrl отдаёт query раскодированным, и «%20» в адресе редиректа
        // становился пробелом — запрос ушёл бы по другому адресу, чем
        // проверили (checkUrl теперь сам возвращает кодированный).
        QString checked;
        const QString refusal = WebTools::checkUrl(QString::fromUtf8(next.toEncoded()), &checked);
        if (!refusal.isEmpty()) {
            reply->deleteLater();
            finishWeb(QStringLiteral("редирект на запрещённый адрес (%1): %2")
                          .arg(refusal, next.toString()),
                      false);
            return;
        }
        m_webBody.clear();
        reply->deleteLater();
        requestWeb(QUrl(checked), m_webHop + 1);
        return;
    }

    m_webStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    m_webContentType = reply->header(QNetworkRequest::ContentTypeHeader).toString();
    const QNetworkReply::NetworkError error = reply->error();
    // Текст ошибки читаем до deleteLater: после него объект живёт только до
    // возврата в цикл событий, и брать у него что-то — лотерея.
    const QString errorText = reply->errorString();
    reply->deleteLater();

    // Усечение тела обрывает запрос сами: это наш потолок, а не ошибка сети.
    if (error != QNetworkReply::NoError && !m_webTruncated) {
        QString text = errorText;
        if (m_webStatus > 0)
            text = QStringLiteral("HTTP %1 · %2").arg(m_webStatus).arg(text);
        finishWeb(text, false);
        return;
    }

    // Страница с 404 — это всё ещё честный текст: модели он полезнее, чем
    // «ошибка», но зелёной шапка быть не должна.
    const bool ok = m_webStatus == 0 ? error == QNetworkReply::NoError : m_webStatus < 400;
    if (m_webAnswer) {
        const QJsonObject root = QJsonDocument::fromJson(m_webBody).object();
        if (root.isEmpty()) {
            finishWeb(QStringLiteral("Instant Answer не разобрался: пришёл не JSON (http %1)")
                          .arg(m_webStatus),
                      false);
            return;
        }
        finishWeb(WebTools::formatAnswer(m_webQuery, root), ok);
        return;
    }

    const QString text = WebTools::pageText(m_webBody, m_webContentType);
    finishWeb(WebTools::formatPage(m_webUrl, m_webStatus, m_webContentType, m_webBody.size(),
                                   m_webTruncated, text),
              ok);
}

void ChatController::finishWeb(const QString &output, bool ok)
{
    if (m_webTimeout)
        m_webTimeout->stop();
    if (m_webReply) {
        QNetworkReply *reply = m_webReply;
        m_webReply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }

    // Время вызова уходит в бюджет хода: вызов закрывается и вовремя, и по
    // таймауту, и редиректом на запрещённый адрес — всё это секунды в сети.
    if (m_webClock.isValid()) {
        qint64 spent = m_webClock.elapsed();
        // Таймаут, равный остатку бюджета, — это выбор остатка до конца (он же
        // и был урезан): таймер срабатывает на миллисекунду раньше, а бюджет
        // должен закрыться, иначе следующий вызов всё равно пойдёт в сеть и
        // снова утрётся в тот же остаток.
        const qint64 leftMs = qint64(m_webBudgetMs) - m_webSpentMs;
        if (m_webTimedOut && leftMs > 0 && m_webTimerMs >= leftMs)
            spent = qMax(spent, leftMs);
        m_webSpentMs += spent;
        m_webClock.invalidate();
    }
    const QJsonObject call = m_webCall;
    m_webCall = QJsonObject();
    const int elapsedMs = int(m_toolClock.elapsed());
    qInfo("[INFO] WEB ok=%d %dms spent=%lldms/%dms %s", int(ok), elapsedMs,
          static_cast<long long>(m_webSpentMs), m_webBudgetMs, qUtf8Printable(m_webUrl.toString()));
    m_webBody.clear();
    completeCallAsync(call, output, elapsedMs, ok);
}

void ChatController::abortWeb()
{
    if (m_webTimeout)
        m_webTimeout->stop();
    if (!m_webReply)
        return;
    QNetworkReply *reply = m_webReply;
    m_webReply = nullptr;
    reply->disconnect(this);
    reply->abort();
    reply->deleteLater();
}

// Браузер агента: отдельный процесс Chrome и CDP по WebSocket. Правила здесь
// те же, что у сети, и по той же причине: страница уходит наружу, а сюда
// приходит чужой текст, который модель прочитает как свой контекст. Отличие
// одно — вызов запускает процесс, поэтому бюджет браузера отдельный (цена
// вызова другая: сотни мегабайт и секунды на страницу, а не один GET).
void ChatController::startBrowser(const QJsonObject &call, const QJsonObject &arguments)
{
    if (m_settings.access == QLatin1String("ask")) {
        completeCallAsync(call,
                          QStringLiteral("браузер запрещён: доступ «Спрашивать». "
                                         "Предложи, что открыть, текстом."),
                          0, false);
        return;
    }
    if (m_browserCalls >= m_browserCallBudget) {
        completeCallAsync(call,
                          QStringLiteral("бюджет браузера на ход исчерпан: %1 вызовов из %2. "
                                         "Дальше — отвечай по уже увиденному или спроси "
                                         "человека, что открыть.")
                              .arg(m_browserCalls)
                              .arg(m_browserCallBudget),
                          0, false);
        return;
    }
    if (m_browserBudgetMs > 0 && m_browserSpentMs >= m_browserBudgetMs) {
        completeCallAsync(call,
                          QStringLiteral("бюджет времени браузера на ход исчерпан: %1 с из %2. "
                                         "Дальше — отвечай по уже увиденному.")
                              .arg(m_browserSpentMs / 1000)
                              .arg(m_browserBudgetMs / 1000),
                          0, false);
        return;
    }
    ++m_browserCalls;

    const QString action = arguments.value(QStringLiteral("action")).toString().trimmed().toLower();
    const QString refusal = BrowserTools::checkAction(action);
    if (!refusal.isEmpty()) {
        completeCallAsync(call, refusal, 0, false);
        return;
    }
    // Аргументы проверяются до запуска: подъём Chrome — это секунды, и тратить
    // их на вызов без адреса или с номером элемента, которого никто не видел,
    // незачем. Проверка повторяется в сессии — там адрес уже уходит в браузер.
    if (action == QLatin1String("open")) {
        QString normalized;
        const QString urlRefusal = BrowserTools::checkPageUrl(
            arguments.value(QStringLiteral("url")).toString(), &normalized);
        if (!urlRefusal.isEmpty()) {
            completeCallAsync(call, urlRefusal, 0, false);
            return;
        }
    } else if (action == QLatin1String("click") || action == QLatin1String("type") ||
               action == QLatin1String("read")) {
        if (arguments.value(QStringLiteral("element")).toInt(-1) < 0) {
            completeCallAsync(call,
                              QStringLiteral("нужен element — номер из снимка "
                                             "(сначала action snapshot)"),
                              0, false);
            return;
        }
        if (action == QLatin1String("type") &&
            arguments.value(QStringLiteral("text")).toString().isEmpty()) {
            completeCallAsync(call, QStringLiteral("для type нужен text"), 0, false);
            return;
        }
    }

    if (!m_browser) {
        // Сессия одна на контроллер: вызовы шага идут строго по очереди, и
        // страница между ними должна остаться той же (open → click → снимок).
        m_browser = new BrowserSession(this);
        connect(m_browser, &BrowserSession::finished, this, &ChatController::finishBrowser);
        connect(m_browser, &BrowserSession::phase, this, [this](const QString &text) {
            // Стадия — в статусбар: запуск Chrome и переход занимают секунды,
            // и «ничего не происходит» на экране было бы ложью.
            if (m_busy)
                setStatus(text);
        });
    }
    m_browserCall = call;
    m_browserClock.start();
    qInfo("[INFO] BROWSER start %s",
          qUtf8Printable(BrowserTools::describeAction(action, arguments)));
    m_browser->run(action, arguments);
}

// Хвост вызова браузера. Пустой m_browserCall означает, что «стоп» или новый
// ход уже забрали вызов: его результат в ленту не пойдёт.
void ChatController::finishBrowser(const QString &output, bool ok)
{
    if (m_browserClock.isValid()) {
        m_browserSpentMs += m_browserClock.elapsed();
        m_browserClock.invalidate();
    }
    const QJsonObject call = m_browserCall;
    m_browserCall = QJsonObject();
    if (call.isEmpty())
        return;
    const int elapsedMs = int(m_toolClock.elapsed());
    qInfo("[INFO] BROWSER ok=%d %dms spent=%lldms/%dms", int(ok), elapsedMs,
          static_cast<long long>(m_browserSpentMs), m_browserBudgetMs);
    completeCallAsync(call, output, elapsedMs, ok);
}

void ChatController::abortBrowser()
{
    m_browserCall = QJsonObject();
    if (m_browserClock.isValid()) {
        m_browserSpentMs += m_browserClock.elapsed();
        m_browserClock.invalidate();
    }
    if (m_browser)
        m_browser->abort();
}

// Вызовы шага идут строго по очереди: следующий стартует из finished
// предыдущего, поэтому порядок карточек совпадает с порядком calls.
// Только чтение и только пул агента: read_file, read_files, search_text,
// list_dir. Остальные read-only инструменты ждут общего ресурса — языкового
// сервера (file_skeleton, diagnostics, find_references) или процесса (git_diff,
// run_command), и два таких вызова одновременно — это гонка за один ответ.
bool ChatController::parallelSafe(const QString &name)
{
    static const QSet<QString> safe{QStringLiteral("read_file"), QStringLiteral("read_files"),
                                    QStringLiteral("search_text"), QStringLiteral("list_dir")};
    return safe.contains(name);
}

int ChatController::parallelBatchEnd(int from) const
{
    int end = from;
    while (end < m_calls.size()) {
        const QJsonObject call = m_calls.at(end).toObject();
        const QString name = call.value(QStringLiteral("function"))
                                 .toObject()
                                 .value(QStringLiteral("name"))
                                 .toString();
        if (!parallelSafe(name))
            break;
        ++end;
    }
    return end;
}

void ChatController::startParallelCalls(int from, int to)
{
    // Поколение одно на всю пачку: «стоп» или новый ход отменяют её целиком,
    // а не по вызову (готовые результаты отбрасываются по номеру, как у одиночного).
    const quint64 seq = ++m_toolSeq;
    m_parallel.clear();
    QStringList names;
    for (int i = from; i < to; ++i) {
        BatchCall entry;
        entry.call = m_calls.at(i).toObject();
        m_parallel.append(entry);
        names.append(entry.call.value(QStringLiteral("function"))
                         .toObject()
                         .value(QStringLiteral("name"))
                         .toString());
    }
    // Номер в очереди сдвигается сразу: новые вызовы пачкой не досылаются, а
    // границу шага держит parallelBusy (см. threadJson).
    m_callIndex = to;
    setStatus(names.size() > 1
                  ? QStringLiteral("%1 +%2 · параллельно").arg(names.first()).arg(names.size() - 1)
                  : names.value(0));

    for (int slot = 0; slot < m_parallel.size(); ++slot) {
        const QJsonObject call = m_parallel.at(slot).call;
        const QJsonObject function = call.value(QStringLiteral("function")).toObject();
        const QString name = function.value(QStringLiteral("name")).toString();
        const QJsonObject arguments =
            QJsonDocument::fromJson(function.value(QStringLiteral("arguments")).toString().toUtf8())
                .object();
        // Снимок контекста, как у одиночного вызова: рабочий поток не читает
        // поля контроллера, а журнал чтения идёт копией.
        FileTools::Context context{m_projectRoot, m_settings.access};
        context.readStamps = m_readStamps;
        // Свои часы на вызов: у пачки общий старт, а в карточке должна быть
        // длительность именно этого вызова.
        QElapsedTimer callClock;
        callClock.start();

        auto *watcher = new QFutureWatcher<FileToolOutcome>(this);
        connect(watcher, &QFutureWatcher<FileToolOutcome>::finished, this,
                [this, watcher, seq, slot, call, callClock] {
                    const FileToolOutcome outcome = watcher->result();
                    watcher->deleteLater();
                    // Журнал чтения — до сверки поколения: прочитанное остаётся
                    // прочитанным и в отменённом ходе.
                    QHash<QString, QString> stamps = outcome.stamps;
                    if (!outcome.stampPath.isEmpty())
                        stamps.insert(outcome.stampPath, outcome.stamp);
                    mergeReadStamps(stamps, !stamps.isEmpty());
                    notifyLspFilesChanged(outcome.writtenPaths);
                    if (seq != m_toolSeq || slot >= m_parallel.size())
                        return;
                    const QString toolName = call.value(QStringLiteral("function"))
                                                 .toObject()
                                                 .value(QStringLiteral("name"))
                                                 .toString();
                    BatchCall &entry = m_parallel[slot];
                    entry.output = outcome.output;
                    entry.feed = outcome.feed;
                    entry.ok = outcome.ok;
                    entry.done = true;
                    entry.elapsedMs = int(callClock.elapsed());
                    qInfo("[INFO] TOOL %s ok=%d %dms parallel", qUtf8Printable(toolName),
                          int(outcome.ok), entry.elapsedMs);
                    for (const BatchCall &check : m_parallel) {
                        if (!check.done)
                            return;
                    }
                    commitParallelCalls();
                });
        watcher->setFuture(QtConcurrent::run(m_agentPool, runFileTool, context, name, arguments));
    }
}

void ChatController::commitParallelCalls()
{
    // Порядок вызовов, а не порядок готовности: ответы инструментов обязаны идти
    // в том же порядке, в каком объявлены tool_calls, иначе сервер отвергнет шаг.
    const QVector<BatchCall> batch = m_parallel;
    m_parallel.clear();
    for (const BatchCall &entry : batch) {
        const QString toolName = entry.call.value(QStringLiteral("function"))
                                     .toObject()
                                     .value(QStringLiteral("name"))
                                     .toString();
        if (!m_busy) {
            // «Стоп» пришёл, пока пачка считалась: карточки остаются, иначе в
            // ленте был бы вызов без вывода (так же поступает убитая run_command).
            ToolFeed stopped;
            stopped.text = QStringLiteral("```\n[остановлено]\n```");
            stopped.blocks = Markdown::blocks(stopped.text);
            appendToolCard(toolName.isEmpty() ? QStringLiteral("tool") : toolName, stopped,
                           entry.elapsedMs, false);
            continue;
        }
        completeCall(entry.call, entry.output, entry.feed, entry.elapsedMs, entry.ok);
    }
    if (m_busy)
        runNextCall();
    else
        setBusy(false);
}

void ChatController::runNextCall()
{
    if (!m_busy)
        return; // ход отменён: новый шаг начинать не для кого
    if (m_callIndex >= m_calls.size()) {
        postStep();
        return;
    }

    // Вызовы шага выполняются очередью: пока очередь не пуста, стадия —
    // «инструмент», даже если сам вызов уже считает чужой поток.
    setTurnPhase(QStringLiteral("tool"));

    // Подряд идущие read-only вызовы считаются одновременно (TASKS.md, P2.6):
    // два read_file ждать друг друга незачем. Правка после чтения остаётся в
    // очереди — она идёт после ответов чтения, как и раньше.
    const int batchEnd = parallelBatchEnd(m_callIndex);
    if (batchEnd - m_callIndex > 1) {
        startParallelCalls(m_callIndex, batchEnd);
        return;
    }

    const QJsonObject call = m_calls.at(m_callIndex++).toObject();
    const QJsonObject function = call.value(QStringLiteral("function")).toObject();
    const QString name = function.value(QStringLiteral("name")).toString();
    const QJsonObject arguments =
        QJsonDocument::fromJson(function.value(QStringLiteral("arguments")).toString().toUtf8())
            .object();

    // Третий режим доступа (TASKS.md, P2.6): вызов, который «Спрашивать»
    // запрещает целиком, здесь сначала спрашивает человека. Номер в очереди
    // уже сдвинут — после разрешения вызов идёт тем же путём, что и обычный
    // (см. finishApproval), и заново его не выбирает.
    if (m_settings.access == QLatin1String("confirm") && approvalRequired(name)) {
        startApproval(call, name, arguments);
        return;
    }
    dispatchCall(call, name, arguments);
}

// Выполнение вызова: вопрос, команда, сеть, языковой сервер или файловые
// инструменты. Вынесено из runNextCall ради разрешённого вызова — он должен
// идти ровно тем же путём, что и вызов при полном доступе.
void ChatController::dispatchCall(const QJsonObject &call, const QString &name,
                                  const QJsonObject &arguments)
{
    // Статус: имя вызова и цена запроса, который его попросил. Номер шага
    // сюда не входит: он есть в ленте (`ChatUsage::formatStep`), а строка
    // статусбара должна быть короткой (qml/StatusBar.qml).
    const QString cost =
        m_stepUsage.isEmpty() ? QString() : QStringLiteral(" · %1 ток.").arg(m_stepUsage.total());
    setStatus(name + cost);
    m_toolClock.start();

    if (name == QLatin1String("ask_user")) {
        // Не в пул потоков и не в команду: вопрос — это пауза шага, а вывод
        // инструмента появится только после ответа пользователя.
        startAskUser(call, arguments);
        return;
    }
    if (name == QLatin1String("git_diff")) {
        // Команда собирается здесь, а не берётся у модели: инструмент делает
        // ровно git diff, поэтому он доступен и в режиме «Спрашивать» (в
        // отличие от run_command — там исполняется чужой код).
        QStringList args{QStringLiteral("git"), QStringLiteral("--no-pager"),
                         QStringLiteral("diff"), QStringLiteral("--no-color")};
        if (arguments.value(QStringLiteral("staged")).toBool())
            args.append(QStringLiteral("--cached"));
        if (arguments.value(QStringLiteral("stat")).toBool())
            args.append(QStringLiteral("--stat"));

        const QString path = arguments.value(QStringLiteral("path")).toString().trimmed();
        if (!path.isEmpty()) {
            bool inside = false;
            const QString absolute = FileTools::resolveInProject(m_projectRoot, path, &inside);
            if (!inside) {
                completeCallAsync(call, QStringLiteral("путь вне проекта: %1").arg(path), 0, false);
                return;
            }
            QString relative = absolute;
            if (relative.startsWith(m_projectRoot + QLatin1Char('/')))
                relative = relative.mid(m_projectRoot.size() + 1);
            args.append(QStringLiteral("--"));
            args.append(shellQuote(relative));
        }
        startCommand(args.join(QLatin1Char(' ')), call, kCommandDefaultTimeoutMs,
                     /*trusted=*/true);
        return;
    }
    if (name == QLatin1String("run_command")) {
        // Модель просит таймаут в секундах; больше потолка инструмента не даём.
        const int seconds = arguments.value(QStringLiteral("timeout_sec")).toInt(0);
        const int timeoutMs = seconds > 0 ? qBound(1000, seconds * 1000, kCommandMaxTimeoutMs)
                                          : kCommandDefaultTimeoutMs;
        startCommand(arguments.value(QStringLiteral("command")).toString(), call, timeoutMs);
        return;
    }
    if (name == QLatin1String("diagnostics")) {
        // Срез модели считается здесь, в UI-потоке: ошибки уже пришли
        // push-ом, ждать сервер нечего.
        startDiagnostics(call, arguments);
        return;
    }
    if (name == QLatin1String("code_action")) {
        // Быстрые правки к диагностике: как у rename, два ответа сервера подряд.
        startCodeAction(call, arguments);
        return;
    }
    if (name == QLatin1String("rename_symbol")) {
        // Три шага с двумя ответами сервера — как у find_references, но вызов
        // живёт между двумя сигналами (см. startRename).
        startRename(call, arguments);
        return;
    }
    if (name == QLatin1String("find_references")) {
        // Ответ ждёт языковой сервер: ветка асинхронная, как у run_command,
        // но ждём сигнал LspManager, а не finished процесса.
        startReferences(call, arguments);
        return;
    }
    if (name == QLatin1String("find_symbol")) {
        // Где объявлен: запрос к индексу сервера, ответ — сигналом, как у
        // find_references. Позиции в аргументах нет — есть имя.
        startFindSymbol(call, arguments);
        return;
    }
    if (name == QLatin1String("call_hierarchy")) {
        // Обратный ход к find_references: не «кто это использует», а «кто это
        // зовёт» — два ответа сервера подряд, как у rename.
        startCallHierarchy(call, arguments);
        return;
    }
    if (name == QLatin1String("file_skeleton")) {
        // Карта файла — сначала у сервера (documentSymbol): его карта точная и с
        // detail, а своя (Skeleton) остаётся запасной — она угадывает границы.
        if (startSkeletonFromServer(call, arguments))
            return;
        startFileTool(call, name, arguments);
        return;
    }
    if (name == QLatin1String("web_fetch") || name == QLatin1String("web_answer")) {
        // Сеть — свой асинхронный путь: QNetworkReply вместо QProcess, но
        // шаговый цикл продолжается так же, из finished (см. finishWeb).
        startWeb(call, name, arguments);
        return;
    }
    if (name == QLatin1String("browser")) {
        // Браузер — третий асинхронный путь: процесс Chrome и CDP по сокету.
        // Шаговый цикл продолжается из finished сессии (см. finishBrowser).
        startBrowser(call, arguments);
        return;
    }
    // Файловые инструменты считает пул агента: обход проекта и чтение файлов
    // не должны занимать UI-поток.
    startFileTool(call, name, arguments);
}

void ChatController::postStep()
{
    // Ход отменён — слать нечего. Сюда же приходит продолжение после сводки
    // сжатия: пока она считалась, человек мог нажать «стоп».
    if (!m_busy)
        return;
    // Бюджет: ушли за порог — сначала сжатие, а запрос подождёт сводку
    // (applyCompaction позовёт postStep снова).
    if (compactBeforeStep())
        return;

    // Строка ответа открывается заранее: стриминг дописывает текст в неё по
    // ходу ответа, а не после (см. readStream). Если шаг вернёт только вызовы
    // инструментов, пустую заглушку уберёт removeEmptyAnswerRow.
    resetStream();
    if (m_answerRow < 0)
        beginAnswerRow();
    m_streamRow = m_answerRow;

    // Граница шага: очередь вызовов пуста, а рабочий диалог согласован — только
    // сейчас его можно писать в файл треда (см. threadJson). Запись отложена
    // таймером, так что на диск она попадает уже во время этого запроса.
    scheduleThreadSave();

    QNetworkRequest request{QUrl(m_settings.baseUrl + QStringLiteral("/chat/completions"))};
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!m_settings.apiKey.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + m_settings.apiKey.toUtf8());

    // Бюджет мог быть урезан окном модели — говорим об этом один раз за ход:
    // иначе «Высокая» на модели с окном в 4К молча отвечает бюджетом 256.
    noteClampedBudget();

    // Запрос ушёл — до ответа сервера ход именно «думает», сколько бы
    // инструментов ни было на предыдущих шагах.
    setTurnPhase(QStringLiteral("thinking"));

    // Часы шага: по ним считается длительность размышлений (см. handleReply).
    m_stepClock.start();
    QNetworkReply *reply = m_network->post(request, buildBody());
    m_reply = reply;
    // Дельты SSE приходят по readyRead: текст дописывается в ленту, пока сервер
    // ещё говорит. Разбор живёт здесь, а не в finished — иначе выигрыша в
    // ожидании нет вовсе.
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
        if (reply != m_reply)
            return;
        readStream(reply);
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        // Ответ устарел (новый вопрос или cancel) — молча уходим.
        if (reply != m_reply) {
            reply->deleteLater();
            return;
        }
        // Добираем хвост: последняя строка SSE может прийти без перевода строки.
        readStream(reply);
        if (m_streamMode == StreamMode::Sse && !m_streamBuf.isEmpty()) {
            const QByteArray tail = m_streamBuf.trimmed();
            m_streamBuf.clear();
            if (!tail.isEmpty())
                consumeStreamLine(tail);
        }
        m_reply = nullptr;
        handleStep(reply);
        reply->deleteLater();
    });
}

// Ответ в стриме: разбор строк «data: {…}» и дописывание текста в ленту.
// Формат определяется по первому байту тела: «{» — обычный JSON (прокси мог
// проигнорировать stream, да и подмена транспорта в тестах отвечает целым
// телом), «data:»/«:» — SSE. Пока байтов мало, решение откладывается: тело
// приходит кусками, и «da» в первом куске — ещё не признак SSE.
void ChatController::readStream(QNetworkReply *reply)
{
    if (m_streamMode == StreamMode::Plain) {
        m_streamBuf += reply->readAll();
        return;
    }

    QByteArray chunk = reply->readAll();
    if (chunk.isEmpty())
        return;
    m_streamBuf += chunk;
    if (m_streamMode == StreamMode::Unknown) {
        const QByteArray probe = m_streamBuf.trimmed();
        if (probe.isEmpty())
            return;
        const char first = probe.at(0);
        if (first == '{' || first == '[')
            m_streamMode = StreamMode::Plain;
        else if (first == 'd' || first == ':')
            m_streamMode = StreamMode::Sse;
        // Иначе ждём следующий кусок: решение по одному байту ошиблось бы.
        if (m_streamMode != StreamMode::Sse)
            return;
    }

    int from = 0;
    int nl = m_streamBuf.indexOf('\n', from);
    while (nl >= 0) {
        consumeStreamLine(m_streamBuf.mid(from, nl - from).trimmed());
        from = nl + 1;
        nl = m_streamBuf.indexOf('\n', from);
    }
    m_streamBuf.remove(0, from);
    flushStreamText();
}

// Одна строка SSE. Всё, кроме «data:», — служебное: пустые строки между
// чанками, keep-alive («: ping»), event:/id:. В дельте едет кусок content,
// кусок reasoning_content или кусок вызова инструмента; имя и аргументы
// вызова приходят по частям и склеиваются по index.
void ChatController::consumeStreamLine(const QByteArray &line)
{
    if (!line.startsWith("data:"))
        return;
    const QByteArray data = line.mid(5).trimmed();
    if (data.isEmpty())
        return;
    if (data == "[DONE]")
        return; // конец потока: всё нужное уже в накопленном
    const QJsonObject chunk = QJsonDocument::fromJson(data).object();
    if (chunk.isEmpty())
        return; // битый чанк: пропускаем, а не рвём поток из-за него
    m_streamSawData = true;

    // Ошибка посреди потока: HTTP уже 200, а сервер шлёт объект с error.
    if (chunk.contains(QStringLiteral("error")))
        m_streamError = chunk.value(QStringLiteral("error")).toObject();

    // usage — последним чанком с пустым choices (stream_options.include_usage).
    if (chunk.contains(QStringLiteral("usage")))
        m_streamUsage = chunk.value(QStringLiteral("usage")).toObject();

    const QJsonArray choices = chunk.value(QStringLiteral("choices")).toArray();
    if (choices.isEmpty())
        return;
    const QJsonObject choice = choices.first().toObject();
    const QString finish = choice.value(QStringLiteral("finish_reason")).toString();
    if (!finish.isEmpty())
        m_streamFinish = finish;

    const QJsonObject delta = choice.value(QStringLiteral("delta")).toObject();
    const QString thinking = delta.value(QStringLiteral("reasoning_content")).toString();
    if (!thinking.isEmpty())
        m_streamThinking += thinking;
    const QString content = delta.value(QStringLiteral("content")).toString();
    if (!content.isEmpty())
        m_streamText += content;

    const QJsonArray fragments = delta.value(QStringLiteral("tool_calls")).toArray();
    for (const QJsonValue &value : fragments) {
        const QJsonObject fragment = value.toObject();
        const int slot = qMax(0, fragment.value(QStringLiteral("index")).toInt(m_streamCalls.size()));
        while (m_streamCalls.size() <= slot)
            m_streamCalls.append(QJsonObject());
        QJsonObject call = m_streamCalls.at(slot).toObject();
        // id и type приходят первым куском; дальше — только куски arguments.
        if (call.value(QStringLiteral("id")).toString().isEmpty()) {
            const QString id = fragment.value(QStringLiteral("id")).toString();
            if (!id.isEmpty())
                call.insert(QStringLiteral("id"), id);
        }
        if (call.value(QStringLiteral("type")).toString().isEmpty())
            call.insert(QStringLiteral("type"), QStringLiteral("function"));
        const QJsonObject piece = fragment.value(QStringLiteral("function")).toObject();
        QJsonObject function = call.value(QStringLiteral("function")).toObject();
        const QString name = piece.value(QStringLiteral("name")).toString();
        if (!name.isEmpty())
            function.insert(QStringLiteral("name"), name);
        const QString arguments = piece.value(QStringLiteral("arguments")).toString();
        if (!arguments.isEmpty())
            function.insert(QStringLiteral("arguments"),
                            function.value(QStringLiteral("arguments")).toString() + arguments);
        call.insert(QStringLiteral("function"), function);
        m_streamCalls.replace(slot, call);
    }
}

// Текст в ленту — не чаще kStreamPaintMs: каждое дописывание пересобирает
// вёрстку строки, а дельт за ответ бывают сотни. Блоки markdown здесь не
// считаются вовсе: до конца ответа текст идёт как есть (делегат показывает
// сырой текст), а разбор один раз делает applyAnswer.
void ChatController::flushStreamText(bool force)
{
    if (m_streamRow < 0 || m_streamRow >= m_messages.size())
        return;
    if (!force && m_streamPaint.isValid() && m_streamPaint.elapsed() < kStreamPaintMs) {
        // Рано: текст допишется таймером, иначе последняя дельта потерялась бы
        // вовсе — поток мог закончиться сразу после неё.
        m_streamPaintTimer->start();
        return;
    }
    Message &message = m_messages[m_streamRow];
    if (message.text == m_streamText && message.thinking == m_streamThinking)
        return;
    if (!m_streamPaint.isValid())
        m_streamPaint.start();
    else
        m_streamPaint.restart();
    message.text = m_streamText;
    message.thinking = m_streamThinking;
    if (m_settings.density == QLatin1String("detailed") && !m_streamThinking.isEmpty())
        message.thinkingExpanded = true;
    const QModelIndex changed = index(m_streamRow);
    emit dataChanged(changed, changed, {TextRole, ThinkingRole, ThinkingExpandedRole});
}

// Собранный из дельт ответ — в том же виде, в каком он приходит без stream:
// handleStep и handleReply разбирают его, не зная о стриминге.
QJsonObject ChatController::streamRoot() const
{
    QJsonObject message{{QStringLiteral("role"), QStringLiteral("assistant")},
                        {QStringLiteral("content"), m_streamText}};
    if (!m_streamThinking.isEmpty())
        message.insert(QStringLiteral("reasoning_content"), m_streamThinking);
    if (!m_streamCalls.isEmpty())
        message.insert(QStringLiteral("tool_calls"), m_streamCalls);

    QJsonObject choice{{QStringLiteral("message"), message}};
    if (!m_streamFinish.isEmpty())
        choice.insert(QStringLiteral("finish_reason"), m_streamFinish);

    QJsonObject root{{QStringLiteral("choices"), QJsonArray{choice}}};
    if (!m_streamUsage.isEmpty())
        root.insert(QStringLiteral("usage"), m_streamUsage);
    if (!m_streamError.isEmpty())
        root.insert(QStringLiteral("error"), m_streamError);
    return root;
}

void ChatController::resetStream()
{
    m_streamMode = StreamMode::Unknown;
    m_streamBuf.clear();
    m_streamText.clear();
    m_streamThinking.clear();
    m_streamCalls = QJsonArray();
    m_streamUsage = QJsonObject();
    m_streamError = QJsonObject();
    m_streamFinish.clear();
    m_streamSawData = false;
    m_streamRow = -1;
    m_streamPaintTimer->stop();
}

// Повтор шага: 429/5xx и обрыв сети — это не «ответа нет», а «попробуем ещё».
// Текст ошибки уходит в ленту строкой «повтор N из M», пауза удваивается,
// «стоп» снимает и паузу, и сам повтор (см. cancel). 400/401/404 сюда не
// попадают: повтор не исправит ни формат запроса, ни ключ.
bool ChatController::scheduleRetry(const QString &reason, int status, int errorCode)
{
    const QNetworkReply::NetworkError error =
        static_cast<QNetworkReply::NetworkError>(errorCode);
    if (error == QNetworkReply::OperationCanceledError)
        return false; // это «стоп», а не сбой
    bool transient = status == 408 || status == 429 || status == 500 || status == 502
                     || status == 503 || status == 504;
    switch (error) {
    case QNetworkReply::TimeoutError:
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError:
    case QNetworkReply::ProxyTimeoutError:
    case QNetworkReply::RemoteHostClosedError:
    case QNetworkReply::ConnectionRefusedError:
        transient = true;
        break;
    default:
        break;
    }
    if (!transient || !m_busy || m_tryIndex >= kMaxTries)
        return false;

    ++m_tryIndex;
    const int delayMs = kRetryBaseMs << (m_tryIndex - 2);
    finishAnswerRow();
    appendMessage(QStringLiteral("notice"),
                  QStringLiteral("повтор %1 из %2 через %3 с: %4")
                      .arg(m_tryIndex)
                      .arg(kMaxTries)
                      .arg(QString::number(delayMs / 1000.0, 'g', 2), reason));
    setTurnPhase(QStringLiteral("thinking"));
    setStatus(QStringLiteral("повтор %1 из %2…").arg(m_tryIndex).arg(kMaxTries));
    m_retryTimer->start(delayMs);
    return true;
}

void ChatController::handleStep(QNetworkReply *reply)
{
    // Тело ответа: в стриме оно уже разобрано по дельтам, и root собирается из
    // них (см. streamRoot) — дальше путь один и тот же.
    const QByteArray payload = m_streamBuf + reply->readAll();
    const bool streamed = m_streamMode == StreamMode::Sse;
    const QJsonObject root =
        streamed ? streamRoot() : QJsonDocument::fromJson(payload).object();
    // Состояние стрима шага больше не нужно: дельты уже в root.
    resetStream();

    const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    const QJsonObject choice = choices.isEmpty() ? QJsonObject() : choices.first().toObject();
    const QJsonObject message =
        choice.value(QStringLiteral("message")).toObject();
    const QJsonArray calls = message.value(QStringLiteral("tool_calls")).toArray();
    // finish_reason: length — потолок ответа (см. ниже), прочие значения нам
    // ничего не меняют.
    const QString finish = choice.value(QStringLiteral("finish_reason")).toString();

    // Токены шага — из usage ответа. Ошибок сети это не касается: там usage нет.
    const ChatUsage::Usage stepUsage = addUsage(root);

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
        // Сервер не знает stream_options — это не сбой, а другая база: снимаем
        // поле и повторяем сразу, без паузы и без строки «повтор» (иначе
        // человек видел бы две ошибки на ровном месте).
        if (!m_usageOptOut && (status == 400 || status == 422)
            && (detail.contains(QLatin1String("stream_options"))
                || detail.contains(QLatin1String("include_usage")))) {
            m_usageOptOut = true;
            finishAnswerRow();
            appendMessage(QStringLiteral("notice"),
                          QStringLiteral("сервер не знает stream_options: счётчик токенов "
                                         "в этом ходе отключён"));
            setTurnPhase(QStringLiteral("thinking"));
            m_retryTimer->start(0);
            return;
        }
        // 429/5xx и обрыв сети — повод попробовать ещё (см. scheduleRetry).
        if (scheduleRetry(text, status, reply->error()))
            return;
        // «думает…» гасим: иначе на весь ход остаётся пустой пузырь со спиннером.
        finishAnswerRow();
        appendMessage(QStringLiteral("error"), text);
        // Ошибка — не ответ и не работа: стадия возвращается в покой, иначе
        // селектор показывал бы завершённый ход, которого не было.
        setTurnPhase(QStringLiteral("idle"));
        // Ход оборван сбоем, а не ответом: рабочий диалог шага остаётся
        // основанием для «продолжить» — без него сделанное пришлось бы
        // повторять целиком (TASKS.md, P2.6).
        offerResume();
        setBusy(false);
        return;
    }

    // Ошибка внутри потока: сервер ответил 200 и прислал объект с error.
    // Без этой ветки человек увидел бы пустой ответ вместо причины.
    const QString streamError =
        root.value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString();
    if (streamed && !streamError.isEmpty() && calls.isEmpty()
        && message.value(QStringLiteral("content")).toString().trimmed().isEmpty()) {
        finishAnswerRow();
        appendMessage(QStringLiteral("error"), streamError);
        setTurnPhase(QStringLiteral("idle"));
        // Оборванный ход — тоже повод продолжить с того же шага (см. выше).
        offerResume();
        setBusy(false);
        return;
    }

    // Текстовый ответ или пустой stub — здесь же, обработчик один.
    if (calls.isEmpty()) {
        // Финальный текст — стадия «ответ»: busy гаснет сразу после разбора,
        // поэтому композер ловит её отдельным коротким показом (см. ChatPanel).
        setTurnPhase(QStringLiteral("answer"));
        if (m_answerRow < 0)
            beginAnswerRow();
        const int row = m_answerRow;
        handleReply(root, reply, row);
        // Потолок ответа режет текст посередине (живой deepseek-v4-pro
        // обрывался на 2000 токенах): говорим об этом и предлагаем «продолжить».
        if (finish == QLatin1String("length") && row >= 0 && row < m_messages.size()) {
            m_messages[row].truncated = true;
            const QModelIndex changed = index(row);
            emit dataChanged(changed, changed, {TruncatedRole});
            appendMessage(QStringLiteral("notice"),
                          QStringLiteral("ответ оборван по потолку ответа (finish_reason=length): "
                                         "«продолжить» дошлёт его без повтора вопроса, либо "
                                         "поднимите «Предел ответа» в настройках AI."));
        }
        // Строка закрыта: следующий ход откроет свою (см. beginAnswerRow).
        m_answerRow = -1;
        // Ход дошёл до ответа — продолжать в нём нечего.
        m_turnOpen = false;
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

    // Цена шага — отдельной строкой ленты над карточками его вызовов: в
    // длинном агентском ходе видно, сколько стоил каждый запрос, а не только
    // весь ход. Место — здесь, пока не побежали инструменты: тогда строка
    // будет выше своих карточек.
    const QString stepLine = ChatUsage::formatStep(m_step, stepUsage);
    if (!stepLine.isEmpty())
        appendMessage(QStringLiteral("usage"), stepLine);

    // Вызовы шага идут строго по очереди: run_command асинхронный, поэтому
    // следующий инструмент стартует уже из его finished (см. runNextCall).
    m_calls = calls;
    m_callIndex = 0;
    runNextCall();
}