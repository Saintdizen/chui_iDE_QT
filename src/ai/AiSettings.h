#pragma once

// AiSettings — настройки AI-провайдера, которые переживают перезапуск.
// Лежат в отдельном ini (QStandardPaths::AppConfigLocation/ai.ini), а не в
// репозитории: ключ доступа — секрет, поэтому файл пишется с правами 0600.
// Окружение остаётся запасным путём: env важнее файла только если файл пуст.
#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

struct AiSettings
{
    // Именованный набор хода (TASKS.md: «Пресеты хода»): одна пилюля композера
    // переключает режим, доступ, модель, уровень и плотность сразу. Модель
    // входит в набор — решено так: пресет «агент на глубокой модели» иначе
    // пришлось бы собирать из двух мест, а именно это он и экономит.
    struct Preset
    {
        QString name;
        QString mode;
        QString access;
        QString model;
        QString effort;
        QString density;
        // Готовая подпись для меню и настроек: «agent · full · deepseek-v4-pro · high».
        QString summary() const;
    };

    // Профиль провайдера (TASKS.md, P2.6): ключ, база и модель вместе. Пресет
    // хода этого не решает — он про то, как модель работает, а профиль про то,
    // к кому идти: «DeepSeek ↔ Ollama» переключается одним пунктом, а не
    // правкой базы руками. Лежит в том же ai.ini и с теми же правами (0600):
    // ключ остаётся секретом и в подписи профиля не появляется.
    struct Profile
    {
        QString name;
        QString baseUrl;
        QString apiKey;
        QString model;
        // Свой заголовок авторизации вместо «Authorization: Bearer» (TASKS.md,
        // волна 3): шлюзы и корпоративные прокси просят `X-Api-Key` или
        // `Authorization: Token …`. Пустое имя — Authorization, пустой префикс —
        // ключ без префикса; умолчания те же, что у основных настроек.
        QString authHeader;
        QString authPrefix = QStringLiteral("Bearer ");
        // Признаки модели, которые объявляет профиль (TASKS.md, P6): понимает ли
        // картинки, умеет ли звать инструменты, потолки входа и выхода. По ним
        // палитра решает, что предлагать, а бюджет — сколько просить. Потолок
        // 0 — «не объявлено»: тогда решают ответ /models и таблица моделей.
        bool vision = false;
        bool visionManual = false;
        bool tools = true;
        int maxInput = 0;
        int maxOutput = 0;
        // Хост для подписи: по полному адресу профили не отличить друг от
        // друга, а ключ в подпись не идёт никогда — её видно на скриншоте.
        QString host() const;
        // «api.deepseek.com · deepseek-flash» — что переключит этот профиль.
        QString summary() const;
    };

    QString apiKey;
    QString baseUrl;
    // Адрес, который не принят (http на чужую машину), — сырым текстом, чтобы
    // окно сказало человеку, почему базы нет. В файл не пишется и в запросы не
    // идёт: baseUrl в этом случае пуст.
    QString refusedBaseUrl;
    QString model;
    // Заголовок авторизации: имя и префикс перед ключом. Пустое имя —
    // «Authorization», поэтому старые файлы и профили читаются как раньше.
    // Имя и префикс — часть профиля: переключение профиля меняет и их.
    QString authHeader;
    QString authPrefix = QStringLiteral("Bearer ");
    // Что реально уходит в запрос: имя заголовка и его значение. Одно место
    // на все запросы (чат, /models, остаток, сжатие, ghost-text), иначе
    // «свой заголовок» работал бы только в половине из них.
    QByteArray authHeaderName() const;
    QByteArray authHeaderValue() const;
    int maxTokens = 0; // 0 — не отправлять, действует дефолт сервиса
    double temperature = -1; // <0 — не отправлять (размышляющая модель параметр игнорирует)

    // Пилюли композера. Канонические значения, всё прочее подменяется дефолтом.
    QString mode = QStringLiteral("ask"); // ask | agent | plan
    // ask | confirm | full. ask — правки, команды и сеть недоступны вовсе;
    // confirm — те же инструменты объявлены, но каждый вызов, который пишет
    // файл, запускает команду или идёт в сеть, ждёт разрешения человека;
    // full — выполняется сразу (TASKS.md, P2.6).
    QString access = QStringLiteral("ask");
    QString effort = QStringLiteral("auto"); // auto | low | medium | high
    // Плотность ленты чата: compact | balanced | detailed. Живёт в модели,
    // а не в QML: от неё зависит и вид строк ленты, и то, как раскрываются карточки.
    QString density = QStringLiteral("balanced");
    // Группировка карточек вызовов в шаге (TASKS.md, P6): off — каждая
    // карточка отдельно, withThinking — сворачивать только в шагах с
    // размышлениями, always — сворачивать всегда. Рассуждения при этом
    // остаются своим разделом: группа их не глотает.
    QString stepGrouping = QStringLiteral("off");
    // Понимает ли модель картинки (vision). По id не угадывается: сервер без
    // поддержки изображений отвечает 400 на часть image_url, а локальная
    // llava — понимает. Флаг подставляется из ответа /models, если сервер
    // сообщает возможности модели (см. ModelCaps); ручной выбор человека
    // главнее: visionManual = true — и сервер флаг больше не перекрывает.
    bool vision = false;
    bool visionManual = false;
    // Системное уведомление о конце хода и о вопросе ask_user (тихий сигнал,
    // когда окно не в фокусе). Включено по умолчанию: без этого о длинном ходе
    // в другом окне не узнать вовсе (TASKS.md).
    bool notify = true;
    // Инструменты, выключенные человеком (TASKS.md, волна 3): имя уходит из
    // схемы запроса и из списка в настройках, а вызов отвергается словами.
    // Список, а не галочки на каждый: выключенный инструмент — редкость, и
    // пустой список — обычное состояние.
    QStringList disabledTools;
    // Модель, с которой человек включил размышления: «снял размышления» должен
    // вести туда, откуда пришёл, а не в первый не-reasoning id из списка
    // (раньше была именно эта потеря — с qwen2.5-coder:32b на deepseek-flash).
    QString prevModel;
    // Пресеты хода и имя выбранного (пусто — набор собран руками). Живут
    // в ai.ini рядом с остальными настройками: пресет — это не состояние
    // хода, а привычка человека.
    QList<Preset> presets;
    QString preset;
    // Профили провайдеров и имя выбранного (пусто — ключ, база и модель
    // собраны руками). Пресет и профиль независимы: первый — про ход, второй —
    // про сервер, поэтому оба имени живут в файле рядом.
    QList<Profile> profiles;
    QString profile;

