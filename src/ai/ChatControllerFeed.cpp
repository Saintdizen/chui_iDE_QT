// Лента: роли модели, строки, карточки инструментов и markdown
// вокруг них, отмена правок инструментов.
//
// Часть ChatController: см. src/ai/ChatControllerPrivate.h и ChatController.h.

#include "ai/ChatController.h"

#include "ai/ChatControllerPrivate.h"

using namespace chui::ai::chatdetail;

// Вывод инструмента — это код: обрезаем по строкам и символам (в ленте карточка
// не место для мегабайта лога), оборачиваем в ``` и разбираем один раз здесь,
// в потоке агента. Сводка для шапки — первая непустая строка вывода.
ChatController::ToolFeed ChatController::prepareToolFeed(const QString &output)
{
    ToolFeed feed;
    QString body = output;
    if (body.trimmed().isEmpty())
        body = QStringLiteral("(пустой результат)");

    // Вывод инструмента бывает на мегабайты, а из него нужны первая непустая
    // строка и первые kToolFeedLines строк: идём по переводам строки через
    // indexOf, а не режем весь текст split('\n') — тот выделял бы строку на
    // каждый перевод, чтобы потом выбросить почти всё.
    for (int from = 0; from <= body.size();) {
        const int nl = body.indexOf(QLatin1Char('\n'), from);
        const int end = (nl < 0) ? int(body.size()) : nl;
        const QString flat = body.mid(from, end - from).simplified();
        if (!flat.isEmpty()) {
            feed.summary = flat.left(kToolSummaryLimit);
            break;
        }
        if (nl < 0)
            break;
        from = nl + 1;
    }

    int linesEnd = -1;
    int from = 0;
    int found = 0;
    for (; found < kToolFeedLines - 1; ++found) {
        const int nl = body.indexOf(QLatin1Char('\n'), from);
        if (nl < 0)
            break;
        from = nl + 1;
    }
    if (found == kToolFeedLines - 1) {
        const int nl = body.indexOf(QLatin1Char('\n'), from);
        if (nl >= 0)
            linesEnd = nl;
    }
    if (linesEnd >= 0) {
        body.truncate(linesEnd);
        body += QStringLiteral("\n… лента показывает начало вывода");
    }
    if (body.size() > kToolFeedLimit)
        body = body.left(kToolFeedLimit) + QStringLiteral("\n… вывод обрезан");

    feed.text = QStringLiteral("```\n%1\n```").arg(body);
    feed.blocks = Markdown::blocks(feed.text);
    return feed;
}

ChatController::ChatController(QObject *parent)
    : QAbstractListModel(parent), m_ownedNetwork(new QNetworkAccessManager(this)),
      m_network(m_ownedNetwork)
{
    // Источник правды — ini в каталоге конфига (AiSettings), окружение —
    // запасной путь для тех, кто не хочет трогать настройки в окне.
    m_settings = AiSettings::load();
    // Правила «всегда» из ai.ini: одобренные в прошлый раз вызовы не должны
    // спрашивать снова после перезапуска окна (TASKS.md, P6).
    m_alwaysApprovals = ApprovalRules::loadAlways();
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
    // Базу из старого ai.ini или окружения, которая теперь не принимается
    // (http на чужую машину), load уже выбросил — молчать об этом нельзя:
    // иначе человек не понимает, куда делся его сервер.
    if (!m_settings.refusedBaseUrl.isEmpty()) {
        const QString refused = baseRefusedNote(m_settings.refusedBaseUrl);
        m_settingsNote =
            m_settingsNote.isEmpty() ? refused : m_settingsNote + QLatin1Char('\n') + refused;
    }
    // Окно контекста — из таблицы провайдеров (ContextBudget) до первого
    // ответа /models: по нему считается и процент в окне «Информация о сессии»,
    // и порог автосжатия. Серверное окно перекроет таблицу, когда придёт.
    m_contextWindow =
        resolveContextWindow(m_settings.model, m_windowCaps, m_settings.profileMaxInput());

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
    // висит. Отдельный таймер, а не QML: свой счётчик в строке ленты
    // переехал бы на чужой вопрос при пересборке.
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
            // Путь в треде относительный (к корню проекта): QUrl::fromLocalFile
            // с ним дал бы file: с относительным путём, и Image его не откроет.
            {QStringLiteral("previewUrl"),
             image ? QUrl::fromLocalFile(QDir(m_projectRoot).absoluteFilePath(path)).toString()
                   : QString()},
        });
    }
    return chips;
}

