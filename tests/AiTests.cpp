// Всё, что решает до или после запроса к модели: разбор usage и строки
// индикатора, остаток на счёте, возможности моделей, бюджет контекста,
// схема инструментов, сетевые инструменты и их транспорт (подменённый).

#include "TestCommon.h"
#include "TestSupport.h"
#include "LspFixtures.h"

using namespace test_support;

// usage в ответах разных серверов: OpenAI и DeepSeek, прокси с input_tokens,
// Ollama со счётчиками в корне. Разбор должен быть терпимым, а «нет данных»
// оставаться «нет данных», а не нулём стоимости.
class TestUsage : public QObject
{
    Q_OBJECT

private slots:
    void openAiUsage();
    void deepSeekCache();
    void liveDeepSeekShape();
    void detailsFromOpenAi();
    void alternativeNames();
    void totalOnly();
    void emptyStaysEmpty();
    void turnAddsUpBySteps();
    void estimateRoughly();
    void turnFormat();
    void stepFormat();
};

void TestUsage::openAiUsage()
{
    const QJsonObject usage = QJsonDocument::fromJson(R"({
        "prompt_tokens": 1200, "completion_tokens": 300, "total_tokens": 1500
    })")
                                  .object();
    const ChatUsage::Usage parsed = ChatUsage::parse(usage);
    QCOMPARE(parsed.prompt, 1200);
    QCOMPARE(parsed.completion, 300);
    QCOMPARE(parsed.cached, 0);
    QCOMPARE(parsed.reasoning, 0);
    QCOMPARE(parsed.total(), 1500);
}

// DeepSeek кладёт кэш промпта плоскими счётчиками, а не внутри details.
void TestUsage::deepSeekCache()
{
    const QJsonObject usage = QJsonDocument::fromJson(R"({
        "prompt_tokens": 4000,
        "prompt_cache_hit_tokens": 3500,
        "prompt_cache_miss_tokens": 500,
        "completion_tokens": 210
    })")
                                  .object();
    const ChatUsage::Usage parsed = ChatUsage::parse(usage);
    QCOMPARE(parsed.cached, 3500);
    // Кэш — часть prompt, а не добавка к нему: в сумму хода он не идёт.
    QCOMPARE(parsed.total(), 4210);
}

// Точная форма usage с живого ответа DeepSeek (снято с deepseek-flash):
// кэш приходит дважды — вложенно и плоским счётчиком, размышления — в
// details, рядом лежит prompt_cache_miss_tokens. Одно и то же число в двух
// местах не должно складываться, а total() обязан совпасть с total_tokens
// сервера — иначе индикатор хода разъедется с его счётом.
void TestUsage::liveDeepSeekShape()
{
    const QJsonObject usage = QJsonDocument::fromJson(R"({
        "prompt_tokens": 1171, "completion_tokens": 107, "total_tokens": 1278,
        "prompt_tokens_details": { "cached_tokens": 1152 },
        "completion_tokens_details": { "reasoning_tokens": 105 },
        "prompt_cache_hit_tokens": 1152, "prompt_cache_miss_tokens": 19
    })")
                                  .object();
    const ChatUsage::Usage parsed = ChatUsage::parse(usage);
    QCOMPARE(parsed.prompt, 1171);
    QCOMPARE(parsed.completion, 107);
    QCOMPARE(parsed.cached, 1152);
    QCOMPARE(parsed.reasoning, 105);
    QCOMPARE(parsed.reported, 1278);
    QCOMPARE(parsed.total(), 1278);
    // miss сервер присылает отдельно, но он выводится: prompt − кэш.
    QCOMPARE(parsed.prompt - parsed.cached, 19);

    // Промах по кэшу: cached_tokens 0 в details, плоские счётчики тоже нули —
    // ноль остаётся нулём, а не «нет данных».
    const QJsonObject miss = QJsonDocument::fromJson(R"({
        "prompt_tokens": 1118, "completion_tokens": 41, "total_tokens": 1159,
        "prompt_tokens_details": { "cached_tokens": 0 },
        "completion_tokens_details": { "reasoning_tokens": 39 },
        "prompt_cache_hit_tokens": 0, "prompt_cache_miss_tokens": 1118
    })")
                                 .object();
    const ChatUsage::Usage first = ChatUsage::parse(miss);
    QCOMPARE(first.cached, 0);
    QCOMPARE(first.reasoning, 39);
    QCOMPARE(first.total(), 1159);
}

void TestUsage::detailsFromOpenAi()
{
    const QJsonObject usage = QJsonDocument::fromJson(R"({
        "prompt_tokens": 900,
        "completion_tokens": 512,
        "prompt_tokens_details": { "cached_tokens": 640 },
        "completion_tokens_details": { "reasoning_tokens": 384 }
    })")
                                  .object();
    const ChatUsage::Usage parsed = ChatUsage::parse(usage);
    QCOMPARE(parsed.cached, 640);
    QCOMPARE(parsed.reasoning, 384);
    QCOMPARE(parsed.total(), 1412);
}

// Прокси Anthropic-стиля и локальные серверы называют те же числа иначе.
void TestUsage::alternativeNames()
{
    const QJsonObject proxy = QJsonDocument::fromJson(R"({
        "input_tokens": 700, "output_tokens": 50, "cache_read_input_tokens": 300
    })")
                                  .object();
    const ChatUsage::Usage parsed = ChatUsage::parse(proxy);
    QCOMPARE(parsed.prompt, 700);
    QCOMPARE(parsed.completion, 50);
    QCOMPARE(parsed.cached, 300);

    // Ollama/старый llama.cpp: счётчики в корне ответа, а не в usage.
    const QJsonObject ollama = QJsonDocument::fromJson(R"({
        "prompt_eval_count": 812, "eval_count": 64
    })")
                                   .object();
    const ChatUsage::Usage fromRoot = ChatUsage::fromReply(ollama);
    QCOMPARE(fromRoot.prompt, 812);
    QCOMPARE(fromRoot.completion, 64);
    QCOMPARE(fromRoot.total(), 876);
}

// Сервер, приславший только total_tokens, не должен обнулять индикатор.
void TestUsage::totalOnly()
{
    const QJsonObject usage = QJsonDocument::fromJson(R"({ "total_tokens": 777 })").object();
    const ChatUsage::Usage parsed = ChatUsage::parse(usage);
    QVERIFY(!parsed.isEmpty());
    QCOMPARE(parsed.total(), 777);
}

void TestUsage::emptyStaysEmpty()
{
    QVERIFY(ChatUsage::parse(QJsonObject()).isEmpty());
    QVERIFY(ChatUsage::fromReply(QJsonObject()).isEmpty());
    // Ошибка сети: usage нет — индикатор не рисует нули.
    QVERIFY(ChatUsage::formatTurn(ChatUsage::Usage(), 0).isEmpty());
    QVERIFY(ChatUsage::formatStep(1, ChatUsage::Usage()).isEmpty());
    // Кэш не может быть больше prompt: сервер, присылающий его сверх, не
    // раздувает стоимость хода.
    const ChatUsage::Usage clamped = ChatUsage::parse(
        QJsonDocument::fromJson(R"({ "prompt_tokens": 100, "prompt_cache_hit_tokens": 400 })")
            .object());
    QCOMPARE(clamped.cached, 100);
    QCOMPARE(clamped.total(), 100);
}

// Ход — сумма шагов: каждый шаг приезжает отдельным ответом.
// ── Остаток на счёте провайдера (/user/balance) ──────────────────────────────
// Цену за миллион токенов сами не считаем: провайдер знает остаток точнее.
// Ответ DeepSeek — единственный источник цифры; молчание сервера остаётся
// молчанием, а не «0.00».
class TestAiBalance : public QObject
{
    Q_OBJECT

private slots:
    void liveDeepSeekShape();
    void emptyStaysEmpty();
    void numbersAndFlatShape();
    void zeroAvailableFlag();
};

// Живая форма ответа: суммы строками, валюта отдельным полем.
void TestAiBalance::liveDeepSeekShape()
{
    const AiBalance::Info info = AiBalance::parse(QJsonDocument::fromJson(R"({
        "is_available": true,
        "balance_infos": [
            { "currency": "CNY", "total_balance": "110.00",
              "granted_balance": "10.00", "topped_up_balance": "100.00" }
        ]
    })")
                                                      .object());
    QVERIFY(!info.isEmpty());
    QVERIFY(info.available);
    QCOMPARE(info.currency, QStringLiteral("CNY"));
    QCOMPARE(info.total, QStringLiteral("110.00"));
    QCOMPARE(info.granted, QStringLiteral("10.00"));
    QCOMPARE(info.toppedUp, QStringLiteral("100.00"));
    QCOMPARE(AiBalance::format(info),
             QStringLiteral("остаток: 110.00 CNY (пополнено 100.00 · грант 10.00)"));
}

