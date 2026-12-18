// Ход агента: запрос, шаг, стрим, повторы, разбор вызовов и
// параллельные вызовы.
//
// Часть ChatController: см. src/ai/ChatControllerPrivate.h и ChatController.h.

#include "ai/ChatController.h"

#include "ai/ChatControllerPrivate.h"

using namespace chui::ai::chatdetail;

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
        setMessageText(rewind, prompt, false);
    }

    m_commandHint = normalizeCommand(payload.value(QStringLiteral("command")).toString());
    // При правке контекст берётся из композера: человек правит вопрос сейчас, а
    // не тогда. «Ещё раз» идёт другим входом (retryQuestion) и работает с
    // контекстом самой строки.
    m_contextBlock = contextBlock(payload);
    // Тот же контекст без текстов — для шагов ≥ kContextCompactFromStep.
    m_contextShort = contextBlock(payload, true);
    // Вложения — в том виде, в каком они живут в строке вопроса: отсюда же
    // берутся картинки запроса и оценка их цены.
    m_contextAttachments = storedAttachments(payload.value(QStringLiteral("attachments")).toList());
    m_contextImages = contextImageParts(m_contextAttachments);
    // Контекст хода сменился — это уже другой запрос (кэш оценки — в contextTokens).
    touchContextState();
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
    // Новый вопрос — новые правки: отметка стопа прошлого хода больше не про
    // этот ход, а turnStart() уже указывал бы на новый вопрос.
    if (!m_stopRows.isEmpty()) {
        m_stopRows.clear();
        emit stopMarkChanged();
    }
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
        m_messages[m_turnRow].contextShort = m_contextShort;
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
                      QStringLiteral("Чат не подключён. Откройте «Настройки → AI» (Ctrl+,) и "
                                     "задайте ключ с platform.deepseek.com — или свою базу "
                                     "(Ollama, llama.cpp, прокси) и модель в том же разделе."));
        setStatus(defaultStatus());
        return;
    }

    // Контекст хода запоминаем на весь ход: следующие шаги агента идут без
    // аргументов из QML, а в запросе контекст должен быть снова.
    m_stepMessages = QJsonArray();
    touchContextState();
    // Прочитанное в прошлом ходу в новый запрос не едет: без текста в
    // диалоге дедуп соврал бы «уже выше».
    m_readCovers.clear();
    m_calls = QJsonArray();
    m_step = 0;
    // Счётчик попыток шага: новый ход начинает с первой (см. scheduleRetry).
    m_tryIndex = 1;
    // Ход открыт, пока не дошёл до ответа: только у открытого хода есть что
    // продолжать после перезапуска (см. threadJson).
    m_turnOpen = true;
    // Незавершённый ход из файла этот вопрос заменил: продолжать уже нечего.
    dropResume();
    // Ожидание ссылок и диагностики прошлого хода нового вопроса не касается:
    // ответ старого запроса в чужой шаг не пишется, поколение вызова сдвигается.
    resetPendingCalls();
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
    emit turnUsageChanged();

    m_answerRow = beginAnswerRow();
    setBusy(true);
    setStatus(QStringLiteral("думает…"));
    // Новый вопрос — новый бюджет: рабочий диалог прошлого хода уже выброшен
    // строкой выше, а видимая история и сводка остались.
    emit contextChanged();
    postStep();
}

// Разбор ответа: handleStep отдаёт уже разобранный JSON, чтобы тело ответа
// (оно бывает в сотни килобайт) не парсилось второй раз.
int ChatController::handleReply(const QJsonObject &root, QNetworkReply *reply, int row)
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
    // Размышления — в свою строку (см. beginThinkingRow): она ступень лестницы
    // и остаётся в ленте. Пустая заглушка уходит здесь же, а не в пуле: иначе
    // она дожила бы до следующего шага и заняла чужое место в лестнице.
    if (m_thinkingRow < 0 && !thinking.trimmed().isEmpty())
        beginThinkingRow(m_answerRow >= 0 ? m_answerRow : row);
    if (m_thinkingRow >= 0) {
        setThinkingText(m_thinkingRow, thinking.trimmed(), false, thinkingMs);
        finishThinkingRow();
    }
    // Строка мыслей стоит выше ответа: её удаление (мыслей не случилось)
    // сдвигает номер ответа — берём актуальный, а не тот, что пришёл в row.
    const int answerRow = m_answerRow >= 0 ? m_answerRow : row;
    // Блоки markdown для длинного ответа считаются в потоке агента: UI-поток
    // в это время продолжает рисовать ленту и редактор.
    applyAnswer(answerRow, answer.trimmed());
    return answerRow;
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
    // Потолок — по окну этого шага (см. toolClipLimit): на маленьком окне
    // 12 КБ съели бы весь контекст, который ещё остался. У пачки параллельных
    // вызовов потолок один на всех (см. batchClipLimit): четыре чтения по
    // 12 КБ — это до 48 КБ (≈12K токенов) в одном шаге.
    const QString content = clipForModel(compactToolOutput(name, output),
                                         batchClipLimit(toolClipLimit(), m_batchClipDiv));
    m_stepMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), call.value(QStringLiteral("id")).toString()},
        {QStringLiteral("content"), content},
    });
    touchContextState();
    appendToolCard(name.isEmpty() ? QStringLiteral("tool") : name, feed, elapsedMs, ok, undo);
}

