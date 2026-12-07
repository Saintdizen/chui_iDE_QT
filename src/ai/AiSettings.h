#pragma once

// AiSettings — настройки AI-провайдера, которые переживают перезапуск.
// Лежат в отдельном ini (QStandardPaths::AppConfigLocation/ai.ini), а не в
// репозитории: ключ доступа — секрет, поэтому файл пишется с правами 0600.
// Окружение остаётся запасным путём: env важнее файла только если файл пуст.
#include <QString>
#include <QStringList>

struct AiSettings
{
    QString apiKey;
    QString baseUrl;
    QString model;
    int maxTokens = 0;       // 0 — не отправлять, действует дефолт сервиса
    double temperature = -1;  // <0 — не отправлять (размышляющая модель параметр игнорирует)

    // Пилюли композера. Канонические значения, всё прочее подменяется дефолтом.
    QString mode = QStringLiteral("ask");     // ask | agent | plan
    QString access = QStringLiteral("ask");   // ask | full
    QString effort = QStringLiteral("auto");  // auto | low | medium | high
    // Плотность ленты чата: compact | balanced | detailed. Живёт в модели,
    // а не в QML: от неё зависят и делегаты, и то, как раскрываются карточки.
    QString density = QStringLiteral("balanced");
    // Понимает ли модель картинки (vision). По id не угадывается: сервер без
    // поддержки изображений отвечает 400 на часть image_url, а локальная
    // llava — понимает. Флаг подставляется из ответа /models, если сервер
    // сообщает возможности модели (см. ModelCaps); ручной выбор человека
    // главнее: visionManual = true — и сервер флаг больше не перекрывает.
    bool vision = false;
    bool visionManual = false;
    // Модель, с которой человек включил размышления: «снял размышления» должен
    // вести туда, откуда пришёл, а не в первый не-reasoning id из списка
    // (раньше была именно эта потеря — с qwen2.5-coder:32b на deepseek-flash).
    QString prevModel;

    static QString normalizeMode(const QString &value);
    static QString normalizeAccess(const QString &value);
    static QString normalizeEffort(const QString &value);
    static QString normalizeDensity(const QString &value);
    // Бюджет ответа под выбранную глубину; 0 — брать maxTokens из конфига.
    // Отдельного параметра «силы размышлений» у провайдеров нет: уровень
    // включает думающую модель (isReasoningModel) и задаёт ей бюджет.
    // effortTokensFor — та же таблица по строке уровня: и интерфейсу, и
    // окружению нужны цифры без созданного объекта настроек.
    static int effortTokensFor(const QString &effort);
    int effortTokens() const;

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
    static bool supportsReasoning(const QStringList &known = knownModels());


    static QString filePath();
    static AiSettings load();
    void save() const;

    static AiSettings fromEnvironment();

    bool reasoning() const { return isReasoningModel(model); }
    // true — переключили модель на подходящую; false — в known такой нет.
    bool setReasoning(bool on, const QStringList &known = knownModels());

    // Своя база (Ollama, llama.cpp, прокси) — ключ не обязателен.
    bool isCustomBase() const { return baseUrl != QLatin1String(kDefaultBaseUrl); }
};