// Сервер не знает такого запроса (Ollama/llama.cpp/OpenAI) или суммы
// не прислал — это «неизвестно», а не ноль денег.
void TestAiBalance::emptyStaysEmpty()
{
    QVERIFY(AiBalance::parse(QJsonObject()).isEmpty());
    QVERIFY(AiBalance::format(AiBalance::Info()).isEmpty());

    const AiBalance::Info empty = AiBalance::parse(
        QJsonDocument::fromJson(
            R"({ "is_available": true, "balance_infos": [ { "currency": "USD" } ] })")
            .object());
    QVERIFY(empty.isEmpty());
    QVERIFY(AiBalance::format(empty).isEmpty());
}

// Часть прокси отдаёт суммы числами и без массива — читаем оба вида. Две
// валюты одного счёта не складываются: берётся первая с суммой.
void TestAiBalance::numbersAndFlatShape()
{
    const AiBalance::Info flat =
        AiBalance::parse(QJsonDocument::fromJson(
                             R"({ "is_available": true, "currency": "USD", "total_balance": 4.5,
             "topped_up_balance": 5 })")
                             .object());
    QCOMPARE(flat.total, QStringLiteral("4.50"));
    QCOMPARE(flat.toppedUp, QStringLiteral("5.00"));
    QCOMPARE(AiBalance::format(flat), QStringLiteral("остаток: 4.50 USD (пополнено 5.00)"));

    const AiBalance::Info both = AiBalance::parse(QJsonDocument::fromJson(R"({
        "is_available": true,
        "balance_infos": [
            { "currency": "USD", "total_balance": "1.00" },
            { "currency": "CNY", "total_balance": "7.00" }
        ]
    })")
                                                      .object());
    QCOMPARE(both.total, QStringLiteral("1.00"));
    QCOMPARE(both.currency, QStringLiteral("USD"));
}

// is_available = false: ключ живой, а платить нечем — сумма остаётся, но
// оговорка в строке обязательна.
void TestAiBalance::zeroAvailableFlag()
{
    const AiBalance::Info info = AiBalance::parse(QJsonDocument::fromJson(R"({
        "is_available": false,
        "balance_infos": [ { "currency": "CNY", "total_balance": "0.00" } ]
    })")
                                                      .object());
    QCOMPARE(info.total, QStringLiteral("0.00"));
    QCOMPARE(AiBalance::format(info),
             QStringLiteral("остаток: 0.00 CNY · сервер считает, что платить нечем"));
}

// Возможности моделей из /models: только явные сообщения сервера, без
// догадок по имени — молчание остаётся молчанием, флаг vision ручной.
class TestModelCaps : public QObject
{
    Q_OBJECT

private slots:
    void silenceGivesNothing();
    void openRouterModalities();
    void llamaCppCapabilities();
    void textOnlyIsExplicit();
    void ollamaThinkingCapability();
    void thinkingFlagAndSilence();
    void deepseekEffortAndWindow();
    void settingsFileIsPrivate();
};

void TestModelCaps::silenceGivesNothing()
{
    // DeepSeek и Ollama отдают только id: угадать по имени нельзя.
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "object": "list",
        "data": [ { "id": "deepseek-flash", "object": "model" },
                  { "id": "deepseek-v4-pro", "object": "model" } ]
    })")
                                  .object();
    QVERIFY(ModelCaps::visionModels(reply).isEmpty());
}

void TestModelCaps::openRouterModalities()
{
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "data": [
            { "id": "openai/gpt-4o",
              "architecture": { "input_modalities": ["text", "image"] } },
            { "id": "openai/gpt-3.5-turbo",
              "architecture": { "input_modalities": ["text"] } }
        ]
    })")
                                  .object();
    const QHash<QString, bool> caps = ModelCaps::visionModels(reply);
    QCOMPARE(caps.value(QStringLiteral("openai/gpt-4o")), true);
    QCOMPARE(caps.value(QStringLiteral("openai/gpt-3.5-turbo")), false);
}

void TestModelCaps::llamaCppCapabilities()
{
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "data": [ { "id": "llava:13b", "capabilities": ["completion", "vision"] } ]
    })")
                                  .object();
    QCOMPARE(ModelCaps::visionModels(reply).value(QStringLiteral("llava:13b")), true);
}

// Явное «только текст» — тоже знание: не путать с молчанием.
void TestModelCaps::textOnlyIsExplicit()
{
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "data": [ { "id": "qwen2.5-coder", "capabilities": ["completion"] },
                  { "id": "mystery" } ]
    })")
                                  .object();
    const QHash<QString, bool> caps = ModelCaps::visionModels(reply);
    QVERIFY(caps.contains(QStringLiteral("qwen2.5-coder")));
    QCOMPARE(caps.value(QStringLiteral("qwen2.5-coder")), false);
    QVERIFY(!caps.contains(QStringLiteral("mystery")));
}

// Признак «думает» из ответа сервера: у Ollama думающая модель зовётся как
// угодно (qwen3:8b без «reason» в имени), а «…-pro» у чужого провайдера —
// обычная модель. Перечисление возможностей — это ответ, и «нет» в нём тоже.
void TestModelCaps::ollamaThinkingCapability()
{
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "data": [
            { "id": "qwen3:8b", "capabilities": ["completion", "tools", "thinking"] },
            { "id": "llama3:8b", "capabilities": ["completion", "tools"] },
            { "id": "vendor-x-pro", "supported_parameters": ["tools", "max_tokens"] }
        ]
    })")
                                  .object();
    const QHash<QString, bool> caps = ModelCaps::thinkingModels(reply);
    QCOMPARE(caps.value(QStringLiteral("qwen3:8b")), true);
    QCOMPARE(caps.value(QStringLiteral("llama3:8b")), false);
    // OpenRouter отвечает про размышления тем же списком параметров.
    QCOMPARE(caps.value(QStringLiteral("vendor-x-pro")), false);

    // Ответ сервера главнее имени в обе стороны: qwen3:8b думает без «reason»,
    // а vendor-x-pro по имени сошёл бы за думающую.
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("qwen3:8b"), caps));
    QVERIFY(!AiSettings::isReasoningModel(QStringLiteral("vendor-x-pro"), caps));
    // Про эту модель сервер молчал — решает имя (запасной путь).
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("deepseek-v4-pro"), caps));
    QVERIFY(!AiSettings::supportsReasoning({QStringLiteral("vendor-x-pro")}, caps));
    QVERIFY(AiSettings::supportsReasoning(
        {QStringLiteral("vendor-x-pro"), QStringLiteral("qwen3:8b")}, caps));
}

// Флаг вместо перечисления тоже ответ, а пустой ответ — молчание: тогда
// работает имя (иначе пилюля гасла бы у DeepSeek, который отдаёт одни id).
void TestModelCaps::thinkingFlagAndSilence()
{
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "data": [
            { "id": "local-thinker", "thinking": true },
            { "id": "plain-llm", "thinking": false },
            { "id": "qwen3:32b", "reasoning": { "effort": ["low", "high"] } },
            { "id": "deepseek-v4-pro" }
        ]
    })")
                                  .object();
    const QHash<QString, bool> caps = ModelCaps::thinkingModels(reply);
    QCOMPARE(caps.value(QStringLiteral("local-thinker")), true);
    QCOMPARE(caps.value(QStringLiteral("plain-llm")), false);
    QCOMPARE(caps.value(QStringLiteral("qwen3:32b")), true);
    QVERIFY(!caps.contains(QStringLiteral("deepseek-v4-pro")));
}