    // Пресет по имени (nullptr — нет такого).
    const Preset *presetByName(const QString &name) const;
    // Профиль по имени (nullptr — нет такого). Сравнение без учёта регистра:
    // имя набирают руками, и «deepseek» вместо «DeepSeek» — не другой сервер.
    const Profile *profileByName(const QString &name) const;
    // Признаки модели у активного профиля (TASKS.md, P6): потолок входа (окно
    // контекста) и потолок выхода, 0 — не объявлено; разрешён ли вызов
    // инструментов. Объявляет только профиль: у «своих настроек» признаков нет,
    // и тогда всё решают ответ /models и таблица известных моделей.
    int profileMaxInput() const;
    int profileMaxOutput() const;
    bool profileAllowsTools() const;
    // Адрес базы без хвостовых пробелов и косой черты: «…/v1/» и «…/v1» —
    // один сервер, а «//models» из второго — уже нет (эта же правка в load).
    // Схема — только https: ключ API уходит в каждом запросе. Исключение —
    // http на localhost/127.0.0.1/::1 (Ollama и подобные, наружу не уходит).
    // Неподходящий адрес — пустая строка: запрос с таким baseUrl не уйдёт.
    static QString normalizeBaseUrl(const QString &value);

    static QString normalizeMode(const QString &value);
    static QString normalizeAccess(const QString &value);
    static QString normalizeEffort(const QString &value);
    static QString normalizeDensity(const QString &value);
    // Группировка карточек вызовов шага: off | withThinking | always.
    static QString normalizeStepGrouping(const QString &value);
    // Бюджет ответа под выбранную глубину; 0 — брать maxTokens из конфига.
    // Это потолок, а не глубина: глубина у части провайдеров — отдельный
    // параметр reasoning_effort (см. effortParam).
    // effortTokensFor — та же таблица по строке уровня: и интерфейсу, и
    // окружению нужны цифры без созданного объекта настроек.
    static int effortTokensFor(const QString &effort);
    int effortTokens() const;

    // Уровень глубины в терминах сервера: ближайший из объявленных им же
    // (effort.supported_levels в /models). Пустая строка — не слать ничего:
    // уровень «Авто» или сервер про глубину молчит. Живой DeepSeek валидирует
    // параметр строго (none|minimal|low|medium|high|xhigh|ultra|max) и отвечает
    // 422 на чужое значение (проверено: reasoning_effort=banana), поэтому
    // подставляем только из его же списка; при равном расстоянии берём более
    // глубокий — «medium» на списке low/high/max становится high, а не low.
    static QString effortParam(const QString &effort, const QStringList &supported);

    // Режим «размышлений» у провайдеров кодируется именем модели: у DeepSeek
    // она присылает reasoning_content отдельным полем, у локальных серверов это
    // тоже *reason*/*think*. Id меняются на ходу (живой /models сейчас отдаёт
    // deepseek-flash и deepseek-v4-pro), поэтому kChatModel — только дефолт
    // для пустого конфига, а настоящий список приходит из GET /models.
    static constexpr auto kChatModel = "deepseek-flash";
    static constexpr auto kDefaultBaseUrl = "https://api.deepseek.com";

    // Запасной список на случай, если /models спросить не удалось.
    static QStringList knownModels();
    static bool isReasoningModel(const QString &name);
    // То же правило, но ответ /models главнее имени: caps — id -> думает ли
    // (см. ModelCaps::thinkingModels). Нет записи в карте — сервер промолчал,
    // и решает имя.
    static bool isReasoningModel(const QString &name, const QHash<QString, bool> &caps);
    static bool supportsReasoning(const QStringList &known = knownModels());
    static bool supportsReasoning(const QStringList &known, const QHash<QString, bool> &caps);


    static QString filePath();
    static AiSettings load();
    void save() const;

    static AiSettings fromEnvironment();

    bool reasoning() const { return isReasoningModel(model); }
    // Признак «думает» с поправкой на ответ сервера (/models).
    bool reasoning(const QHash<QString, bool> &caps) const { return isReasoningModel(model, caps); }
    // true — переключили модель на подходящую; false — в known такой нет.
    // caps — то, что сервер сказал о моделях (пусто — правило по имени).
    bool setReasoning(bool on, const QStringList &known = knownModels(),
                      const QHash<QString, bool> &caps = QHash<QString, bool>());

    // Своя база (Ollama, llama.cpp, прокси) — ключ не обязателен.
    bool isCustomBase() const { return baseUrl != QLatin1String(kDefaultBaseUrl); }
};