// Превью открывает только вложение-картинка этой переписки: url сверяется с
// тем, что собрал бы attachmentChips. Нужно потому, что data-url приходит из
// недоверенной страницы ленты строкой, а Image.source по file: открыл бы
// любой файл с диска.
bool ChatController::isAttachmentPreview(const QString &url) const
{
    if (url.isEmpty())
        return false;
    const QString wanted = QUrl(url).toString();
    for (const Message &message : m_messages) {
        for (const QVariant &value : message.attachments) {
            const QVariantMap file = value.toMap();
            if (file.value(QStringLiteral("type")).toString() != QLatin1String("image"))
                continue;
            const QString path = file.value(QStringLiteral("path")).toString();
            if (path.isEmpty())
                continue;
            const QString preview =
                QUrl::fromLocalFile(QDir(m_projectRoot).absoluteFilePath(path)).toString();
            if (preview == wanted)
                return true;
        }
    }
    return false;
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
    case GroupExpandedRole: return message.groupExpanded;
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
        {GroupExpandedRole, QByteArrayLiteral("toolGroupExpanded")},
    };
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
    touchContextState();
    emit contextChanged();
    // Разговор на диск — отложенно (см. m_threadSaveTimer).
    scheduleThreadSave();
    return row;
}

// Карточка вопроса ask_user: вид "prompt" и варианты ответа кнопками.
// Состояние живёт в модели, как и у карточки инструмента: иначе
// выбранный вариант уехал бы на соседнее сообщение.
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

// Текст и его блоки markdown не должны разъезжаться: пишем их только здесь.
// Параметры — по значению, чтобы вызов вида setMessageText(row, msg.text, …)
// не присваивал строке её же саму.
void ChatController::setMessageText(int row, const QString &text, bool pending)
{
    if (row < 0 || row >= m_messages.size())
        return;

    Message &message = m_messages[row];
    message.text = text;
    message.pending = pending;
    // Текст строки мог смениться на такой же длины (правка вопроса, финальный
    // ответ вместо стрима) — опись кэша такое не видит, видит версия.
    touchContextState();

    // Блоки — через updateBlocks: короткий текст разбирается здесь же,
    // длинный — в пуле агента (сигнал придёт отдельно, см. updateBlocks).
    updateBlocks(row, text);

    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed, {TextRole, PendingRole, BlocksRole});
    scheduleThreadSave();
}

// Размышления шага живут своей строкой (kind "thinking"): у них своя ступень
// лестницы (её рисует ChatFeedHtml) и свой срок жизни. Приходят они раньше ответа,
// поэтому строка стоит над ним и над карточками вызовов, а пустую заглушку
// убирает конец шага (см. finishThinkingRow) — не середина: иначе размышления
// исчезали бы из ленты вместе с шагом без текста.
void ChatController::setThinkingText(int row, const QString &thinking, bool pending, int thinkingMs)
{
    if (row < 0 || row >= m_messages.size())
        return;

    Message &message = m_messages[row];
    message.thinking = thinking;
    message.pending = pending;
    touchContextState();
    // 0 — «неизвестно»: при отмене и правках текста длительность не сбрасываем.
    if (thinkingMs > 0)
        message.thinkingMs = thinkingMs;

    const QModelIndex changed = index(row);
    emit dataChanged(changed, changed, {ThinkingRole, PendingRole, ThinkingMsRole});
    // Пока шаг идёт, мысли дописываются десятками кусков: тред пишем один раз
    // в конце шага, как и текст ответа (см. flushStreamText).
    if (!pending)
        scheduleThreadSave();
}

