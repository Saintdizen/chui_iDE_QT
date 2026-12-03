#include "ai/ChatController.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

namespace {
// Больше контекста модели всё равно не влезет в окно, а запрос станет дорогим.
constexpr int kContextLimit = 20000;
constexpr int kHistoryLimit = 20;
constexpr auto kDefaultBaseUrl = "https://api.deepseek.com";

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
} // namespace

ChatController::ChatController(QObject *parent)
    : QAbstractListModel(parent)
    , m_network(new QNetworkAccessManager(this))
{
    // Источник правды — ini в каталоге конфига (AiSettings), окружение —
    // запасной путь для тех, кто не хочет трогать настройки в окне.
    m_settings = AiSettings::load();

    m_statusText = defaultStatus();
}

ChatController::~ChatController()
{
    if (m_reply)
        m_reply->abort();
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
    default:
        return {};
    }
}

QHash<int, QByteArray> ChatController::roleNames() const
{
    return {{KindRole, "kind"},
            {TextRole, "text"},
            {ThinkingRole, "thinking"},
            {PendingRole, "pending"}};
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
    const QString prompt = text.trimmed();
    if (prompt.isEmpty() || m_busy)
        return;

    appendMessage(QStringLiteral("user"), prompt);

    if (!isConfigured()) {
        appendMessage(QStringLiteral("notice"),
                      QStringLiteral("Чат не подключён. Нажмите шестерёнку в заголовке панели и "
                                     "задайте ключ с platform.deepseek.com — или свою базу "
                                     "(Ollama, llama.cpp, прокси) и модель в той же шторке."));
        setStatus(defaultStatus());
        return;
    }

    // Контекст активного файла запоминаем на весь ход: следующие шаги агента
    // идут без аргументов из QML, а в запросе контекст должен быть снова.
    m_contextName = contextName;
    m_contextText = contextText;
    m_stepMessages = QJsonArray();
    m_step = 0;

    m_answerRow = appendMessage(QStringLiteral("assistant"), QString(), true);
    setBusy(true);
    setStatus(QStringLiteral("думает…"));
    postStep();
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
    m_stepMessages = QJsonArray();
    setBusy(false);

    // Индикатор у недописанного ответа гасим, иначе он крутится вечно.
    for (int row = 0; row < m_messages.size(); ++row) {
        if (!m_messages.at(row).pending)
            continue;
        if (m_messages.at(row).text.isEmpty())
            m_messages[row].text = QStringLiteral("остановлено");
        m_messages[row].pending = false;
        const QModelIndex changed = index(row);
        emit dataChanged(changed, changed, {TextRole, ThinkingRole, PendingRole});
    }
}

int ChatController::appendMessage(const QString &kind, const QString &text, bool pending)
{
    const int row = m_messages.size();
    beginInsertRows(QModelIndex(), row, row);
    m_messages.append(Message{kind, text, QString(), pending});
    endInsertRows();
    return row;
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
                                 "но только когда доступ полный.");
    else
        system += QStringLiteral(" Режим «Вопрос»: объясняй и показывай код, файлы не меняй.");
    system += m_settings.access == QLatin1String("full")
                  ? QStringLiteral(" Доступ полный: действуй без подтверждений.")
                  : QStringLiteral(" Доступ «Спрашивать»: перед правками перечисли шаги.");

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
        QString content = message.text;
        // Контекст файла прикладываем к последнему вопросу пользователя.
        // Сравнивать с m_messages.size()-1 нельзя: после вопроса уже добавлена
        // строка «assistant» с признаком pending.
        if (i == lastUser && !m_contextText.isEmpty()) {
            content = QStringLiteral("Файл %1:\n```\n%2\n```\n\n%3")
                          .arg(m_contextName.isEmpty() ? QStringLiteral("без имени")
                                                       : m_contextName,
                               m_contextText.left(kContextLimit), content);
        }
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

void ChatController::handleReply(const QByteArray &payload, QNetworkReply *reply, int row)
{
    const QJsonObject root = QJsonDocument::fromJson(payload).object();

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

    if (row < 0 || row >= m_messages.size())
        return;

    m_messages[row].text = answer.trimmed();
    m_messages[row].thinking = thinking.trimmed();
    m_messages[row].pending = false;
    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed, {TextRole, ThinkingRole, PendingRole});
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
        QStringLiteral("Прочитать файл по строкам (нумерация с 1, не больше 400 строк за раз)."),
        QJsonObject{{QStringLiteral("path"), pathProperty},
                    {QStringLiteral("start_line"),
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                    {QStringLiteral("end_line"),
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}},
        QJsonArray{QStringLiteral("path")}));
    tools.append(makeTool(
        QStringLiteral("search_text"),
        QStringLiteral("Найти подстроку в исходниках проекта без учёта регистра."),
        QJsonObject{{QStringLiteral("query"),
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                    {QStringLiteral("path"), pathProperty}},
        QJsonArray{QStringLiteral("query")}));

    // Запись — только при доступе «Полный»: в режиме «Спрашивать» модель объясняет текстом.
    if (m_settings.access == QLatin1String("full")) {
        tools.append(makeTool(
            QStringLiteral("write_file"),
            QStringLiteral("Записать файл целиком (создаёт каталоги). Перезаписывает без вопросов."),
            QJsonObject{{QStringLiteral("path"), pathProperty},
                        {QStringLiteral("content"),
                         QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}},
            QJsonArray{QStringLiteral("path"), QStringLiteral("content")}));
    }
    return tools;
}