// Живой ответ api.deepseek.com (2026-12-08, сокращённый до полей, которые мы
// читаем): у моделей нет ни capabilities, ни thinking — только id, name, окно,
// модальности и объявленные уровни глубины (effort). Без разбора effort признак
// «думает» уходил в запасной путь по имени, где deepseek-flash — «быстрая»,
// и уровень в композере гас в «Авто», хотя reasoning_content приходил.
void TestModelCaps::deepseekEffortAndWindow()
{
    const QJsonObject reply = QJsonDocument::fromJson(R"({
        "object": "list",
        "data": [
            { "id": "deepseek-flash", "object": "model",
              "name": "DeepSeek-V4.1-Flash",
              "context_window": 1048576, "max_output_tokens": 393216,
              "input_modalities": ["text", "image"],
              "effort": { "supported_levels": ["low", "high", "max"],
                          "default_level": "high" } },
            { "id": "deepseek-v4-pro", "object": "model",
              "context_window": 1048576, "input_modalities": ["text"],
              "effort": { "supported_levels": ["low", "high", "max"] } },
            { "id": "mystery" }
        ]
    })")
                                  .object();

    // Уровни глубины — ответ про размышления, и он главнее имени.
    const QHash<QString, bool> caps = ModelCaps::thinkingModels(reply);
    QCOMPARE(caps.value(QStringLiteral("deepseek-flash")), true);
    QCOMPARE(caps.value(QStringLiteral("deepseek-v4-pro")), true);
    QVERIFY(!caps.contains(QStringLiteral("mystery")));
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("deepseek-flash"), caps));

    // Сами уровни — чтобы выбрать ближайший к нашему low/medium/high.
    const QHash<QString, QStringList> levels = ModelCaps::effortLevels(reply);
    QCOMPARE(levels.value(QStringLiteral("deepseek-flash")),
             (QStringList{QStringLiteral("low"), QStringLiteral("high"), QStringLiteral("max")}));
    QVERIFY(!levels.contains(QStringLiteral("mystery")));

    // Окно: в таблице ContextBudget для deepseek стоит 128000 — сервер знает лучше.
    const QHash<QString, int> windows = ModelCaps::contextWindows(reply);
    QCOMPARE(windows.value(QStringLiteral("deepseek-flash")), 1048576);
    QCOMPARE(windows.value(QStringLiteral("deepseek-v4-pro")), 1048576);
    QVERIFY(!windows.contains(QStringLiteral("mystery")));
    QCOMPARE(ContextBudget::windowForModel(QStringLiteral("deepseek-flash")), 128000);

    // Модальности из того же ответа: flash понимает картинки, pro — только текст.
    const QHash<QString, bool> vision = ModelCaps::visionModels(reply);
    QCOMPARE(vision.value(QStringLiteral("deepseek-flash")), true);
    QCOMPARE(vision.value(QStringLiteral("deepseek-v4-pro")), false);
}

// В ai.ini лежит ключ API, а QSettings пишет файл по umask. Права — только
// владельцу, и файл уже существует к моменту записи: окна, в котором ключ
// лежит 0644, нет вовсе.
void TestModelCaps::settingsFileIsPrivate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("ai.ini"));
    qputenv("CHUI_AI_INI", path.toUtf8());

    AiSettings settings = AiSettings::fromEnvironment();
    settings.apiKey = QStringLiteral("sk-test");
    settings.save();
    qunsetenv("CHUI_AI_INI");

    QVERIFY(QFile::exists(path));
    const QFileDevice::Permissions perms = QFileInfo(path).permissions();
    QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
    QVERIFY(perms.testFlag(QFileDevice::WriteOwner));
    QVERIFY(!perms.testFlag(QFileDevice::ReadGroup));
    QVERIFY(!perms.testFlag(QFileDevice::ReadOther));
    // Ключ действительно записан: проверка выше — про права, а не про пустой файл.
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QVERIFY(file.readAll().contains("sk-test"));
}
// ── Бюджет контекста: окно модели, оценка и сжатие ──────────────────────────
// Правила, на которых держится сжатие: окно по id модели, цена сообщения,
// дедуп шума в выводе команды и границы групп tool_call/tool_result. Всё это
// чистые функции — проверяются без сети, без модели и без QML.
class TestContextBudget : public QObject
{
    Q_OBJECT

private slots:
    void windowByModelId();
    void percentOfWindow();
    void messageTokensCountsCalls();
    void toolSchemaCountsOverhead();
    void dropOldestKeepsGroupsWhole();
    void dropOldestLeavesShortHistoryAlone();
    void dropOldestAlwaysKeepsLastGroup();
    void commandOutputFoldsRepeats();
    void commandOutputFoldsProgress();
    void commandOutputStripsAnsiAndCarriageReturns();
    void commandOutputCapsLines();
};

void TestContextBudget::windowByModelId()
{
    // Известные семейства — по таблице провайдеров.
    QCOMPARE(ContextBudget::windowForModel(QStringLiteral("deepseek-chat")), 128000);
    QCOMPARE(ContextBudget::windowForModel(QStringLiteral("deepseek-reasoner")), 128000);
    QCOMPARE(ContextBudget::windowForModel(QStringLiteral("llama3.2:3b")), 8192);
    QCOMPARE(ContextBudget::windowForModel(QStringLiteral("claude-3-5-sonnet")), 200000);
    // Неизвестное имя — безопасная середина, а не «сколько угодно»: меньшее окно
    // стоит одного лишнего сжатия, большее — 400 от сервера вместо ответа.
    QCOMPARE(ContextBudget::windowForModel(QStringLiteral("my-tuned-model")), 32768);
    QCOMPARE(ContextBudget::windowForModel(QString()), 32768);
}

void TestContextBudget::percentOfWindow()
{
    QCOMPARE(ContextBudget::percentOf(64000, 128000), 50);
    QCOMPARE(ContextBudget::percentOf(0, 128000), 0);
    // Окно неизвестно — процент не выдумываем.
    QCOMPARE(ContextBudget::percentOf(1000, 0), 0);
    // Больше окна — больше 100%, а не «уперлось в потолок»: именно эта цифра
    // показывает, что запрос вообще не влезет.
    QCOMPARE(ContextBudget::percentOf(160000, 128000), 125);
}

void TestContextBudget::messageTokensCountsCalls()
{
    const QJsonObject user{{QStringLiteral("role"), QStringLiteral("user")},
                           {QStringLiteral("content"), QString(400, QLatin1Char('a'))}};
    // Текст по оценке ChatUsage плюс запас на роль: роль и запятые тоже стоят.
    QCOMPARE(ContextBudget::messageTokens(user),
             ContextBudget::textTokens(user.value("content").toString()) + 4);

    // Вызов инструмента — тоже вход: имя, аргументы и id сервер считает
    // текстом, плюс разметка вызова. Без id шаг с вызовом занижался на 13%.
    const QJsonObject call{
        {QStringLiteral("id"), QStringLiteral("call_1")},
        {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"),
         QJsonObject{{QStringLiteral("name"), QStringLiteral("read_file")},
                     {QStringLiteral("arguments"), QStringLiteral("{\"path\":\"a.cpp\"}")}}}};
    const QJsonObject assistant{{QStringLiteral("role"), QStringLiteral("assistant")},
                                {QStringLiteral("content"), QString()},
                                {QStringLiteral("tool_calls"), QJsonArray{call}}};
    const int expected = 4 + ContextBudget::textTokens(QStringLiteral("call_1")) +
                         ContextBudget::textTokens(QStringLiteral("read_file")) +
                         ContextBudget::textTokens(QStringLiteral("{\"path\":\"a.cpp\"}")) +
                         ContextBudget::kToolCallOverhead;
    QCOMPARE(ContextBudget::messageTokens(assistant), expected);

    // Ответ инструмента ссылается на вызов тем же id: он едет в запросе второй
    // раз, и сервер берёт за него столько же. Проверка держит обе половины.
    const QJsonObject result{{QStringLiteral("role"), QStringLiteral("tool")},
                             {QStringLiteral("tool_call_id"), QStringLiteral("call_1")},
                             {QStringLiteral("content"), QStringLiteral("src\nqml")}};
    QCOMPARE(ContextBudget::messageTokens(result),
             4 + ContextBudget::textTokens(QStringLiteral("call_1")) +
                 ContextBudget::textTokens(QStringLiteral("src\nqml")) +
                 ContextBudget::kToolResultOverhead);
    // Обычное сообщение без идентификаторов обвязку шага не получает.
    QCOMPARE(ContextBudget::messageTokens(user),
             ContextBudget::textTokens(user.value("content").toString()) + 4);
}

// Схема инструментов — не только JSON: сервер берёт разовую обвязку за
// наличие tools и добавку на каждый инструмент (живой замер DeepSeek: 200
// и 13 токенов). Без поправки бюджет занижал вход на 16% на полном наборе
// из девятнадцати — и порог сжатия опаздывал.
void TestContextBudget::toolSchemaCountsOverhead()
{
    QCOMPARE(ContextBudget::toolSchemaTokens(QJsonArray{}), 0);
    const QJsonObject tool{
        {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"),
         QJsonObject{{QStringLiteral("name"), QStringLiteral("list_dir")},
                     {QStringLiteral("description"), QStringLiteral("Файлы каталога.")}}}};
    const QJsonArray one{tool};
    const QJsonArray three{tool, tool, tool};
    const auto textOf = [](const QJsonArray &schema) {
        return ContextBudget::textTokens(
            QString::fromUtf8(QJsonDocument(schema).toJson(QJsonDocument::Compact)));
    };
    QCOMPARE(ContextBudget::toolSchemaTokens(one),
             textOf(one) + ContextBudget::kToolsBase + ContextBudget::kToolOverhead);
    QCOMPARE(ContextBudget::toolSchemaTokens(three),
             textOf(three) + ContextBudget::kToolsBase + 3 * ContextBudget::kToolOverhead);
    // Разовая обвязка одна на схему, а не на инструмент: три инструмента стоят
    // на две добавки больше одного, а не втрое.
    QCOMPARE(ContextBudget::toolSchemaTokens(three) - ContextBudget::toolSchemaTokens(one),
             textOf(three) - textOf(one) + 2 * ContextBudget::kToolOverhead);
}

