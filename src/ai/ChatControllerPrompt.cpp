// Вопросы человеку и подтверждения: ask_user, карточка
// вызова, таймаут, продолжение хода.
//
// Часть ChatController: см. src/ai/ChatControllerPrivate.h и ChatController.h.

#include "ai/ChatController.h"

#include "ai/ChatControllerPrivate.h"

using namespace chui::ai::chatdetail;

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
    m_contextShort = question.contextShort;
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
    // Лента обрезана до вопроса и контекст взят из его строки — запрос другой.
    touchContextState();
    m_turnRow = row;
    m_answerRow = -1;
    m_thinkingRow = -1;
    // Отметка стопа живёт номерами строк, а строки после вопроса удалены:
    // оставленная метка указывала бы в никуда (баннер с пустой подписью).
    if (!m_stopRows.isEmpty()) {
        m_stopRows.clear();
        emit stopMarkChanged();
    }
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
    m_contextShort = question.contextShort;
    m_commandHint = question.command;
    m_contextAttachments = question.attachments;
    m_contextImages = contextImageParts(m_contextAttachments);
    m_attachmentTokens = m_settings.vision ? ChatImages::estimateTokens(m_contextAttachments) : 0;
    // Сделанные вызовы — из файла: повторять их незачем, иначе модель снова
    // читала бы те же файлы.
    m_stepMessages = steps;
    touchContextState();
    // Журнал диапазонов из файла треда не поднимается: без него повторное
    // чтение просто снова отдаёт текст — лишний абзац, но не ложь.
    m_readCovers.clear();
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
    m_turnOpen = true;
    emit turnUsageChanged();
    emit contextChanged();

    m_answerRow = beginAnswerRow();
    setBusy(true);
    setStatus(QStringLiteral("продолжает ход…"));
    postStep();
    return true;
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
    touchContextState();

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

// Ответ человека — какое из трёх разрешений? Кнопка «Разрешить» и своё
// «разрешаю»/«да»/«ок» — только этот вызов; «В этой сессии» — правило в
// памяти; «Всегда» — оно же в ai.ini. Пустое, «Отклонить» и любое пояснение —
// отказ: пояснение уйдёт модели причиной отказа.
ChatController::ApprovalScope ChatController::approvalDecision(const QString &answer)
{
    const QString value = answer.trimmed().toLower();
    if (value.isEmpty())
        return ApprovalScope::Deny;
    // Длинные ответы раньше коротких: «в этой сессии» содержит «сессии», а
    // «всегда» с «разреш...» не спутать — но порядок всё равно важен.
    if (value == kApprovalAlways.toLower() || value == QStringLiteral("всегда") ||
        value == QStringLiteral("always"))
        return ApprovalScope::Always;
    if (value == kApprovalSession.toLower() || value.startsWith(QStringLiteral("в этой сессии")) ||
        value.startsWith(QStringLiteral("в сессии")))
        return ApprovalScope::Session;
    if (value == kApprovalAllow.toLower() || value.startsWith(QStringLiteral("разреш")) ||
        value == QStringLiteral("да") || value == QStringLiteral("ok") ||
        value == QStringLiteral("ок"))
        return ApprovalScope::Once;
    return ApprovalScope::Deny;
}

// Проходит ли вызов без вопроса: подходит под правило сессии или «всегда».
// Правила — не только память, но и ai.ini, поэтому новое правило переживает
// перезапуск окна, а сессионное — нет.
bool ChatController::approvalGranted(const QString &name, const QJsonObject &arguments) const
{
    // Корень проекта — чтобы правило path сверялось по канону на диске:
    // симлинк наружу из одобренной папки не выводит (P1.11).
    return ApprovalRules::allows(m_sessionApprovals, name, arguments, m_projectRoot) ||
           ApprovalRules::allows(m_alwaysApprovals, name, arguments, m_projectRoot);
}

// Запомнить одобрение вызова правилом. «В этой сессии» — в память, «всегда» —
// ещё и в ai.ini. Возвращает причину, если запись на диск не удалась: правило
// при этом остаётся в памяти (вызов уже разрешён, терять одобрение шага
// незачем), но человек видит, что оно не сохранилось.
QString ChatController::rememberApproval(const QString &scope, const QString &name,
                                         const QJsonObject &arguments)
{
    const ApprovalRules::Rule rule = ApprovalRules::fromCall(name, arguments);
    // У вызова нет цели (пустая команда, пустой путь) — правило запоминать
    // нечем: карточка на другой раз честнее пустого «всегда».
    const QString bad = ApprovalRules::validate(rule);
    if (!bad.isEmpty())
        return bad;
    QVector<ApprovalRules::Rule> &list =
        scope == QLatin1String("always") ? m_alwaysApprovals : m_sessionApprovals;
    for (const ApprovalRules::Rule &existing : std::as_const(list)) {
        if (ApprovalRules::same(existing, rule))
            return QString();
    }
    list.append(rule);
    QString error;
    if (scope == QLatin1String("always"))
        ApprovalRules::saveAlways(m_alwaysApprovals, &error);
    emit approvalsChanged();
    return error;
}

// Список правил для окна «Правила подтверждений»: сначала сессия, потом
// «всегда» — то, что исчезнет вместе с окном, выше того, что останется.
QVariantList ChatController::approvalRules() const
{
    QVariantList rows;
    const auto append = [&rows](const QString &scope, const QString &scopeTitle,
                                const QVector<ApprovalRules::Rule> &list) {
        for (const ApprovalRules::Rule &rule : list) {
            rows.append(QVariantMap{
                {QStringLiteral("scope"), scope},
                {QStringLiteral("scopeTitle"), scopeTitle},
                {QStringLiteral("tool"), rule.tool},
                {QStringLiteral("kind"), rule.kind},
                {QStringLiteral("value"), rule.value},
                {QStringLiteral("label"), ApprovalRules::describe(rule)},
            });
        }
    };
    append(QStringLiteral("session"), QStringLiteral("сессия"), m_sessionApprovals);
    append(QStringLiteral("always"), QStringLiteral("всегда"), m_alwaysApprovals);
    return rows;
}