QString ChatController::resolveInProject(const QString &path, bool *ok) const
{
    const QString root = QDir(m_projectRoot).absolutePath();
    QString relative = path.trimmed();
    if (relative.startsWith(QLatin1Char('/')))
        relative = QDir(root).relativeFilePath(relative);
    const QString absolute = QDir::cleanPath(QDir(root).absoluteFilePath(relative));
    const bool inside = absolute == root || absolute.startsWith(root + QLatin1Char('/'));
    if (ok)
        *ok = inside;
    return inside ? absolute : QString();
}

namespace {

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

} // namespace

QString ChatController::runTool(const QString &name, const QJsonObject &arguments) const
{
    if (!toolsEnabled())
        return QStringLiteral("инструменты недоступны: нужен режим «Агент» и открытый проект");

    const QString path = arguments.value(QStringLiteral("path")).toString();
    bool inside = false;

    if (name == QLatin1String("list_dir")) {
        const QString dirPath = resolveInProject(path, &inside);
        if (!inside)
            return QStringLiteral("путь вне проекта: %1").arg(path);
        const QDir dir(dirPath);
        if (!dir.exists())
            return QStringLiteral("нет такого каталога: %1").arg(path);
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
        return lines.isEmpty() ? QStringLiteral("каталог пуст") : lines.join(QLatin1Char('\n'));
    }

    if (name == QLatin1String("read_file")) {
        const QString filePath = resolveInProject(path, &inside);
        if (!inside)
            return QStringLiteral("путь вне проекта: %1").arg(path);
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
            return QStringLiteral("не открылся %1: %2").arg(path, file.errorString());
        const QStringList all = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
        int first = arguments.value(QStringLiteral("start_line")).toInt(1);
        int last = arguments.value(QStringLiteral("end_line")).toInt(0);
        first = qBound(1, first, qMax(1, all.size()));
        if (last <= 0 || last > all.size())
            last = all.size();
        if (first > last)
            return QStringLiteral("пустой диапазон строк: %1-%2").arg(first).arg(last);
        last = qMin(last, first + 399);
        QStringList numbered;
        for (int i = first; i <= last; ++i)
            numbered.append(QStringLiteral("%1|%2").arg(i, 5).arg(all.at(i - 1)));
        const QString head = QStringLiteral("%1 (строки %2-%3 из %4)")
                                 .arg(path)
                                 .arg(first)
                                 .arg(last)
                                 .arg(all.size());
        return clip(head + QLatin1Char('\n') + numbered.join(QLatin1Char('\n')), 12000);
    }

    if (name == QLatin1String("search_text")) {
        const QString query = arguments.value(QStringLiteral("query")).toString();
        if (query.isEmpty())
            return QStringLiteral("пустой запрос");
        const QString dirPath = resolveInProject(path, &inside);
        if (!inside)
            return QStringLiteral("путь вне проекта: %1").arg(path);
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
        return hits.isEmpty() ? QStringLiteral("не найдено: %1").arg(query)
                              : clip(hits.join(QLatin1Char('\n')), 12000);
    }

    if (name == QLatin1String("write_file")) {
        if (m_settings.access != QLatin1String("full"))
            return QStringLiteral("запись запрещена: доступ «Спрашивать». Покажи правку текстом.");
        const QString filePath = resolveInProject(path, &inside);
        if (!inside)
            return QStringLiteral("путь вне проекта: %1").arg(path);
        if (!QDir().mkpath(QFileInfo(filePath).absolutePath()))
            return QStringLiteral("не создался каталог для %1").arg(path);
        QFile file(filePath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return QStringLiteral("не записался %1: %2").arg(path, file.errorString());
        const QByteArray content = arguments.value(QStringLiteral("content")).toString().toUtf8();
        if (file.write(content) != content.size())
            return QStringLiteral("запись %1 прервалась").arg(path);
        return QStringLiteral("записано: %1 (%2 байт)").arg(path).arg(content.size());
    }

    return QStringLiteral("неизвестный инструмент: %1").arg(name);
}

void ChatController::postStep()
{
    QNetworkRequest request{QUrl(m_settings.baseUrl + QStringLiteral("/chat/completions"))};
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!m_settings.apiKey.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + m_settings.apiKey.toUtf8());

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

    // Ошибки и обычный текст одинаково разбирает handleReply — здесь только цикл.
    if (reply->error() != QNetworkReply::NoError || calls.isEmpty()) {
        handleReply(payload, reply, m_answerRow);
        setBusy(false);
        return;
    }

    ++m_step;
    // Модели нужно вернуть её же вызов инструмента дословно, иначе следующий шаг
    // упрётся в «assistant message with tool_calls missing».
    m_stepMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), message.value(QStringLiteral("content")).toString()},
        {QStringLiteral("tool_calls"), calls},
    });

    for (const QJsonValue &value : calls) {
        const QJsonObject call = value.toObject();
        const QJsonObject function = call.value(QStringLiteral("function")).toObject();
        const QString name = function.value(QStringLiteral("name")).toString();
        const QJsonObject arguments =
            QJsonDocument::fromJson(function.value(QStringLiteral("arguments")).toString().toUtf8())
                .object();
        setStatus(QStringLiteral("шаг %1 · %2").arg(m_step).arg(name));
        m_stepMessages.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("tool")},
            {QStringLiteral("tool_call_id"), call.value(QStringLiteral("id")).toString()},
            {QStringLiteral("content"), runTool(name, arguments)},
        });
    }

    postStep();
}