void TestContextBudget::dropOldestKeepsGroupsWhole()
{
    // Ход агента: два шага с вызовами и финальный текст. Первый вывод дорогой
    // (≈1000 токенов), остальное — мелочь.
    const QJsonObject callOne{{QStringLiteral("id"), QStringLiteral("call_1")},
                              {QStringLiteral("function"),
                               QJsonObject{{QStringLiteral("name"), QStringLiteral("read_file")}}}};
    const QJsonObject callTwo{{QStringLiteral("id"), QStringLiteral("call_2")},
                              {QStringLiteral("function"),
                               QJsonObject{{QStringLiteral("name"), QStringLiteral("list_dir")}}}};
    const QJsonArray messages{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                    {QStringLiteral("content"), QString(4000, QLatin1Char('a'))}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), QString()},
                    {QStringLiteral("tool_calls"), QJsonArray{callOne}}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("tool")},
                    {QStringLiteral("tool_call_id"), QStringLiteral("call_1")},
                    {QStringLiteral("content"), QString(4000, QLatin1Char('b'))}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), QString()},
                    {QStringLiteral("tool_calls"), QJsonArray{callTwo}}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("tool")},
                    {QStringLiteral("tool_call_id"), QStringLiteral("call_2")},
                    {QStringLiteral("content"), QStringLiteral("ok")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), QStringLiteral("готово")}},
    };

    const ContextBudget::Cut cut = ContextBudget::dropOldest(messages, 200);
    QVERIFY(!cut.empty());
    QVERIFY(!cut.kept.isEmpty());
    // Каждый ответ инструмента в остатке имеет свой вызов: иначе сервер
    // ответит 400 «tool message without preceding tool_calls».
    QStringList keptCalls;
    for (const QJsonValue &value : cut.kept) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() == QLatin1String("tool"))
            QVERIFY(keptCalls.contains(message.value(QStringLiteral("tool_call_id")).toString()));
        for (const QJsonValue &call : message.value(QStringLiteral("tool_calls")).toArray())
            keptCalls.append(call.toObject().value(QStringLiteral("id")).toString());
    }
    // И наоборот: вызов без своих ответов в остатке не остаётся — вызовов
    // в остатке ровно столько же, сколько ответов.
    int keptToolResults = 0;
    for (const QJsonValue &value : cut.kept)
        if (value.toObject().value(QStringLiteral("role")).toString() == QLatin1String("tool"))
            ++keptToolResults;
    QCOMPARE(keptCalls.size(), keptToolResults);
    QVERIFY(cut.dropped.size() > 0);
    QCOMPARE(cut.kept.size() + cut.dropped.size(), messages.size());
}

void TestContextBudget::dropOldestLeavesShortHistoryAlone()
{
    const QJsonArray messages{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                    {QStringLiteral("content"), QStringLiteral("привет")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), QStringLiteral("здравствуйте")}},
    };
    const ContextBudget::Cut cut = ContextBudget::dropOldest(messages, 100000);
    QVERIFY(cut.empty());
    QVERIFY(cut.kept.isEmpty());
}

void TestContextBudget::dropOldestAlwaysKeepsLastGroup()
{
    // Даже без бюджета остаётся последняя группа: без неё шаг продолжать нечем.
    const QJsonObject call{{QStringLiteral("id"), QStringLiteral("call_1")},
                           {QStringLiteral("function"),
                            QJsonObject{{QStringLiteral("name"), QStringLiteral("read_file")}}}};
    const QJsonArray messages{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                    {QStringLiteral("content"), QString(4000, QLatin1Char('a'))}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), QString()},
                    {QStringLiteral("tool_calls"), QJsonArray{call}}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("tool")},
                    {QStringLiteral("tool_call_id"), QStringLiteral("call_1")},
                    {QStringLiteral("content"), QStringLiteral("ok")}},
    };
    const ContextBudget::Cut cut = ContextBudget::dropOldest(messages, 0);
    QCOMPARE(cut.kept.size(), 2); // вызов и его ответ — одна группа
    QCOMPARE(cut.dropped.size(), 1);
    QCOMPARE(cut.kept.last().toObject().value(QStringLiteral("role")).toString(),
             QStringLiteral("tool"));
}

void TestContextBudget::commandOutputFoldsRepeats()
{
    QStringList lines{QStringLiteral("make: сборка начинается")};
    for (int i = 0; i < 100; ++i)
        lines.append(QStringLiteral("Warning: deprecated API used"));
    const QString compacted = ContextBudget::compactCommandOutput(lines.join(QLatin1Char('\n')));

    // Сотня одинаковых предупреждений — одна строка со счётчиком: именно они
    // и съедали бюджет, ничего не сообщая.
    QCOMPARE(compacted.count(QStringLiteral("deprecated")), 1);
    QVERIFY(compacted.contains(QStringLiteral("та же строка ещё 99 раз")));
    QVERIFY(compacted.contains(QStringLiteral("сборка начинается")));
}

void TestContextBudget::commandOutputFoldsProgress()
{
    QStringList lines;
    for (int i = 0; i <= 100; ++i)
        lines.append(QStringLiteral("Downloading file.tar.gz: %1%").arg(i));
    const QString compacted = ContextBudget::compactCommandOutput(lines.join(QLatin1Char('\n')));

    // Кадры прогресса отличаются только цифрами — остаётся последний (он и есть
    // итог), а не сто строк по строке на кадр.
    QVERIFY(compacted.contains(QStringLiteral("Downloading file.tar.gz: 100%")));
    QVERIFY(!compacted.contains(QStringLiteral("Downloading file.tar.gz: 50%")));
    QVERIFY(compacted.contains(QStringLiteral("обновлений прогресса пропущено")));
}

void TestContextBudget::commandOutputStripsAnsiAndCarriageReturns()
{
    // Цветной вывод и прогресс через \r: в контексте от них остаётся мусор.
    const QString noisy = QStringLiteral("\x1b[32mOK\x1b[0m\nprogress: 10%\rprogress: 100%\n");
    QCOMPARE(ContextBudget::compactCommandOutput(noisy), QStringLiteral("OK\nprogress: 100%\n"));
}

void TestContextBudget::commandOutputCapsLines()
{
    QStringList lines;
    for (int i = 0; i < 1000; ++i) {
        // Буквенные имена, а не номера: цифровые строка свернулись бы как
        // обновления прогресса, и потолок строк было бы не проверить.
        const QString word = QString(QChar(u'a' + i % 26)) + QChar(u'a' + (i / 26) % 26);
        lines.append(QStringLiteral("line %1 ready").arg(word));
    }
    const QString compacted = ContextBudget::compactCommandOutput(lines.join(QLatin1Char('\n')));

    QVERIFY(compacted.contains(QStringLiteral("пропущено строк вывода: 600")));
    // Голова и хвост на месте: ошибка сборки печатается в конце, и её терять
    // нельзя, а начало — это команда и первые ошибки.
    QVERIFY(compacted.startsWith(QStringLiteral("line aa ready")));
    QVERIFY(compacted.endsWith(lines.last()));
    QVERIFY(compacted.split(QLatin1Char('\n')).size() <= 402);
}

// ── ask_user: карточка вопроса, ответ и таймаут ─────────────────────────────
// Контроллер чата проверяется без сети: транспорт подменяется менеджером,
// который на каждый запрос отдаёт заранее заготовленный ответ сервера, а
// тела запросов складывает для сверки. Так проверяются роли карточки
// вопроса, очередь вызовов шага и то, что ответ (или таймаут) уходит модели
// именно tool-сообщением с тем же tool_call_id.

// ── Сетевые инструменты: адрес, HTML, кодировка, Instant Answer ─────────────
// Проверки без сети: транспорт живёт в ChatController, а здесь всё, что решает,
// куда можно ходить и что из ответа увидит модель.
class TestWebTools : public QObject
{
    Q_OBJECT

private slots:
    void checkUrlAllowsOnlyPublicHttp();
    void htmlToTextKeepsTextAndDropsMarkup();
    void decodeEntitiesIsSinglePass();
    void decodeBodyPrefersBomAndMeta();
    void decodeBodyKnowsSingleByteEncodings();
    void formatPageHasHeaderAndClip();
    void formatAnswerExplainsEmptyAnswer();
    void formatAnswerReadsFieldsAndTopics();
    void livePages();
};