// run_command: вывод бывает в сотни килобайт — карточка готовится в фоне,
// шаговый цикл продолжается из finished (порядок шага не меняется).
void ChatController::completeCallAsync(const QJsonObject &call, const QString &output,
                                       int elapsedMs, bool ok, const UndoInfo &undo)
{
    const QString name =
        call.value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString();
    const QString content = clipForModel(compactToolOutput(name, output), toolClipLimit());
    m_stepMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), call.value(QStringLiteral("id")).toString()},
        {QStringLiteral("content"), content},
    });
    touchContextState();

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
    // Потолок вывода делится на всех участников пачки (см. batchClipLimit).
    m_batchClipDiv = qMax(1, int(m_parallel.size()));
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
        // Журнал диапазонов — снимком, как и отпечатки: в пачке оба вызова
        // стартуют одновременно, и второй уже не узнает, что первый прочитал
        // то же самое. Два одинаковых чтения в одном шаге остаются двумя
        // ответами — редкость, а гонка снимка хуже лишнего абзаца.
        context.readCovers = m_readCovers;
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
                    entry.readKey = outcome.stampPath;
                    entry.readStamp = outcome.stamp;
                    entry.readFirst = outcome.readFirst;
                    entry.readLast = outcome.readLast;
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
        // Журнал прочитанных диапазонов: вывод этого вызова сейчас уйдёт в
        // диалог шага, и повторное чтение того же диапазона уже не нужно.
        if (entry.ok && entry.readFirst > 0 && !entry.readKey.isEmpty()) {
            m_readCovers.insert(entry.readKey,
                                FileTools::coverMerge(m_readCovers.value(entry.readKey),
                                                      entry.readStamp, entry.readFirst,
                                                      entry.readLast));
        }
        completeCall(entry.call, entry.output, entry.feed, entry.elapsedMs, entry.ok);
    }
    // Пачка отработана: следующие вызовы идут по одному, потолок — полный.
    m_batchClipDiv = 1;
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

    // Выключенный человеком инструмент не выполняется, даже если модель его
    // всё же назвала: схема его уже не объявляет, а здесь — честный отказ
    // выводом инструмента, чтобы шаг продолжился, а не упал.
    {
        const QJsonObject call = m_calls.at(m_callIndex).toObject();
        const QString name = call.value(QStringLiteral("function"))
                                 .toObject()
                                 .value(QStringLiteral("name"))
                                 .toString();
        if (m_settings.disabledTools.contains(name)) {
            ++m_callIndex;
            completeCallAsync(
                call, QStringLiteral("инструмент %1 выключен человеком в настройках AI").arg(name),
                0, false);
            return;
        }
    }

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
    // (см. finishApproval), и заново его не выбирает. Одобренный раньше — на
    // этот вызов, на сессию или навсегда — карточку не получает
    // (см. ai/ApprovalRules.h).
    if (m_settings.access == QLatin1String("confirm") && approvalRequired(name) &&
        !approvalGranted(name, arguments)) {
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
    // сюда не входит — строка статусбара должна быть короткой
    // (qml/panels/StatusBar.qml).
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

// Старые выводы инструментов в рабочем диалоге хода. Каждый следующий шаг
// пересылает m_stepMessages целиком, а 12 КБ вывода read_file — это ≈3 тыс.
// токенов на каждом из оставшихся шагов, хотя модель уже прочитала его и
// сделала вывод. Свежие kStepKeepGroups групп не трогаем — по ним она ещё
// работает; у старых оставляем шапку и хвост (в шапке read_file — путь,
// диапазон и sha1: без них правка просила бы перечитать). Журнал прочитанных
// диапазонов по ужатым путям снимается: «этот текст уже в диалоге» перестало
// бы быть правдой, и повторное чтение снова отдаёт текст.
//
// Ужимаем пачкой, а не на каждом шаге: проход переписывает середину префикса,
// и кэш промпта у сервера после него промахивается целиком, хотя порог
// сжатия (75/50% при кэше, см. ContextBudget) на кэш и рассчитан. Пока
// пачка kStepShrinkBatch групп не набралась, m_stepMessages не меняется
// вовсе — растёт только хвост (сообщения нового шага), и запрос ложится на
// кэш сервера.
void ChatController::shrinkStepMessages()
{
    // Сколько групп «вызов + его выводы» в диалоге шага: считаем по вызовам,
    // а не по сообщениям — у одного шага их бывает несколько.
    int total = 0;
    for (const QJsonValue &step : m_stepMessages) {
        if (!step.toObject().value(QStringLiteral("tool_calls")).toArray().isEmpty())
            ++total;
    }
    const int cutGroups = total - kStepKeepGroups;
    if (cutGroups <= 0)
        return;
    const QString mark = stepShrunkMark();

    int groups = 0;
    int pending = 0; // старых групп с выводом, который есть что ужимать
    bool cutting = false;
    bool counted = false; // группа считается в пачку один раз
    bool changed = false;
    QJsonArray kept;
    // Журнал диапазонов снимаем только с тех групп, что ужались в этом
    // проходе: у группы с коротким выводом текст остался в диалоге, и
    // «без изменений» на повторное чтение было бы враньём.
    QStringList groupCovers; // ключи журнала вызовов read_file текущей группы
    QStringList dropCovers; // что снять, если пачка всё же набралась
    for (const QJsonValue &step : m_stepMessages) {
        QJsonObject object = step.toObject();
        const QJsonArray calls = object.value(QStringLiteral("tool_calls")).toArray();
        if (!calls.isEmpty()) {
            cutting = ++groups <= cutGroups;
            counted = false;
            groupCovers.clear();
            if (cutting) {
                QJsonArray shrunkCalls;
                bool argsShrunk = false;
                for (const QJsonValue &call : calls) {
                    QJsonObject callObject = call.toObject();
                    const QJsonObject function =
                        callObject.value(QStringLiteral("function")).toObject();
                    const QString name = function.value(QStringLiteral("name")).toString();
                    const QString rawArgs = function.value(QStringLiteral("arguments")).toString();
                    // Полный текст write_file.content или edit_file.body едет в
                    // контексте до конца хода и дублирует вывод («файл записан»):
                    // в старой группе от аргументов остаётся сводка
                    // {path, bytes, sha1} (см. shrunkCallArguments).
                    if (FileTools::utf8Bytes(rawArgs) > kStepArgsKeep) {
                        QJsonObject shrunkFunction = function;
                        shrunkFunction.insert(QStringLiteral("arguments"),
                                              shrunkCallArguments(rawArgs));
                        callObject.insert(QStringLiteral("function"), shrunkFunction);
                        argsShrunk = true;
                    }
                    if (name == QLatin1String("read_file")) {
                        const QJsonObject args = QJsonDocument::fromJson(rawArgs.toUtf8()).object();
                        bool inside = false;
                        const QString absolute = FileTools::resolveInProject(
                            m_projectRoot, args.value(QStringLiteral("path")).toString(), &inside);
                        if (inside)
                            groupCovers.append(FileTools::journalKey(m_projectRoot, absolute));
                    }
                    shrunkCalls.append(callObject);
                }
                // Группа с одними аргументами тоже считается в пачку: иначе
                // write_file с коротким выводом и полным content не ужался бы
                // никогда (вывод короче порога, а текст в аргументах велик).
                if (argsShrunk) {
                    object.insert(QStringLiteral("tool_calls"), shrunkCalls);
                    if (!counted) {
                        counted = true;
                        ++pending;
                    }
                    changed = true;
                    dropCovers.append(groupCovers);
                }
            }
            kept.append(object);
            continue;
        }
        const QString content = object.value(QStringLiteral("content")).toString();
        const int bytes = FileTools::utf8Bytes(content);
        // Короткое (и уже ужатое прошлым проходом) не трогаем: пометка об
        // ужимании короче самого текста не будет.
        if (!cutting || object.value(QStringLiteral("role")).toString() != QLatin1String("tool") ||
            bytes <= 1024 || content.contains(mark)) {
            kept.append(object);
            continue;
        }
        if (!counted) {
            counted = true;
            ++pending;
        }
        dropCovers.append(groupCovers);
        object.insert(QStringLiteral("content"),
                      content.left(kStepHeadKeep) +
                          QStringLiteral("\n… вывод шага сокращён (%1 КБ): он уже был в диалоге и "
                                         "использован; нужен снова — повтори вызов\n")
                              .arg((bytes + 512) / 1024) +
                          content.right(kStepTailKeep));
        changed = true;
        kept.append(object);
    }
    // Пачка не набралась — префикс остался байт в байт прежним, кэш сервера
    // попадает: ужимать по одной группе на шаг и было той ошибкой.
    if (!changed || pending < kStepShrinkBatch)
        return;
    m_stepMessages = kept;
    for (const QString &key : dropCovers)
        m_readCovers.remove(key);
    touchContextState();
    qInfo("[INFO] CONTEXT step-shrink groups=%d batch=%d messages=%d", cutGroups, pending,
          int(m_stepMessages.size()));
}

void ChatController::postStep()
{
    // Ход отменён — слать нечего. Сюда же приходит продолжение после сводки
    // сжатия: пока она считалась, человек мог нажать «стоп».
    if (!m_busy)
        return;
    // Старые выводы ужимаются ДО сборки запроса: composeMessages ниже отдаёт
    // то, что реально уйдёт модели, а порог сжатия считается по тому же массиву.
    shrinkStepMessages();
    // Снимок запроса — один раз на шаг: тот же массив идёт порогу сжатия,
    // подсказке про урезанный потолок и телу запроса. Собирать system с
    // правилами проекта и всю историю на каждую нужду — плата ни за что
    // (TASKS.md, P5). Если сжатие всё же случится, шаг откладывается, и
    // следующий postStep соберёт массив заново — уже с новой сводкой.
    const QJsonArray messages = composeMessages();
    // Бюджет: ушли за порог — сначала сжатие, а запрос подождёт сводку
    // (applyCompaction позовёт postStep снова).
    if (compactBeforeStep(messages))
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
        request.setRawHeader(m_settings.authHeaderName(), m_settings.authHeaderValue());

    // Бюджет мог быть урезан окном модели — говорим об этом один раз за ход:
    // иначе «Высокая» на модели с окном в 4К молча отвечает бюджетом 256.
    noteClampedBudget(responseBudget(contextTokensFor(messages)));

    // Запрос ушёл — до ответа сервера ход именно «думает», сколько бы
    // инструментов ни было на предыдущих шагах.
    setTurnPhase(QStringLiteral("thinking"));

    // Часы шага: по ним считается длительность размышлений (см. handleReply).
    m_stepClock.start();
    QNetworkReply *reply = m_network->post(request, buildBody(messages));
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
        const int slot =
            qMax(0, fragment.value(QStringLiteral("index")).toInt(m_streamCalls.size()));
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
    // Размышления и текст шага — разные строки ленты (см. beginThinkingRow):
    // мысли это ступень лестницы, и пустая преамбула их больше не уносит.
    // Строка мыслей открывается по первому куску reasoning_content и встаёт
    // над строкой ответа (она открыта заранее, см. beginAnswerRow).
    if (!m_streamThinking.isEmpty() && m_thinkingRow < 0)
        beginThinkingRow(m_answerRow < 0 ? m_streamRow : m_answerRow);
    const bool textChanged = m_messages.at(m_streamRow).text != m_streamText;
    const bool hasThinkingRow = m_thinkingRow >= 0 && m_thinkingRow < m_messages.size() &&
                                m_messages.at(m_thinkingRow).kind == QLatin1String("thinking");
    const bool thinkingChanged =
        hasThinkingRow && m_messages.at(m_thinkingRow).thinking != m_streamThinking;
    if (!textChanged && !thinkingChanged)
        return;
    if (!m_streamPaint.isValid())
        m_streamPaint.start();
    else
        m_streamPaint.restart();
    if (textChanged) {
        m_messages[m_streamRow].text = m_streamText;
        // Дельта дописана в строку ответа — оценка запроса изменилась.
        touchContextState();
        const QModelIndex changed = index(m_streamRow);
        emit dataChanged(changed, changed, {TextRole});
    }
    if (thinkingChanged)
        setThinkingText(m_thinkingRow, m_streamThinking, true);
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
    const QNetworkReply::NetworkError error = static_cast<QNetworkReply::NetworkError>(errorCode);
    if (error == QNetworkReply::OperationCanceledError)
        return false; // это «стоп», а не сбой
    bool transient = status == 408 || status == 429 || status == 500 || status == 502 ||
                     status == 503 || status == 504;
    switch (error) {
    case QNetworkReply::TimeoutError:
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError:
    case QNetworkReply::ProxyTimeoutError:
    case QNetworkReply::RemoteHostClosedError:
    case QNetworkReply::ConnectionRefusedError: transient = true; break;
    default: break;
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
    const QJsonObject root = streamed ? streamRoot() : QJsonDocument::fromJson(payload).object();
    // Состояние стрима шага больше не нужно: дельты уже в root.
    resetStream();

    const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    const QJsonObject choice = choices.isEmpty() ? QJsonObject() : choices.first().toObject();
    const QJsonObject message = choice.value(QStringLiteral("message")).toObject();
    const QJsonArray calls = message.value(QStringLiteral("tool_calls")).toArray();
    // finish_reason: length — потолок ответа (см. ниже), прочие значения нам
    // ничего не меняют.
    const QString finish = choice.value(QStringLiteral("finish_reason")).toString();

    // Счёт хода — из usage ответа. Ошибок сети это не касается: там usage нет.
    addUsage(root);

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
        if (!m_usageOptOut && (status == 400 || status == 422) &&
            (detail.contains(QLatin1String("stream_options")) ||
             detail.contains(QLatin1String("include_usage")))) {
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
    if (streamed && !streamError.isEmpty() && calls.isEmpty() &&
        message.value(QStringLiteral("content")).toString().trimmed().isEmpty()) {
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
        // Номер строки ответа возвращает сам разбор: строку мыслей он мог
        // убрать (их не случилось), и тогда ответ съехал на строку выше.
        const int answerRow = handleReply(root, reply, row);
        // Потолок ответа режет текст посередине (живой deepseek-v4-pro
        // обрывался на 2000 токенах): говорим об этом и предлагаем «продолжить».
        if (finish == QLatin1String("length") && answerRow >= 0 && answerRow < m_messages.size()) {
            m_messages[answerRow].truncated = true;
            const QModelIndex changed = index(answerRow);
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

    // Предела шагов у хода нет: цикл идёт, пока модель не отдаст текстовый
    // ответ, а останавливает его человек кнопкой «стоп».
    ++m_step;

    // Модели нужно вернуть её же вызов инструмента дословно, иначе следующий шаг
    // упрётся в «assistant message with tool_calls missing».
    m_stepMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), message.value(QStringLiteral("content")).toString()},
        {QStringLiteral("tool_calls"), calls},
    });
    touchContextState();

    // Модель иногда пишет текст и в шаге с вызовами («сейчас посмотрю…»).
    // Показываем его над карточками, а не выбрасываем; пустую заглушку
    // прошлого шага при этом убираем из ленты.
    const QString preamble = message.value(QStringLiteral("content")).toString().trimmed();
    // Размышления закрываем ДО строки ответа: строка мыслей стоит выше, и её
    // удаление (мыслей не случилось) сдвинуло бы номер строки ответа.
    const QString thinking =
        message.value(QStringLiteral("reasoning_content")).toString().trimmed();
    const int thinkingMs =
        thinking.isEmpty() || !m_stepClock.isValid() ? 0 : int(m_stepClock.elapsed());
    if (m_thinkingRow < 0 && !thinking.isEmpty())
        beginThinkingRow(m_answerRow >= 0 ? m_answerRow : m_messages.size());
    if (m_thinkingRow >= 0 && m_thinkingRow < m_messages.size() &&
        m_messages.at(m_thinkingRow).kind == QLatin1String("thinking")) {
        // Пустые размышления в ленте не оставляем, непустые — остаются
        // ступенью лестницы (просят не терять их при переходах шага).
        setThinkingText(m_thinkingRow, thinking, false, thinkingMs);
        finishThinkingRow();
    }
    if (preamble.isEmpty()) {
        removeEmptyAnswerRow();
    } else {
        setMessageText(m_answerRow, preamble, false);
        if (m_answerRow >= 0) {
            m_messages[m_answerRow].preamble = true;
            // Преамбула шага в запрос не едет (см. modelVisibleRow): строка только
            // что выпала из запроса, и оценка изменилась ещё раз.
            touchContextState();
        }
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