QStringList ChatController::approvalToolNames() const
{
    return ToolSchema::approvalTools();
}

// Список инструментов для галочек в настройках AI. Источник — сама схема
// полного доступа: своего списка имён здесь нет, иначе новый инструмент
// появлялся бы в схеме, но не в настройках.
QVariantList ChatController::toolOptions() const
{
    QVariantList list;
    const QJsonArray tools = ToolSchema::definitions(QStringLiteral("full"));
    for (const QJsonValue &value : tools) {
        const QString name = value.toObject()
                                 .value(QStringLiteral("function"))
                                 .toObject()
                                 .value(QStringLiteral("name"))
                                 .toString();
        if (name.isEmpty())
            continue;
        list.append(
            QVariantMap{{QStringLiteral("key"), name},
                        {QStringLiteral("title"), name},
                        {QStringLiteral("enabled"), !m_settings.disabledTools.contains(name)}});
    }
    return list;
}

// Выключенный инструмент уходит из схемы (и из правил), но не из кода:
// включить обратно — тот же вызов с on = true. Сохраняется сразу.
void ChatController::setToolEnabled(const QString &name, bool on)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return;
    const bool enabled = !m_settings.disabledTools.contains(trimmed);
    if (on == enabled)
        return;
    if (on)
        m_settings.disabledTools.removeAll(trimmed);
    else
        m_settings.disabledTools.append(trimmed);
    m_settings.save();
    emit settingsChanged();
    // Набор инструментов изменился — цена схемы и бюджет контекста тоже:
    // без сигнала счётчик на экране остался бы от прежнего набора.
    emit contextChanged();
}

QVariantList ChatController::approvalKinds() const
{
    QVariantList list;
    for (const QString &kind : ApprovalRules::kinds()) {
        list.append(QVariantMap{{QStringLiteral("key"), kind},
                                {QStringLiteral("title"), ApprovalRules::kindTitle(kind)}});
    }
    return list;
}

namespace {
QVector<ApprovalRules::Rule> *approvalList(QVector<ApprovalRules::Rule> &session,
                                           QVector<ApprovalRules::Rule> &always,
                                           const QString &scope)
{
    if (scope == QLatin1String("session"))
        return &session;
    if (scope == QLatin1String("always"))
        return &always;
    return nullptr;
}
} // namespace

QString ChatController::addApprovalRule(const QString &scope, const QString &tool,
                                        const QString &kind, const QString &value)
{
    const QString where = scope.trimmed();
    QVector<ApprovalRules::Rule> *list = approvalList(m_sessionApprovals, m_alwaysApprovals, where);
    if (!list)
        return QStringLiteral("неизвестная область правила: %1").arg(scope);
    const ApprovalRules::Rule rule = ApprovalRules::canonical({tool, kind, value});
    const QString bad = ApprovalRules::validate(rule);
    if (!bad.isEmpty())
        return bad;
    for (const ApprovalRules::Rule &existing : std::as_const(*list)) {
        if (ApprovalRules::same(existing, rule))
            return QString(); // такое правило уже есть
    }
    list->append(rule);
    if (where == QLatin1String("always")) {
        QString error;
        if (!ApprovalRules::saveAlways(*list, &error)) {
            list->removeLast();
            return error;
        }
    }
    emit approvalsChanged();
    return QString();
}

bool ChatController::removeApprovalRule(const QString &scope, const QString &tool,
                                        const QString &kind, const QString &value)
{
    const QString where = scope.trimmed();
    QVector<ApprovalRules::Rule> *list = approvalList(m_sessionApprovals, m_alwaysApprovals, where);
    if (!list)
        return false;
    const ApprovalRules::Rule rule = ApprovalRules::canonical({tool, kind, value});
    for (int i = 0; i < list->size(); ++i) {
        if (!ApprovalRules::same(list->at(i), rule))
            continue;
        list->removeAt(i);
        if (where == QLatin1String("always")) {
            QString error;
            if (!ApprovalRules::saveAlways(*list, &error))
                qWarning("[WARN] approvals save failed: %s", qUtf8Printable(error));
        }
        emit approvalsChanged();
        return true;
    }
    return false;
}

void ChatController::clearSessionApprovals()
{
    if (m_sessionApprovals.isEmpty())
        return;
    m_sessionApprovals.clear();
    emit approvalsChanged();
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
                     {kApprovalAllow, kApprovalSession, kApprovalAlways, kApprovalDeny});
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
    const ApprovalScope decision = approvalDecision(answer);
    if (decision != ApprovalScope::Deny) {
        // «В этой сессии» и «Всегда» — правило, по которому тот же вызов в
        // следующих шагах пройдёт без карточки. Ошибку записи не прячем, но
        // разрешённый вызов всё равно идёт: человек его разрешил.
        if (decision == ApprovalScope::Session || decision == ApprovalScope::Always) {
            const QString scope = decision == ApprovalScope::Always ? QStringLiteral("always")
                                                                    : QStringLiteral("session");
            const QString note = rememberApproval(scope, name, arguments);
            qInfo("[INFO] TOOL approval rule %s %s %s", qUtf8Printable(scope), qUtf8Printable(name),
                  qUtf8Printable(note.isEmpty() ? "saved" : "failed"));
            if (!note.isEmpty())
                setStatus(QStringLiteral("правило не записалось: %1").arg(note));
        }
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