void TestWebTools::checkUrlAllowsOnlyPublicHttp()
{
    QVERIFY(WebTools::checkUrl(QStringLiteral("https://doc.qt.io/qt-6/qurl.html")).isEmpty());
    QVERIFY(WebTools::checkUrl(QStringLiteral("http://example.com:80/a?b=1")).isEmpty());
    QVERIFY(WebTools::checkUrl(QStringLiteral("https://example.com./")).isEmpty());

    // Пробел и не-ASCII в пути — обычное дело в том, что приносит модель:
    // адрес не отвергается, а приводится к процентам, и в сеть уходит именно
    // канонический вариант (что проверили — то и отправили).
    QString normalized;
    QVERIFY2(WebTools::checkUrl(QStringLiteral("https://ru.wikipedia.org/wiki/Qt (framework)"),
                                &normalized)
                 .isEmpty(),
             qPrintable(normalized));
    QCOMPARE(normalized, QStringLiteral("https://ru.wikipedia.org/wiki/Qt%20(framework)"));
    QVERIFY(WebTools::checkUrl(QStringLiteral("https://example.com/путь?q=привет"), &normalized)
                .isEmpty());
    QVERIFY2(!normalized.contains(QLatin1Char(' ')), qPrintable(normalized));
    // Фрагмент на сервер не уходит — и в каноническом адресе его нет.
    QVERIFY(WebTools::checkUrl(QStringLiteral("https://example.com/a#top"), &normalized).isEmpty());
    QCOMPARE(normalized, QStringLiteral("https://example.com/a"));
    // Терпимый разбор проверки не смягчает: логин, порт и localhost — отказ.
    QVERIFY(!WebTools::checkUrl(QStringLiteral("https://user:pass@example.com/a b")).isEmpty());
    QVERIFY(!WebTools::checkUrl(QStringLiteral("http://example.com:22/a b")).isEmpty());
    QVERIFY(!WebTools::checkUrl(QStringLiteral("http://localhost/a b")).isEmpty());

    // Не http(s): ftp, file и имя без схемы — отказ, а не «починю как получится».
    for (const QString &bad :
         {QStringLiteral("file:///etc/passwd"), QStringLiteral("ftp://example.com/x"),
          QStringLiteral("example.com/page")}) {
        QVERIFY2(!WebTools::checkUrl(bad).isEmpty(), qPrintable(bad));
    }
    // Локальные и приватные адреса: IDE не должна ходить ни в localhost, ни в
    // облачные метаданные, ни в домашнюю сеть.
    for (const QString &bad :
         {QStringLiteral("http://localhost:8080/"), QStringLiteral("http://sub.localhost/"),
          QStringLiteral("http://127.0.0.1/"), QStringLiteral("http://[::1]/"),
          QStringLiteral("http://10.1.2.3/"), QStringLiteral("http://192.168.1.1/"),
          QStringLiteral("http://169.254.169.254/latest/meta-data/")}) {
        QVERIFY2(!WebTools::checkUrl(bad).isEmpty(), qPrintable(bad));
    }
    // Логин в URL — это пароль в открытом виде, нестандартный порт — обход
    // «только веб».
    QVERIFY(!WebTools::checkUrl(QStringLiteral("https://user:pass@example.com/")).isEmpty());
    QVERIFY(!WebTools::checkUrl(QStringLiteral("http://example.com:22/")).isEmpty());

    // Хвостовая точка — тот же хост: «localhost.» остаётся loopback.
    QVERIFY(WebTools::isLocalHost(QStringLiteral("LOCALHOST.")));
    QVERIFY(!WebTools::isLocalHost(QStringLiteral("example.com")));
}

void TestWebTools::htmlToTextKeepsTextAndDropsMarkup()
{
    const QString html = QStringLiteral(
        "<!doctype html><html><head><title>Страница</title><style>.a{color:red}</style></head>"
        "<body><h1>Заголовок</h1><p>Первый   абзац &amp; <b>жирный</b>.</p>"
        "<script>var x = '<p>не текст</p>';</script><p>Второй</p></body></html>");
    const QString text = WebTools::htmlToText(html);
    QVERIFY(text.contains(QStringLiteral("Заголовок")));
    QVERIFY2(text.contains(QStringLiteral("Первый абзац & жирный.")), qPrintable(text));
    QVERIFY(text.contains(QStringLiteral("Второй")));
    // Скрипты, стили и <head> — не текст страницы.
    QVERIFY(!text.contains(QStringLiteral("var x")));
    QVERIFY(!text.contains(QStringLiteral("color:red")));
    QVERIFY(!text.contains(QStringLiteral("<p>")));
    // Блочные теги — границы абзацев, а не одна склеенная строка.
    QVERIFY(text.contains(QStringLiteral("Заголовок\n")));
}

void TestWebTools::decodeEntitiesIsSinglePass()
{
    // «&amp;lt;» — это «&lt;», как его увидел автор страницы, а не «<».
    QCOMPARE(WebTools::decodeEntities(QStringLiteral("&amp;lt; &quot;x&quot;")),
             QStringLiteral("&lt; \"x\""));
    QCOMPARE(WebTools::decodeEntities(QStringLiteral("&#39;&#x41;&#1055;")), QStringLiteral("'AП"));
    // Неизвестное имя остаётся как есть: пусть модель увидит странность.
    QCOMPARE(WebTools::decodeEntities(QStringLiteral("&unknown;")), QStringLiteral("&unknown;"));
}

void TestWebTools::decodeBodyPrefersBomAndMeta()
{
    // BOM важнее заголовка: сервер с charset=iso-8859-1 отдал UTF-8.
    const QByteArray bom = QByteArrayLiteral("\xEF\xBB\xBF") + QStringLiteral("Привет").toUtf8();
    QCOMPARE(WebTools::decodeBody(bom, QStringLiteral("text/html; charset=iso-8859-1")),
             QStringLiteral("Привет"));
    // Без BOM и без заголовка кодировка берётся из <meta charset>.
    const QByteArray meta = QStringLiteral("<meta charset=\"utf-8\"><p>тест</p>").toUtf8();
    QCOMPARE(WebTools::decodeBody(meta, QString()),
             QStringLiteral("<meta charset=\"utf-8\"><p>тест</p>"));
}

// Однобайтовые кодировки, которых нет в QStringConverter: живой повод —
// lib.ru отдаёт koi8-r, и без таблицы кириллица приходила бы символами-
// заменителями (до правки — 4746 замен на 7764 символа, 61% текста).
void TestWebTools::decodeBodyKnowsSingleByteEncodings()
{
    // «Привет, мир» в cp1251 и «Привет» в koi8-r — байты известны.
    const QByteArray cp1251 = QByteArray::fromHex("cff0e8e2e5f22c20ece8f0");
    QCOMPARE(WebTools::decodeBody(cp1251, QStringLiteral("text/html; charset=windows-1251")),
             QStringLiteral("Привет, мир"));
    const QByteArray koi8r = QByteArray::fromHex("f0d2c9d7c5d4");
    QCOMPARE(WebTools::decodeBody(koi8r, QStringLiteral("text/html; charset=koi8-r")),
             QStringLiteral("Привет"));
    // Имена у одной кодировки разные, а <meta> без заголовка тоже работает.
    QCOMPARE(WebTools::decodeBody(cp1251, QStringLiteral("text/html; charset=CP1251")),
             QStringLiteral("Привет, мир"));
    const QByteArray meta = QByteArrayLiteral("<meta charset=windows-1251>") + cp1251;
    QVERIFY(WebTools::decodeBody(meta, QString()).contains(QStringLiteral("Привет")));
    // Незнакомая кодировка остаётся UTF-8 с заменителями, но текст не теряется.
    QVERIFY(!WebTools::decodeBody(cp1251, QStringLiteral("text/html; charset=x-nope")).isEmpty());
}

void TestWebTools::formatPageHasHeaderAndClip()
{
    const QString body(WebTools::kFetchTextLimit * 2, QLatin1Char('x'));
    const QString page = WebTools::formatPage(QUrl(QStringLiteral("https://example.com/a")), 200,
                                              QStringLiteral("text/html"), 2048, false, body);
    QVERIFY(page.startsWith(QStringLiteral("url: https://example.com/a")));
    QVERIFY(page.contains(QStringLiteral("http: 200")));
    QVERIFY(page.contains(QStringLiteral("тип: text/html")));
    QVERIFY(page.contains(QStringLiteral("2.0 КБ")));
    QVERIFY(page.contains(QStringLiteral("ответ обрезан")));
    QVERIFY(page.size() < body.size());

    // Пустая страница — честный текст, а не пустота: модель должна понять, что
    // содержимого там нет, и не гадать по обрывку.
    const QString empty = WebTools::formatPage(QUrl(QStringLiteral("https://example.com/b")), 200,
                                               QString(), 0, true, QString());
    QVERIFY(empty.contains(QStringLiteral("пустой текст")));
    QVERIFY(empty.contains(QStringLiteral("тело обрезано")));
}

