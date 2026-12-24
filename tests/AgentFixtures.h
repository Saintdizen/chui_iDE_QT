// Общие заготовки проверок агента: ответы модели, вызовы инструментов,
// обвязка с временным проектом и своим ai.ini, помощники разбора ушедших
// запросов и настройки живого прогона. Вынесено из ChatAgentTests.cpp, чтобы
// проверки агента делились по файлам и не копировали обвязку.
//
// Функции inline и лежат в безымянном пространстве имён: каждый файл проверок
// получает свои копии без конфликтов на этапе сборки, а имена остаются
// короткими — вызовы в тестах не меняются.
#pragma once

#include "TestCommon.h"
#include "TestSupport.h"
#include "LspFixtures.h"

using namespace test_support;

namespace {

// Ответ сервера: текст и/или вызовы инструментов.
inline QString chatReply(const QString &content, const QJsonArray &calls = QJsonArray())
{
    QJsonObject message{{QStringLiteral("role"), QStringLiteral("assistant")},
                        {QStringLiteral("content"), content}};
    if (!calls.isEmpty())
        message.insert(QStringLiteral("tool_calls"), calls);
    const QJsonObject root{
        {QStringLiteral("choices"), QJsonArray{QJsonObject{{QStringLiteral("message"), message}}}},
        {QStringLiteral("usage"), QJsonObject{{QStringLiteral("prompt_tokens"), 100},
                                              {QStringLiteral("completion_tokens"), 10}}}};
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
}

inline QJsonObject toolCall(const QString &id, const QString &name, const QJsonObject &arguments)
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"), QJsonObject{{QStringLiteral("name"), name},
                                                 {QStringLiteral("arguments"),
                                                  QString::fromUtf8(QJsonDocument(arguments).toJson(
                                                      QJsonDocument::Compact))}}}};
}

// Ответ модели с размышлениями: reasoning_content приходит вместе с ответом
// или вызовом — так же, как у размышляющих моделей.
inline QString chatReplyThinking(const QString &thinking, const QString &content,
                                 const QJsonArray &calls = QJsonArray())
{
    QJsonObject message{{QStringLiteral("role"), QStringLiteral("assistant")},
                        {QStringLiteral("content"), content},
                        {QStringLiteral("reasoning_content"), thinking}};
    if (!calls.isEmpty())
        message.insert(QStringLiteral("tool_calls"), calls);
    const QJsonObject root{
        {QStringLiteral("choices"), QJsonArray{QJsonObject{{QStringLiteral("message"), message}}}},
        {QStringLiteral("usage"), QJsonObject{{QStringLiteral("prompt_tokens"), 100},
                                              {QStringLiteral("completion_tokens"), 10}}}};
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
}

// Вызов ask_user в том виде, в каком его присылает модель.
inline QJsonObject askUserCall(const QString &question, const QStringList &options,
                               const QString &id = QStringLiteral("call_ask"))
{
    QJsonArray list;
    for (const QString &option : options)
        list.append(option);
    return toolCall(
        id, QStringLiteral("ask_user"),
        QJsonObject{{QStringLiteral("question"), question}, {QStringLiteral("options"), list}});
}

// Обвязка: свой корень «проекта», свой ai.ini (боевой ~/.config не трогаем)
// и подменённый транспорт.
struct ChatFixture
{
    QTemporaryDir project;
    QTemporaryDir config;
    FakeNetwork network;
    std::unique_ptr<ChatController> chat;

    // contextTokens — окно модели в токенах (CHUI_AI_CONTEXT_TOKENS): маленькое
    // окно позволяет проверить автосжатие на нескольких сообщениях.
    // fetchTimeoutSeconds — таймаут сети (CHUI_AI_FETCH_TIMEOUT): без него тест
    // таймаута шёл бы настоящие двадцать секунд. webCalls — бюджет сети на ход
    // (CHUI_AI_WEB_CALLS), webSeconds — тот же бюджет в секундах
    // (CHUI_AI_WEB_SECONDS).
    explicit ChatFixture(const QByteArray &promptTimeoutSeconds = QByteArray(),
                         const QByteArray &contextTokens = QByteArray(),
                         const QByteArray &fetchTimeoutSeconds = QByteArray(),
                         const QByteArray &webCalls = QByteArray(),
                         const QByteArray &webSeconds = QByteArray())
    {
        qputenv("CHUI_AI_INI", QFile::encodeName(config.filePath(QStringLiteral("ai.ini"))));
        // Окружение не должно подсовывать ключ и базу помимо теста.
        qunsetenv("DEEPSEEK_API_KEY");
        qunsetenv("CHUI_AI_API_KEY");
        qunsetenv("OPENAI_API_KEY");
        qunsetenv("CHUI_AI_BASE_URL");
        if (promptTimeoutSeconds.isNull())
            qunsetenv("CHUI_AI_PROMPT_TIMEOUT");
        else
            qputenv("CHUI_AI_PROMPT_TIMEOUT", promptTimeoutSeconds);
        // Окно модели — из окружения, иначе осталось бы от предыдущего теста.
        if (contextTokens.isNull())
            qunsetenv("CHUI_AI_CONTEXT_TOKENS");
        else
            qputenv("CHUI_AI_CONTEXT_TOKENS", contextTokens);
        // Сеть: таймаут вызова и бюджет вызовов на ход — тоже из окружения.
        if (fetchTimeoutSeconds.isNull())
            qunsetenv("CHUI_AI_FETCH_TIMEOUT");
        else
            qputenv("CHUI_AI_FETCH_TIMEOUT", fetchTimeoutSeconds);
        if (webCalls.isNull())
            qunsetenv("CHUI_AI_WEB_CALLS");
        else
            qputenv("CHUI_AI_WEB_CALLS", webCalls);
        if (webSeconds.isNull())
            qunsetenv("CHUI_AI_WEB_SECONDS");
        else
            qputenv("CHUI_AI_WEB_SECONDS", webSeconds);

        chat = std::make_unique<ChatController>();
        chat->setTransport(&network);
        chat->applySettings(QStringLiteral("test-key"), QStringLiteral("http://127.0.0.1:9"),
                            QStringLiteral("test-model"), 0, -1);
        chat->setMode(QStringLiteral("agent"));
        chat->setAccess(QStringLiteral("full"));
        chat->setProjectRoot(project.path());
    }

