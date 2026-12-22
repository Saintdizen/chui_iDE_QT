#pragma once

// Внутренние помощники ChatController: потолки и свободные функции, общие для
// тех частей, на которые распилен ChatController.cpp (см. TASKS.md, P5).
// Наружу заголовок не выходит: его видят только сами части контроллера.
// Функции — inline: файл включается в каждый TU, а объектов с внешней связью
// здесь нет, чтобы не заводить ещё и отдельный .cpp с определениями.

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
#include <QCryptographicHash>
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

namespace chui::ai::chatdetail {
// Как часто опись кэша оценки перепроверяет правила проекта (AGENTS.md):
// ProjectRules::text держит текст в кэше, но файл на диске (stat) проверяет на
// каждый зов, а опись сверяется из вёрстки QML на каждый пересчёт. Запрос всё
// равно собирается заново и правила берёт свежие — здесь опаздывает только
// цифра оценки, а секунда после правки правил ничего не ломает.
constexpr int kRulesRecheckMs = 1000;
// Больше контекста модели всё равно не влезет в окно, а запрос станет дорогим.
constexpr int kContextLimit = 20000;
// Предел блока контекста хода (активный файл, вложения, упоминания) в
// символах — он же и по окну модели: 20 КБ текста — это ≈5–7 тыс. токенов
// (≈4 знака на токен у латиницы), и на модели с окном в 8К один вопрос с
// активным файлом не влезал в окно целиком — сжатие получало запрос больше
// самого окна. Четверть окна на контекст: на большом окне (от kContextLimit)
// предел остаётся прежним, на маленьком — режется по окну.
constexpr int kContextMinLimit = 4000;
inline int contextBlockLimit(int window)
{
    if (window <= 0)
        return kContextLimit;
    return qBound(kContextMinLimit, window, kContextLimit);
}
// С какого шага хода (m_step, с нуля) контекст хода едет без текстов: полный
// активный файл и вложения уже были в первом запросе, а 5–7К токенов на
// каждом следующем шаге — это и деньги, и место в окне. В запросе остаются
// путь, выделение и имена; нужен текст — read_file. Запросы 0 и 1 идут
// целиком: на первом модель файл читает, на втором — чаще всего уже правит,
// да и префикс не рвётся, пока ход короткий.
constexpr int kContextCompactFromStep = 2;
// Потолок заголовка разговора: список разговоров — одна строка на разговор,
// поэтому и первый вопрос, и имя, вписанное руками, обрезаются одинаково.
constexpr int kThreadTitleLimit = 48;

inline QString cappedThreadTitle(const QString &title)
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
inline QVariantList storedAttachments(const QVariantList &attachments)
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
inline QString effortResetNote()
{
    return QStringLiteral("уровень размышлений сброшен: выбранная модель не думает — "
                          "включите думающую: «reason»/«think» в имени или поддержка "
                          "reasoning у провайдера.");
}
// Ключ уходит в заголовке Authorization, и вопрос — телом запроса. По открытому
// http к другой машине и то, и другое видно любому в сети, поэтому такой адрес
// не сохраняется вовсе: AiSettings::normalizeBaseUrl вернёт пустую строку.
// Локальный сервер (ollama, llama.cpp на localhost/127.0.0.1/::1) — обычное
// дело и проходит. Строка — объяснение человеку, почему адрес не принят.
inline QString baseRefusedNote(const QString &raw)
{
    const QString trimmed = raw.trimmed();
    const QUrl url(trimmed);
    const QString host = url.host();
    return QStringLiteral("адрес %1 не сохранён: ключ и вопросы идут только по https, "
                          "http — только для localhost")
        .arg(host.isEmpty() ? trimmed : host);
}

// Окно истории — по сообщениям, которые реально уходят модели (см.
// composeMessages): служебные строки ленты и карточки инструментов в счёт
// не идут, иначе ход с десятком карточек съедал окно и предыдущий вопрос
// уже не ехал в запрос.
//
// Размер окна — доля окна модели (historyBudgetTokens), а не число сообщений:
// двадцать реплик — это и 500 токенов, и 15 тысяч, а платятся они на каждом
// вопросе. 10% окна (в границах) оставляют место под правила, контекст хода и
// сам ответ; контекст модели неизвестен — берём верхнюю границу, лучше
// недовложить историю, чем удивить сервер ошибкой окна.
//
// Внутри окна: последние kHistoryKeepRecent сообщений (две пары
// «вопрос-ответ») остаются как есть, у более старых ответ ассистента
// обрезается до kHistoryAnswerLimit: подробности всегда можно спросить
// заново, а платить за них на каждом ходу — нет.
constexpr int kHistoryBudgetPercent = 10;
constexpr int kHistoryBudgetMin = 1200;
constexpr int kHistoryBudgetMax = 9000;
constexpr int kHistoryKeepRecent = 4;
constexpr int kHistoryAnswerLimit = 1500;
inline int historyBudgetTokens(int window)
{
    if (window <= 0)
        return kHistoryBudgetMax;
    return qBound(kHistoryBudgetMin, window * kHistoryBudgetPercent / 100, kHistoryBudgetMax);
}

// Строка ленты, которая уезжает модели: только реплики user/assistant, не
// пустые и не преамбулы шага. Отбор один на сборку запроса и на окно истории:
// служебные строки ленты (usage, notice, карточки) в счёт не идут.
inline bool modelVisibleRow(const ChatMessage &message)
{
    if (message.kind != QLatin1String("user") && message.kind != QLatin1String("assistant"))
        return false;
    return !message.text.isEmpty() && !message.preamble;
}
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
inline QString readContextFile(const QString &path)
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
inline bool findLineHit(const QString &text, const QString &needle, LineHit *hit)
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
inline QString hitHtml(const LineHit &hit)
{
    return hit.line.left(hit.from).toHtmlEscaped() + QStringLiteral("<b>") +
           hit.line.mid(hit.from, hit.to - hit.from).toHtmlEscaped() + QStringLiteral("</b>") +
           hit.line.mid(hit.to).toHtmlEscaped();
}

// Один и тот же файл? Имя активного документа композер присылает без каталога
// (`ChatPanel::contextFile`), а выделение — полным путём того же документа.
// Поэтому сверяем и полный путь (имя с каталогом), и базовое имя: без этого
// «файл уже едет выделением» не отличить от «это другой файл».
inline bool sameContextFile(const QString &name, const QString &path, const QString &root)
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
inline const QStringList &composerCommands()
{
    static const QStringList keys = {QStringLiteral("/explain"), QStringLiteral("/fix"),
                                     QStringLiteral("/tests"),   QStringLiteral("/review"),
                                     QStringLiteral("/plan"),    QStringLiteral("/rewrite")};
    return keys;
}

inline QString normalizeCommand(const QString &command)
{
    const QString key = command.trimmed().toLower();
    return composerCommands().contains(key) ? key : QString();
}

inline QString commandInstruction(const QString &command)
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
// cap — потолок входа из активного профиля (TASKS.md, P6): 0 — не объявлен.
// Объявленный профилем потолок главнее и сервера, и таблицы: человек сказал,
// что эта модель больше не примет, а сервер в /models мог назвать окно
// с запасом (или наоборот — старое, пока прокси не обновили).
inline int resolveContextWindow(const QString &model, const QHash<QString, int> &server,
                                int cap = 0)
{
    int resolved = ContextBudget::windowForModel(model);
    if (!qEnvironmentVariableIsEmpty("CHUI_AI_CONTEXT_TOKENS"))
        resolved = qEnvironmentVariableIntValue("CHUI_AI_CONTEXT_TOKENS");
    else if (server.value(model.trimmed()) > 0)
        resolved = server.value(model.trimmed());
    resolved = qMax(ContextBudget::kMinWindow, resolved);
    if (cap > 0)
        resolved = qMax(ContextBudget::kMinWindow, qMin(resolved, cap));
    return resolved;
}

// Вывод инструмента перед отправкой модели: у команд снимаем шум (прогресс,
// ANSI, повторы) — см. ContextBudget::compactCommandOutput. Файловые
// инструменты не трогаем: в прочитанном файле повтор строки — это содержание,
// а не спам, и выкидывать его нельзя.
//
// test_command — тот же вывод сборки и тестов (ANSI от ctest, прогресс
// ninja/make, повторы одинаковых строк «ok» по десяткам тестов): шум там
// точно такой же, как у run_command, и снимать его незачем только потому, что
// запускает не модель, а кнопка.
inline QString compactToolOutput(const QString &name, const QString &output)
{
    if (name == QLatin1String("run_command") || name == QLatin1String("git_diff") ||
        name == QLatin1String("test_command"))
        return ContextBudget::compactCommandOutput(output);
    return output;
}

// Сколько вывода инструмента уходит модели, а сколько показываем в карточке.
constexpr int kToolClipLimit = 12000;
// Старые выводы инструментов в рабочем диалоге хода (см.
// ChatController::shrinkStepMessages): каждый следующий шаг пересылает их
// целиком, а модель уже с ними поработала. Свежие kStepKeepGroups групп
// не трогаем — по ним она ещё думает; у старых остаются шапка и хвост
// (в шапке read_file — путь, диапазон и sha1: без них правка просила бы
// перечитать, в хвосте — подсказка «продолжай с…»). Символы, не байты:
// точность здесь ни к чему, пометка и так даёт запас.
constexpr int kStepKeepGroups = 2;
// Пачка ужимания: старые группы ужимаются не на каждом шаге, а когда таких
// набралось столько. Проход переписывает середину префикса, и кэш промпта у
// сервера после него промахивается целиком; пачкой — один промах на
// kStepShrinkBatch шагов, а между ними префикс не меняется и кэш попадает.
constexpr int kStepShrinkBatch = 4;
constexpr int kStepHeadKeep = 600;
constexpr int kStepTailKeep = 200;
// Пометка урезанного шага: по ней уже ужатое не ужимается второй раз —
// postStep зовёт ужимание на каждом шаге, а не один раз.
inline QString stepShrunkMark()
{
    return QStringLiteral("вывод шага сокращён");
}
// Аргументы вызова в ужатой группе. write_file.content и edit_file.body с
// полным текстом файла едут в рабочем диалоге до конца хода и дублируют вывод
// («файл записан»), хотя модель уже сделала работу. В старой группе аргументы
// длиннее этого порога заменяются сводкой {path, bytes, sha1}: по ней видно,
// что вызов был и с каким текстом, а сам текст всегда можно получить
// повторным вызовом (read_file вернёт его с диска).
constexpr int kStepArgsKeep = 512;
inline QString shrunkCallArguments(const QString &arguments)
{
    const QJsonObject args = QJsonDocument::fromJson(arguments.toUtf8()).object();
    QJsonObject summary;
    const QString path = args.value(QStringLiteral("path")).toString();
    if (!path.isEmpty())
        summary.insert(QStringLiteral("path"), path);
    summary.insert(QStringLiteral("bytes"), FileTools::utf8Bytes(arguments));
    summary.insert(
        QStringLiteral("sha1"),
        QString::fromLatin1(QCryptographicHash::hash(arguments.toUtf8(), QCryptographicHash::Sha1)
                                .toHex()
                                .left(12)));
    summary.insert(QStringLiteral("shrunk"), true);
    summary.insert(QStringLiteral("note"), QStringLiteral("аргументы сокращены: полный текст "
                                                          "— повтори вызов"));
    return QString::fromUtf8(QJsonDocument(summary).toJson(QJsonDocument::Compact));
}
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
inline QString clipForModel(const QString &text, int limit = kToolClipLimit)
{
    return FileTools::clipToBytes(text, limit);
}
// Потолок вывода на маленьком окне: kToolClipLimit — константа, а на модели
// с окном в 8К один read_file в 12 КБ занимает треть окна и сразу тянет
// сжатие всего остального. Поэтому предел — доля остатка окна (room/
// kToolClipRoomDiv) в границах [kToolClipMinLimit, kToolClipLimit]: на
// большом окне не меняется ничего, на маленьком шаг перестаёт стоить как
// целый контекст. window <= 0 (окно неизвестно) — прежний потолок.
constexpr int kToolClipMinLimit = 4000;
constexpr int kToolClipRoomDiv = 4;
inline int toolClipLimitFor(int window, int used)
{
    if (window <= 0)
        return kToolClipLimit;
    const int room = qMax(0, window - qMax(0, used));
    return qBound(kToolClipMinLimit, room / kToolClipRoomDiv, kToolClipLimit);
}
// Общий бюджет вывода на пачку вызовов одного шага. read_file, read_files,
// search_text, list_dir идут параллельно, и каждый резался своим потолком:
// четыре чтения — до 48 КБ (≈12K токенов) в одном шаге. Делим один потолок
// между вызовами пачки; меньше kBatchClipMin не даём — ответ инструмента
// короче трёх килобайт уже бесполезен, а пачек из восьми вызовов не бывает
// (больше kBatchClipMax вызовов в пачке не запускаем).
constexpr int kBatchClipMin = 3000;
constexpr int kBatchClipMax = 4;
inline int batchClipLimit(int limit, int calls)
{
    const int inBatch = qBound(1, calls, kBatchClipMax);
    if (inBatch <= 1)
        return limit;
    return qMax(kBatchClipMin, limit / inBatch);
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
// цели. Кнопки — те же слова, что читает approvalDecision: только этот вызов,
// в этой сессии, всегда (свой ответ «разрешаю» годится для первого).
inline const QString kApprovalAllow = QStringLiteral("Разрешить");
inline const QString kApprovalSession = QStringLiteral("В этой сессии");
inline const QString kApprovalAlways = QStringLiteral("Всегда");
inline const QString kApprovalDeny = QStringLiteral("Отклонить");
// Сколько символов цели видно в шапке карточки: полная команда или адрес
// бывают в абзац, а модели её аргументы и так известны.
constexpr int kApprovalTargetLimit = 160;
// Что уходит модели, если ответа нет (пустой ответ и таймаут). QStringLiteral,
// а не const char*: в строке кириллица, и Latin-1 из UTF-8 её бы испортил.
inline const QString kNoAnswerText =
    QStringLiteral("пользователь оставил вопрос без ответа — "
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
inline QString shellProgram()
{
#ifdef Q_OS_WIN
    return QStringLiteral("cmd.exe");
#else
    return QStringLiteral("/bin/sh");
#endif
}

inline QStringList shellArguments(const QString &command)
{
#ifdef Q_OS_WIN
    return {QStringLiteral("/c"), command};
#else
    return {QStringLiteral("-c"), command};
#endif
}

// Путь в shell-команде: одинарные кавычки, внутренняя кавычка — через '\''.
// Именно поэтому git_diff собирает команду сам, а не ждёт строку от модели.
inline QString shellQuote(const QString &text)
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
inline QString statusHint(int status)
{
    switch (status) {
    case 400: return QStringLiteral("400 — неверный формат запроса");
    case 401: return QStringLiteral("401 — ключ не принят");
    case 402: return QStringLiteral("402 — кончился баланс");
    // 403 у шлюзов и организаций — не про ключ, а про права: ключ верный,
    // но политика организации или тип API запрещают этот вызов.
    case 403: return QStringLiteral("403 — доступ запрещён (права ключа или политика организации)");
    // 404 чаще всего не «сервер пропал», а не тот путь: 
    // base URL без /v1 или тип API, у которого другой адрес чата.
    case 404: return QStringLiteral("404 — адрес не найден (проверьте URL и тип API)");
    case 422: return QStringLiteral("422 — неверные параметры");
    case 429: return QStringLiteral("429 — лимит запросов");
    case 500: return QStringLiteral("500 — сбой сервиса");
    case 503: return QStringLiteral("503 — сервис перегружен");
    default: return QStringLiteral("ошибка запроса");
    }
    }

    // Причина отказа словами самого сервера: {"error":{"message":"..."}} у
    // OpenAI и совместимых, {"error":"..."} у части шлюзов, {"message"} и
    // {"detail"} у остальных. Без неё «400 — неверный формат запроса» говорит
    // человеку куда меньше, чем «model_not_found: no such model» из ответа.
    // Строка одна, без переводов строк и не длиннее 200 знаков: заметка в
    // настройках — не место для простыни трассировки.
    inline QString serverErrorText(const QByteArray &payload)
    {
    const QJsonObject root = QJsonDocument::fromJson(payload).object();
    QString text;
    const QJsonValue error = root.value(QStringLiteral("error"));
    if (error.isObject()) {
        const QJsonObject object = error.toObject();
        text = object.value(QStringLiteral("message")).toString();
        if (text.isEmpty())
            text = object.value(QStringLiteral("code")).toString();
        if (text.isEmpty())
            text = object.value(QStringLiteral("type")).toString();
    } else if (error.isString()) {
        text = error.toString();
    }
    if (text.isEmpty())
        text = root.value(QStringLiteral("message")).toString();
    if (text.isEmpty())
        text = root.value(QStringLiteral("detail")).toString();
    text = text.simplified();
    if (text.size() > 200)
        text = text.left(199) + QChar(0x2026);
    return text;
    }

// Окружение дочернего процесса — без секретов IDE. Это гигиена, а не граница
// безопасности: файловая система и сеть всё равно доступны команде целиком,
// поэтому ключи, токены и сессии вычищаем заранее, а не надеемся на фильтры строк.
inline QProcessEnvironment commandEnvironment()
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
    // Какой диапазон строк отдал read_file: по нему контроллер дописывает
    // журнал прочитанных диапазонов (m_readCovers). -1 — файла не читали.
    int readFirst = -1;
    int readLast = -1;
};

inline FileToolOutcome runFileTool(const FileTools::Context &context, const QString &name,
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
                           result.snapshotId,
                           result.readFirst,
                           result.readLast};
}

// Секунды в «м:сс» — одна склейка на карточку и на статус: две разные
// разъехались бы на округлении.
inline QString clockText(int seconds)
{
    return QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
}

} // namespace chui::ai::chatdetail