void TestWebTools::formatAnswerExplainsEmptyAnswer()
{
    const QString answer = WebTools::formatAnswer(QStringLiteral("qt6"), QJsonObject());
    QVERIFY(answer.contains(QStringLiteral("мгновенного ответа нет")));
    // Иначе модель решит, что страниц в интернете не существует.
    QVERIFY(answer.contains(QStringLiteral("web_fetch")));
}

void TestWebTools::formatAnswerReadsFieldsAndTopics()
{
    const QJsonObject flat{
        {QStringLiteral("Text"), QStringLiteral("Qt Creator")},
        {QStringLiteral("FirstURL"), QStringLiteral("https://ru.wikipedia.org/wiki/Qt_Creator")}};
    // Вторая форма RelatedTopics — группа с вложенным Topics.
    const QJsonObject nested{{QStringLiteral("Text"), QStringLiteral("QML")},
                             {QStringLiteral("FirstURL"), QStringLiteral("https://doc.qt.io/qml")}};
    const QJsonObject group{{QStringLiteral("Topics"), QJsonArray{nested}}};

    const QJsonObject root{
        {QStringLiteral("Heading"), QStringLiteral("Qt")},
        {QStringLiteral("AbstractText"), QStringLiteral("Кроссплатформенный фреймворк.")},
        {QStringLiteral("AbstractURL"), QStringLiteral("https://ru.wikipedia.org/wiki/Qt")},
        {QStringLiteral("RelatedTopics"), QJsonArray{flat, group}}};
    const QString text = WebTools::formatAnswer(QStringLiteral("qt"), root);
    QVERIFY(text.contains(QStringLiteral("тема: Qt")));
    QVERIFY(text.contains(QStringLiteral("кратко: Кроссплатформенный фреймворк.")));
    QVERIFY(text.contains(QStringLiteral("источник: https://ru.wikipedia.org/wiki/Qt")));
    QVERIFY(text.contains(QStringLiteral("Qt Creator")));
    QVERIFY(text.contains(QStringLiteral("QML — https://doc.qt.io/qml")));
}


// Живой прогон сети: без CHUI_WEB_LIVE=1 проверок нет — ctest не должен
// ходить в интернет по умолчанию. Печатает факты (сжатие, кодировка,
// сколько текста в простыне), а утверждает только то, что ломаться не должно.
void TestWebTools::livePages()
{
    if (!qEnvironmentVariableIsSet("CHUI_WEB_LIVE"))
        QSKIP("живой прогон выключен: нужен CHUI_WEB_LIVE=1");

    // 1. Сжатие. Qt сам просит gzip и, если распаковывает, тело больше
    // Content-Length — именно это и проверяется: если распаковки нет, модель
    // получит бинарь вместо текста.
    const LivePage plain = fetchLive(QStringLiteral("https://example.com/"));
    QVERIFY2(plain.error.isEmpty(), qPrintable(plain.error));
    QCOMPARE(plain.status, 200);
    const QString example = WebTools::pageText(plain.body, plain.contentType);
    qInfo("[INFO] WEB live=example.com encoding=%s declared=%lld body=%d text=%d ms=%lld",
          plain.encoding.constData(), plain.declared, int(plain.body.size()), int(example.size()),
          qint64(plain.ms));
    // Текст, а не вёрстка и не бинарь: содержимое example.com менялось
    // (было «Example Domain», стало «This domain is for use in documentation
    // examples…»), поэтому проверка — про форму, а не про слова.
    QVERIFY2(example.size() > 50, qPrintable(example.left(200)));
    QVERIFY(!example.contains(QLatin1Char('<')));
    QVERIFY(!example.contains(QChar(0xFFFD)));

    // 2. Кодировка из заголовка сервера: lib.ru отдаёт koi8-r без <meta>.
    // До таблицы в WebTools из 7764 символов текста 4746 были заменителями
    // (61%) — теперь кириллица читается. Проверка ровно в этом: нуль замен.
    const LivePage legacy = fetchLive(QStringLiteral("http://www.lib.ru/"));
    if (legacy.error.isEmpty()) {
        const QString legacyText = WebTools::pageText(legacy.body, legacy.contentType);
        const int replaced = legacyText.count(QChar(0xFFFD));
        qInfo("[INFO] WEB live=lib.ru тип=%s text=%d замен=%d", qPrintable(legacy.contentType),
              int(legacyText.size()), replaced);
        QVERIFY(!legacyText.isEmpty());
        QCOMPARE(replaced, 0);
    } else {
        qInfo("[INFO] WEB live=lib.ru недоступен: %s", qPrintable(legacy.error));
    }

    // 3. Страница-простыня: HTML много, текста мало — проверяем, что модель
    // получит осмысленный остаток, а не вёрстку.
    const LivePage heavy = fetchLive(QStringLiteral("https://react.dev/"));
    if (heavy.error.isEmpty()) {
        const QString text = WebTools::pageText(heavy.body, heavy.contentType);
        const QString clipped =
            WebTools::formatPage(QUrl(QStringLiteral("https://react.dev/")), heavy.status,
                                 heavy.contentType, heavy.body.size(), false, text);
        qInfo("[INFO] WEB live=react.dev body=%d text=%d вывод=%d ms=%lld", int(heavy.body.size()),
              int(text.size()), int(clipped.size()), qint64(heavy.ms));
        QVERIFY(!text.isEmpty());
        // Бюджет хода 45 с. Утверждение слабое намеренно: сеть в среде
        // быстрая, и «успели за 20 с» не значит «успеем на медленном канале»,
        // зато видно цифру, а не ощущение.
        QVERIFY(heavy.ms < WebTools::kFetchTimeoutMs);
        // Тегов вёрстки нет, но «</div>» в тексте бывает законно: на react.dev
        // это примеры кода, раскодированные из &lt;/div&gt;. Поэтому утверждение
        // — про шапку и потолок, а не про угловые скобки.
        QVERIFY(clipped.contains(QStringLiteral("url: https://react.dev/")));
        // Шапка не должна съедать потолок: текст — по kFetchTextLimit.
        QVERIFY(clipped.size() <= WebTools::kFetchTextLimit + 400);
    } else {
        qInfo("[INFO] WEB live=react.dev недоступен: %s", qPrintable(heavy.error));
    }

    // 4. Большая страница: тело режется на 512 КБ в ChatController, но время
    // до последнего байта — именно оно решает, хватает ли бюджета хода.
    const LivePage big = fetchLive(QStringLiteral("https://www.kp.ru/"));
    qInfo("[INFO] WEB live=kp.ru body=%d ms=%lld ошибка=%s", int(big.body.size()), qint64(big.ms),
          big.error.isEmpty() ? "нет" : qPrintable(big.error));
    if (big.error.isEmpty())
        QVERIFY(big.ms < WebTools::kFetchTimeoutMs);
}


class TestToolSchema : public QObject
{
    Q_OBJECT

private slots:
    void accessGatesWriteTools();
    void everyToolHasNameArgsAndOneLine();
    void schemaAndRulesFitBudget();
    void scopeDropsUnneededTools();
};

void TestToolSchema::accessGatesWriteTools()
{
    const QStringList full = toolNames(ToolSchema::definitions(QStringLiteral("full")));
    const QStringList ask = toolNames(ToolSchema::definitions(QStringLiteral("ask")));
    // Чтение и вопрос — при любом доступе; правка и запуск команд — только полные.
    // find_references, call_hierarchy и diagnostics здесь же: первые два только
    // спрашивают сервер и читают строки, третий читает уже пришедшую модель.
    for (const QString &name :
         {QStringLiteral("list_dir"), QStringLiteral("read_file"), QStringLiteral("file_skeleton"),
          QStringLiteral("search_text"), QStringLiteral("read_files"),
          QStringLiteral("find_references"), QStringLiteral("call_hierarchy"),
          QStringLiteral("diagnostics"), QStringLiteral("test_command"), QStringLiteral("git_diff"),
          QStringLiteral("ask_user")}) {
        QVERIFY2(full.contains(name), qPrintable(name));
        QVERIFY2(ask.contains(name), qPrintable(name));
    }
    // Сеть — тоже только при полном доступе: вопрос и адрес уходят наружу.
    for (const QString &name :
         {QStringLiteral("edit_file"), QStringLiteral("write_file"), QStringLiteral("delete_file"),
          QStringLiteral("move_file"), QStringLiteral("run_command"), QStringLiteral("code_action"),
          QStringLiteral("web_fetch"), QStringLiteral("web_answer")}) {
        QVERIFY2(full.contains(name), qPrintable(name));
        QVERIFY2(!ask.contains(name), qPrintable(name));
    }
}