    // Последняя карточка вопроса: в ленте их бывает несколько (ход за ходом).
    int promptRow() const
    {
        for (int row = chat->rowCount() - 1; row >= 0; --row) {
            if (chat->data(chat->index(row), ChatController::KindRole).toString() ==
                QLatin1String("prompt"))
                return row;
        }
        return -1;
    }

    QVariant role(int row, int role) const { return chat->data(chat->index(row), role); }

    QJsonObject lastRequest() const
    {
        return network.requests.isEmpty()
                   ? QJsonObject()
                   : QJsonDocument::fromJson(network.requests.last()).object();
    }

    // Сообщения истории последнего запроса — по ним видно, что ушло модели.
    QJsonArray lastMessages() const
    {
        return lastRequest().value(QStringLiteral("messages")).toArray();
    }
};

// Сообщение с ролью role и заданным полем: tool_call_id для tool, иначе content.
inline QJsonObject findMessage(const QJsonArray &messages, const QString &role, const QString &id)
{
    for (const QJsonValue &value : messages) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() != role)
            continue;
        if (id.isEmpty() || message.value(QStringLiteral("tool_call_id")).toString() == id)
            return message;
    }
    return {};
}

// Последняя карточка инструмента в ленте: имя, ok и текст — то, что увидели и
// человек, и модель.
inline int lastToolRow(const ChatController &chat)
{
    for (int row = chat.rowCount() - 1; row >= 0; --row) {
        if (chat.data(chat.index(row), ChatController::KindRole).toString() ==
            QLatin1String("tool"))
            return row;
    }
    return -1;
}

// Последняя карточка вопроса: живая модель может переспросить, и ответить за
// человека должен прогон, а не человек.
inline int promptRowOf(const ChatController &chat)
{
    for (int row = chat.rowCount() - 1; row >= 0; --row) {
        if (chat.data(chat.index(row), ChatController::KindRole).toString() ==
            QLatin1String("prompt"))
            return row;
    }
    return -1;
}

// Настройки живого прогона: сначала окружение (DEEPSEEK_API_KEY /
// CHUI_AI_API_KEY), потом боевой ai.ini приложения. Путь конфига QStandardPaths
// строит по имени приложения и организации, а тест называется иначе — на время
// чтения имя подменяется, иначе ключ искали бы в ~/.config/.../chui_ide_tests.
inline AiSettings liveAiSettings()
{
    const AiSettings fromEnv = AiSettings::fromEnvironment();
    if (!fromEnv.apiKey.isEmpty())
        return fromEnv;

    const QByteArray savedIni = qgetenv("CHUI_AI_INI");
    qunsetenv("CHUI_AI_INI");
    const QString appName = QCoreApplication::applicationName();
    const QString orgName = QCoreApplication::organizationName();
    QCoreApplication::setApplicationName(QStringLiteral("chui_iDE"));
    QCoreApplication::setOrganizationName(QStringLiteral("Saintdizen"));
    const AiSettings settings = AiSettings::load();
    QCoreApplication::setApplicationName(appName);
    QCoreApplication::setOrganizationName(orgName);
    if (savedIni.isEmpty())
        qunsetenv("CHUI_AI_INI");
    else
        qputenv("CHUI_AI_INI", savedIni);
    return settings;
}

// Живой прогон модели — как у LSP и сети: без CHUI_AI_LIVE=1 проверок нет,
// и обычный ctest не зависит ни от сети, ни от ключа.
inline QString liveAiSkipReason()
{
    if (!qEnvironmentVariableIsSet("CHUI_AI_LIVE"))
        return QStringLiteral("живой прогон выключен: нужен CHUI_AI_LIVE=1");
    if (liveAiSettings().apiKey.isEmpty()) {
        return QStringLiteral("ключ не найден: нужен DEEPSEEK_API_KEY/CHUI_AI_API_KEY "
                              "или ai.ini приложения (%1)")
            .arg(AiSettings::filePath());
    }
    return QString();
}

} // namespace