// Markdown::blocks с подсветкой кода пробегает текст посимвольно. Для длинного
// текста это заметный кусок работы, и делать его в UI-потоке значит морозить
// ленту и редактор. Поэтому длинный текст разбирается в пуле агента, а в модель
// приезжает одно dataChanged(BlocksRole). Лента при этом не пустует: пока блоков
// нет, лента показывает сырой текст.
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

    // Старые блоки чужого текста не показываем: пусть лента возьмёт сырой
    // текст. Если блоков и так нет (идёт стрим), лишнего dataChanged не шлём:
    // о смене строки уже сообщил вызывающий (см. setMessageText).
    if (!m_messages[row].blocks.isEmpty()) {
        m_messages[row].blocks.clear();
        const QModelIndex changed = index(row);
        emit dataChanged(changed, changed, {BlocksRole});
    }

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
void ChatController::applyAnswer(int row, const QString &text)
{
    if (row < 0 || row >= m_messages.size())
        return;

    const quint64 seq = m_toolSeq;
    auto *watcher = new QFutureWatcher<QVariantList>(this);
    connect(watcher, &QFutureWatcher<QVariantList>::finished, this,
            [this, watcher, seq, row, text] {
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
                message.pending = false;
                message.blocks = blocks;
                touchContextState();

                const QModelIndex changed = index(row);
                emit dataChanged(changed, changed, {TextRole, PendingRole, BlocksRole});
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
    // Прошлый шаг мог не закрыть свои размышления (обрыв, отмена) — закрываем:
    // ступень лестницы не должна достаться чужому шагу.
    finishThinkingRow();
    // Строки размышлений здесь ещё нет: она откроется по первому куску
    // reasoning_content (см. flushStreamText и handleReply) и встанет над этой.
    m_answerRow = appendMessage(QStringLiteral("assistant"), QString(), true);
    return m_answerRow;
}

// Строка размышлений шага открывается лениво — по первому куску
// reasoning_content: у модели без размышлений её нет вовсе, и пустой карточки
// в лестнице шага тоже. Встаёт НАД строкой ответа: мысли приходят раньше него.
int ChatController::beginThinkingRow(int beforeRow)
{
    removeEmptyThinkingRow();
    m_thinkingRow = insertMessageRow(beforeRow, QStringLiteral("thinking"), QString(), true);
    return m_thinkingRow;
}

void ChatController::removeEmptyThinkingRow()
{
    const int row = m_thinkingRow;
    m_thinkingRow = -1;
    if (row < 0 || row >= m_messages.size())
        return;
    const Message &message = m_messages.at(row);
    if (message.kind != QLatin1String("thinking") || !message.pending ||
        !message.thinking.isEmpty())
        return;
    removeMessageRow(row);
}

// Конец шага: размышления остаются в ленте (их просят не терять), а пустая
// заглушка уходит. Строку с мыслями закрываем — «идёт» на ней больше не горит.
void ChatController::finishThinkingRow()
{
    const int row = m_thinkingRow;
    m_thinkingRow = -1;
    if (row < 0 || row >= m_messages.size())
        return;
    const Message message = m_messages.at(row); // копия: запись меняет ту же строку
    if (message.kind != QLatin1String("thinking"))
        return;
    if (message.thinking.trimmed().isEmpty()) {
        removeMessageRow(row);
        return;
    }
    if (message.pending)
        setThinkingText(row, message.thinking, false);
}

// Вставка строки ПЕРЕД уже открытой: строка размышлений встаёт над строкой
// ответа, которую шаг открыл заранее. Номера, что на неё завязаны, съезжают.
int ChatController::insertMessageRow(int row, const QString &kind, const QString &text,
                                     bool pending)
{
    if (row < 0 || row > m_messages.size())
        return appendMessage(kind, text, pending);

    beginInsertRows(QModelIndex(), row, row);
    Message message;
    message.kind = kind;
    message.text = text;
    message.pending = pending;
    m_messages.insert(row, message);
    endInsertRows();

    auto shift = [row](int &index) {
        if (index >= row)
            ++index;
    };
    shift(m_answerRow);
    shift(m_thinkingRow);
    shift(m_streamRow);
    shift(m_promptRow);
    shift(m_resumeRow);
    shift(m_turnRow);
    if (row <= m_historyStart)
        ++m_historyStart;
    for (int &stopRow : m_stopRows) {
        if (stopRow >= row)
            ++stopRow;
    }
    return row;
}

// Удаление строки ленты с поправкой всех номеров, что на неё завязаны:
// строка размышлений стоит выше ответа, и его номер после удаления съезжает.
void ChatController::removeMessageRow(int row)
{
    if (row < 0 || row >= m_messages.size())
        return;
    beginRemoveRows(QModelIndex(), row, row);
    m_messages.remove(row);
    endRemoveRows();

    auto shift = [row](int &index) {
        if (index > row)
            --index;
        else if (index == row)
            index = -1;
    };
    shift(m_answerRow);
    shift(m_thinkingRow);
    shift(m_streamRow);
    shift(m_promptRow);
    shift(m_resumeRow);
    shift(m_turnRow);
    // Сжатие запомнило начало истории индексом — после удаления строки перед
    // ним оно съехало бы на сообщение назад.
    if (row < m_historyStart)
        --m_historyStart;
    // Отметка стопа живёт номерами строк: удалённая строка из неё выпадает,
    // остальные съезжают.
    for (int i = m_stopRows.size() - 1; i >= 0; --i) {
        if (m_stopRows.at(i) == row)
            m_stopRows.remove(i);
        else if (m_stopRows.at(i) > row)
            --m_stopRows[i];
    }
}

// Незавершённая пустая заглушка ответа в ленте не нужна: следующий шаг
// открывает свою. Непустую не трогаем — в ней уже ответ.
void ChatController::removeEmptyAnswerRow()
{
    const int row = m_answerRow;
    m_answerRow = -1;
    if (row < 0 || row >= m_messages.size())
        return;
    const Message &message = m_messages.at(row);
    if (message.kind != QLatin1String("assistant") || !message.pending || !message.text.isEmpty())
        return;
    removeMessageRow(row);
}

// Закрыть шаг без нового текста (ошибка запроса, отмена): строка не должна
// остаться незакрытой, а пустая — остаться в ленте. Размышления шага при этом
// не трогаем: они уже ступень лестницы (см. finishThinkingRow).
void ChatController::finishAnswerRow()
{
    finishThinkingRow();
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
    setMessageText(row, message.text, false);
    m_answerRow = -1;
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
    // Откат живёт на строке, а не в карточке: иначе кнопка уехала бы
    // на соседний вызов (та же причина, что у toolExpanded).
    message.toolUndo = undo.path;
    message.toolUndoSnapshot = undo.snapshot;
    message.toolUndoStamp = undo.stamp;
    // В «Подробной» плотности карточки раскрыты сразу — состояние всё равно
    // в модели, лента его только читает.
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
// (search_text, diagnostics, git_diff, шапка read_file), а лента не должна
// разбирать текст на каждой пересборке строки. Путь сразу абсолютный —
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
            // В шапке карточки — только имя файла: полный путь в узкой ленте
            // всё равно обрезался до «…:42» и переставал что-либо говорить.
            {QStringLiteral("label"),
             absolute.section(QLatin1Char('/'), -1) + QLatin1Char(':') +
                 QString::number(lineNumber)}});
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

// Точка стопа (TASKS.md, волна 3). Подсказка — про число файлов, а не строк:
// человеку важно, что именно вернётся, а не сколько карточек в ленте.
QString ChatController::stopMarkHint() const
{
    QStringList paths;
    for (int row : m_stopRows) {
        if (row < 0 || row >= m_messages.size())
            continue;
        const QString path = m_messages.at(row).toolUndo;
        if (!path.isEmpty() && !paths.contains(path))
            paths.append(path);
    }
    if (paths.isEmpty())
        return QString();
    return QStringLiteral("ход остановлен: правок в файлах %1 — можно вернуть к точке стопа")
        .arg(paths.size());
}

// Откат к точке стопа — тот же обход, что у «вернуть весь ход» (обратный
// порядок, сверка отпечатка в FileHistory::restore), только по строкам,
// запомненным в момент «стоп». Новый ход после стопа в этот список не входит:
// его правки остаются, даже если они в тех же файлах.
QString ChatController::revertToStopMark()
{
    if (m_stopRows.isEmpty()) {
        const QString text = QStringLiteral("точки стопа нет: ход не останавливали после правок");
        setStatus(text);
        return text;
    }

    const QVector<int> rows = m_stopRows;
    // Отметка снимается сразу: откат по этой точке второй раз не предлагается,
    // а неудачные строки перечисляются словами ниже.
    m_stopRows.clear();
    emit stopMarkChanged();

    int done = 0;
    QStringList failed;
    for (int i = rows.size() - 1; i >= 0; --i) {
        const int row = rows.at(i);
        if (row < 0 || row >= m_messages.size())
            continue;
        const QString relative = m_messages.at(row).toolUndo;
        bool reverted = false;
        revertToolWriteImpl(row, &reverted);
        if (reverted)
            ++done;
        else
            failed.append(relative);
    }

    QString text = done > 0 ? QStringLiteral("вернул к точке стопа файлов: %1").arg(done)
                            : QString();
    if (!failed.isEmpty()) {
        if (!text.isEmpty())
            text += QStringLiteral("; ");
        text += QStringLiteral("не вышло вернуть: %1").arg(failed.join(QStringLiteral(", ")));
    }
    setStatus(text);
    return text;
}

void ChatController::dismissStopMark()
{
    if (m_stopRows.isEmpty())
        return;
    m_stopRows.clear();
    emit stopMarkChanged();
    setStatus(QStringLiteral("правки до стопа оставлены как есть"));
}