// Правила держатся одним блоком в system: в схеме остаются имена и аргументы,
// поэтому описание каждого инструмента — одна короткая строка.
void TestToolSchema::everyToolHasNameArgsAndOneLine()
{
    for (const QString &access : {QStringLiteral("full"), QStringLiteral("ask")}) {
        const QJsonArray schema = ToolSchema::definitions(access);
        QVERIFY(!schema.isEmpty());
        for (const QJsonValue &value : schema) {
            const QJsonObject entry = value.toObject();
            const QJsonObject function = entry.value(QStringLiteral("function")).toObject();
            const QString name = function.value(QStringLiteral("name")).toString();
            const QString description = function.value(QStringLiteral("description")).toString();
            QVERIFY2(!name.isEmpty(), "у инструмента нет имени");
            QVERIFY2(!description.isEmpty(), qPrintable(name));
            QVERIFY2(description.size() <= 110,
                     qPrintable(QStringLiteral("%1: описание %2 символов — это уже правило, "
                                               "ему место в ToolSchema::rules()")
                                    .arg(name)
                                    .arg(description.size())));
            // Аргументы: описан каждый и требуется только описанный.
            const QJsonObject parameters = function.value(QStringLiteral("parameters")).toObject();
            QCOMPARE(parameters.value(QStringLiteral("type")).toString(), QStringLiteral("object"));
            const QJsonObject properties =
                parameters.value(QStringLiteral("properties")).toObject();
            const QJsonArray required = parameters.value(QStringLiteral("required")).toArray();
            for (const QJsonValue &argument : required)
                QVERIFY2(properties.contains(argument.toString()), qPrintable(name));
        }
    }
}

// Потолки из замера: 17 инструментов — схема 1556, правила 329, вместе 1885.
// Последнее поднятие — code_action (семнадцатый: быстрые правки к диагностике
// силами сервера, без угадывания по тексту ошибки); до него было
// 1428 + 329 = 1757 на шестнадцати (rename_symbol).
// Прежняя история: схема 13 инструментов — 1132 токена, правила — 257
// (оценка откалибрована по cl100k/o200k — см. ChatUsage.cpp). Правила едут
// в system на каждом шаге цикла, поэтому их цена и мерится отдельно.
// Запас у потолков небольшой намеренно: рост описаний — повод пересмотреть
// текст, а не повод поднять цифру в тесте. Поднятия: два сетевых инструмента
// (web_fetch/web_answer), затем find_references (четырнадцатый инструмент:
// позиция спрашивается у сервера, а не по тексту) и diagnostics (пятнадцатый:
// срез готовой модели плюс одно предложение правила про «после правки сначала
// диагностика») — у остальных описания не выросли. Дальше то же правило назвало
// и test_command (329 → 334): диагностика без теста оставляла «готово»
// непроверенным. find_symbol (девятнадцатый) уместился без поднятия потолка:
// описания соседних инструментов сжаты на ту же величину (1658 → 1649).
// Последнее поднятие (1649 + 334 → 1696 + 371) — адрес правки символом и
// номерами строк: четыре свойства и одно правило про выбор адреса. Фильтр
// test_command (suite + function) уместился без поднятия: два свойства схемы
// окупились хвостом «проекта» у pathProperty и тройкой описаний (1696 → 1675).
// Поднятие до 1797 + 405 = 2202 — delete_file и move_file (пятнадцатый и
// шестнадцатый в схеме: файл убрать и перенести было нечем — только
// run_command, которого в режиме «Спрашивать» нет вовсе) плюс одна фраза
// правила про них. Описания короткие намеренно, но откат назван в обоих: это
// не подробность, а то, ради чего модель их и выберет.
void TestToolSchema::schemaAndRulesFitBudget()
{
    const QJsonArray full = ToolSchema::definitions(QStringLiteral("full"));
    const QString rules = ToolSchema::rules(QStringLiteral("full"));
    const int tokens = schemaTokens(full);
    const int ruleTokens = ChatUsage::estimateTokens(rules);
    qInfo("[INFO] SCHEMA tools=%d tokens≈%d rules≈%d together≈%d", int(full.size()), tokens,
          ruleTokens, tokens + ruleTokens);
    // Число инструментов проверяется отдельно от суммы токенов: потолок ловит
    // рост описаний, но молча пропускает исчезнувший или добавленный инструмент,
    // если соседние описания сжались на ту же цену. Цифра здесь — утверждение
    // о схеме, а не замер (замер печатает qInfo выше).
    QCOMPARE(full.size(), 22);
    QVERIFY(!rules.isEmpty());
    QVERIFY(tokens > 0);
    // Цифры — замер по 22 инструментам: 1909 + 459 = 2368. Последнее поднятие
    // (+112 и +54) — browser: одно имя, четыре свойства и одно правило выбора
    // «браузер только когда нужен клик или JS». Это умение, которого не было
    // (web_fetch берёт текст и всё), и цена у него честная.
    // До него — замер по 21 инструменту: 1797 + 405 = 2202. Прошлое поднятие —
    // структурная адресация правки (symbol/body, start_line/end_line): это
    // новое умение, а не расписанное описание, и оно убирает из шага агента
    // копирование find целиком. Новые два инструмента — тоже умение (файл
    // убрать и перенести), и цена у них честная: два имени, три свойства и одна
    // фраза правила.
    QVERIFY2(tokens <= 1910, qPrintable(QStringLiteral("схема %1 токенов").arg(tokens)));
    QVERIFY2(ruleTokens <= 460, qPrintable(QStringLiteral("правила %1 токенов").arg(ruleTokens)));
    QVERIFY2(tokens + ruleTokens <= 2370,
             qPrintable(QStringLiteral("вместе %1 токенов").arg(tokens + ruleTokens)));

    // Доступ без правки — схема короче: описаний записи в ней нет.
    const int askTokens = schemaTokens(ToolSchema::definitions(QStringLiteral("ask")));
    QVERIFY(askTokens < tokens);
    QVERIFY(!ToolSchema::rules(QStringLiteral("ask")).isEmpty());

    // Режим подтверждения объявляет ту же схему, что полный доступ: разрешение
    // на вызов спрашивает контроллер, а не схема (TASKS.md, P2.6). Правила у
    // него длиннее ровно на одну фразу — про паузу и отказ.
    QCOMPARE(toolNames(ToolSchema::definitions(QStringLiteral("confirm"))), toolNames(full));
    const QString confirmRules = ToolSchema::rules(QStringLiteral("confirm"));
    QVERIFY2(confirmRules.contains(QStringLiteral("подтверждени")), qPrintable(confirmRules));
    QVERIFY(!ToolSchema::rules(QStringLiteral("full")).contains(QStringLiteral("подтверждени")));
}

// Род задачи, названный человеком командой композера, режет и схему, и правила:
// /explain и /review не правят файлы, /plan не запускает команд, /tests не ходит
// в сеть. Без команды (или с чужой) схема полная: род задачи не угадывается по
// тексту запроса — неполная схема на неверной догадке дороже экономии.
void TestToolSchema::scopeDropsUnneededTools()
{
    const QJsonArray full = ToolSchema::definitions(QStringLiteral("full"));
    const int fullTokens = schemaTokens(full);
    const QStringList fullNames = toolNames(full);
    // Команды нет или она не из списка композера — ровно та же схема.
    QCOMPARE(toolNames(ToolSchema::definitions(QStringLiteral("full"))), fullNames);
    QCOMPARE(toolNames(ToolSchema::definitions(QStringLiteral("full"), QStringLiteral("/nope"))),
             fullNames);
    QCOMPARE(ToolSchema::rules(QStringLiteral("full"), QStringLiteral("/nope")),
             ToolSchema::rules(QStringLiteral("full")));

    // Чтение, символы, вопрос и сеть остаются: объяснение их не меняет.
    const QStringList readTools = {
        QStringLiteral("list_dir"),      QStringLiteral("read_file"),
        QStringLiteral("file_skeleton"), QStringLiteral("search_text"),
        QStringLiteral("read_files"),    QStringLiteral("find_references"),
        QStringLiteral("find_symbol"),   QStringLiteral("call_hierarchy"),
        QStringLiteral("diagnostics"),   QStringLiteral("ask_user"),
        QStringLiteral("web_fetch"),     QStringLiteral("web_answer"),
        QStringLiteral("browser")};
    // Запись, команды и дифф — в этих родах задачи не нужны.
    const QStringList writeTools = {QStringLiteral("edit_file"),     QStringLiteral("write_file"),
                                    QStringLiteral("delete_file"),   QStringLiteral("move_file"),
                                    QStringLiteral("rename_symbol"), QStringLiteral("code_action"),
                                    QStringLiteral("run_command"),   QStringLiteral("test_command"),
                                    QStringLiteral("git_diff")};
    for (const QString &scope :
         {QStringLiteral("/explain"), QStringLiteral("/review"), QStringLiteral("/plan")}) {
        const QJsonArray schema = ToolSchema::definitions(QStringLiteral("full"), scope);
        const QStringList names = toolNames(schema);
        // Ровно тринадцать: подмножество проверяется списком имён ниже, а число
        // ловит то, чего в списках нет, — новый инструмент, забывший про род
        // задачи и потому попавший в /explain.
        QCOMPARE(names.size(), 13);
        for (const QString &name : readTools)
            QVERIFY2(names.contains(name), qPrintable(scope + QLatin1Char(' ') + name));
        for (const QString &name : writeTools)
            QVERIFY2(!names.contains(name), qPrintable(scope + QLatin1Char(' ') + name));
        const int tokens = schemaTokens(schema);
        QVERIFY2(tokens < fullTokens, qPrintable(scope));
        // Той же линейкой, что и весь бюджет (ChatUsage): выигрыш виден цифрой.
        qInfo("[INFO] SCHEMA scope=%s tools=%d tokens≈%d full≈%d win≈%d", qUtf8Printable(scope),
              int(schema.size()), tokens, fullTokens, fullTokens - tokens);
        // Правила режутся тем же родом задачи: про edit_file и сеть там нечего
        // повторять на каждом шаге.
        const QString scopedRules = ToolSchema::rules(QStringLiteral("full"), scope);
        QVERIFY(ChatUsage::estimateTokens(scopedRules) <
                ChatUsage::estimateTokens(ToolSchema::rules(QStringLiteral("full"))));
    }

    // /tests — другое подмножество: тесты пишутся по коду проекта, поэтому
    // запись, команды и правка остаются, а сеть уходит.
    const QJsonArray tests =
        ToolSchema::definitions(QStringLiteral("full"), QStringLiteral("/tests"));
    const QStringList testsNames = toolNames(tests);
    for (const QString &name : {QStringLiteral("edit_file"), QStringLiteral("test_command"),
                                QStringLiteral("run_command"), QStringLiteral("code_action")})
        QVERIFY2(testsNames.contains(name), qPrintable(name));
    for (const QString &name :
         {QStringLiteral("web_fetch"), QStringLiteral("web_answer"), QStringLiteral("browser")})
        QVERIFY2(!testsNames.contains(name), qPrintable(name));

    // /fix — весь набор: и чтение, и правка, и сеть, и правила целиком.
    QCOMPARE(toolNames(ToolSchema::definitions(QStringLiteral("full"), QStringLiteral("/fix"))),
             fullNames);
    QCOMPARE(ToolSchema::rules(QStringLiteral("full"), QStringLiteral("/fix")),
             ToolSchema::rules(QStringLiteral("full")));
}

// Оценка токенов — без токенизатора, но по его арифметике: считается по
// сериям символов, веса откалиброваны по cl100k_base и o200k_base на текстах
// проекта (как — в ChatUsage.cpp). Здесь живые замеры этих токенизаторов:
// если правка эвристики уведёт её от них, тест это покажет.
void TestUsage::estimateRoughly()
{
    QCOMPARE(ChatUsage::estimateTokens(QString()), 0);
    QCOMPARE(ChatUsage::estimateTokens(QStringLiteral("abcd")), 1);
    QCOMPARE(ChatUsage::estimateTokens(QStringLiteral("абвг")), 2);

    // Строка кода: cl100k и o200k дают одинаковые 15 токенов.
    QCOMPARE(ChatUsage::estimateTokens(QStringLiteral("if (a && b) { x[i] = 42; } ")), 13);
    // Смесь кода и русского комментария: 38 токенов у cl100k, 31 у o200k —
    // разброс между токенизаторами сам по себе ±15% (кириллица у них разной
    // длины), поэтому здесь проверяется порядок, а не точность до токена.
    const QString mixed = QStringLiteral("// Пересобрать дерево подсветки от правки, а не с нуля\n"
                                         "void Ast::Tokens::rebuild(const Edit &edit);\n");
    const int mixedTokens = ChatUsage::estimateTokens(mixed);
    QVERIFY2(mixedTokens >= 28 && mixedTokens <= 36, qPrintable(QString::number(mixedTokens)));

    // Серия из одного и того же символа — не слово, а данные (padding,
    // разделитель, хвост base64): токен покрывает 8 символов латиницы, 3 цифры,
    // 1 кириллицы, до 64 — пунктуации. Живой замер DeepSeek: 4000 'x' — 501,
    // 4000 'я' — 3996, 1000 '7' — 334, 1000 '=' — 17. Слово-линейка давала
    // 591, 1229, 153 и 52: первое и четвёртое завышали (на файле из повторов
    // сжатие срабатывало раньше срока), а кириллица с цифрами занижали втрое —
    // вот это была сторона, на которой сервер отвечает 400.
    const int ascii = ChatUsage::estimateTokens(QString(4000, QLatin1Char('x')));
    QVERIFY2(ascii >= 495 && ascii <= 525, qPrintable(QString::number(ascii)));
    const int cyrillic = ChatUsage::estimateTokens(QString(4000, QChar(0x044F)));
    QVERIFY2(cyrillic >= 3950 && cyrillic <= 4150, qPrintable(QString::number(cyrillic)));
    QVERIFY(cyrillic > ascii);
    const int digits = ChatUsage::estimateTokens(QString(1000, QLatin1Char('7')));
    QVERIFY2(digits >= 320 && digits <= 350, qPrintable(QString::number(digits)));
    const int dashes = ChatUsage::estimateTokens(QString(1000, QLatin1Char('=')));
    QVERIFY2(dashes >= 14 && dashes <= 20, qPrintable(QString::number(dashes)));

    // Короткая серия — это `aa`, `--` и `####`: она считается как слово, иначе
    // четыре одинаковых символа стоили бы ноль токенов.
    QCOMPARE(ChatUsage::estimateTokens(QString(4, QLatin1Char('a'))), 1);
    QCOMPARE(ChatUsage::estimateTokens(QString(8, QLatin1Char('#'))), 1);
}

void TestUsage::turnAddsUpBySteps()
{
    ChatUsage::Usage turn;
    turn += ChatUsage::parse(
        QJsonDocument::fromJson(R"({ "prompt_tokens": 1000, "completion_tokens": 200 })").object());
    turn += ChatUsage::parse(QJsonDocument::fromJson(
                                 R"({ "prompt_tokens": 1300, "completion_tokens": 90,
             "prompt_cache_hit_tokens": 1000 })")
                                 .object());
    QCOMPARE(turn.total(), 2590);
    QCOMPARE(turn.cached, 1000);
}

void TestUsage::turnFormat()
{
    ChatUsage::Usage turn;
    turn.prompt = 4200;
    turn.completion = 380;
    turn.cached = 3600;
    QCOMPARE(ChatUsage::formatTurn(turn, 0),
             QStringLiteral("ход: 4580 ток. (4200 → 380 · из кэша 3600)"));
    // Оценка вложений не суммируется с usage: серверный prompt её уже включает.
    QCOMPARE(ChatUsage::formatTurn(turn, 170),
             QStringLiteral("ход: 4580 ток. (4200 → 380 · из кэша 3600) · вложения ≈ 170"));
    QCOMPARE(ChatUsage::formatTurn(ChatUsage::Usage(), 170), QStringLiteral("вложения ≈ 170 ток."));
    // Размышления — часть completion, показываем отдельно, в сумму не добавляем.
    ChatUsage::Usage reasoning;
    reasoning.prompt = 100;
    reasoning.completion = 500;
    reasoning.reasoning = 400;
    QCOMPARE(ChatUsage::formatTurn(reasoning, 0),
             QStringLiteral("ход: 600 ток. (100 → 500 · размышления 400)"));
}

void TestUsage::stepFormat()
{
    ChatUsage::Usage step;
    step.prompt = 1200;
    step.completion = 300;
    QCOMPARE(ChatUsage::formatStep(2, step), QStringLiteral("шаг 2 · 1500 ток. (1200 → 300)"));
    step = ChatUsage::Usage();
    step.prompt = 812;
    step.completion = 64;
    QCOMPARE(ChatUsage::formatStep(7, step), QStringLiteral("шаг 7 · 876 ток. (812 → 64)"));
}

// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestToolSchema(int argc, char **argv)
{
    TestToolSchema test;
    return QTest::qExec(&test, argc, argv);
}

int runTestUsage(int argc, char **argv)
{
    TestUsage test;
    return QTest::qExec(&test, argc, argv);
}

int runTestAiBalance(int argc, char **argv)
{
    TestAiBalance test;
    return QTest::qExec(&test, argc, argv);
}

int runTestModelCaps(int argc, char **argv)
{
    TestModelCaps test;
    return QTest::qExec(&test, argc, argv);
}

int runTestContextBudget(int argc, char **argv)
{
    TestContextBudget test;
    return QTest::qExec(&test, argc, argv);
}

int runTestWebTools(int argc, char **argv)
{
    TestWebTools test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "AiTests.moc"
