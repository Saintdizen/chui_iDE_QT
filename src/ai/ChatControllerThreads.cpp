// Разговоры: список, поиск по переписке, файл треда,
// сохранение и открытие.
//
// Часть ChatController: см. src/ai/ChatControllerPrivate.h и ChatController.h.

#include "ai/ChatController.h"

#include "ai/ChatControllerPrivate.h"

using namespace chui::ai::chatdetail;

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
    m_contextShort.clear();
    m_contextAttachments.clear();
    m_contextImages = QJsonArray();
    emit turnUsageChanged();
    // Сжатие живёт по ленте: лента пустая — и сводки больше не нужны.
    m_historyStart = 0;
    m_contextSummary.clear();
    m_compactBefore = 0;
    touchContextState();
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
    m_contextShort.clear();
    m_contextAttachments.clear();
    m_contextImages = QJsonArray();
    m_stepMessages = QJsonArray();
    m_readCovers.clear();
    m_calls = QJsonArray();
    touchContextState();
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
// Имя лежит в шапке файла, поэтому меняется одна строка шапки — и у открытого
// разговора тоже. saveThread() здесь не годится: он пишет и проект текущим
// корнем, а переименование — не продолжение разговора, чужой разговор от него
// переезжать в открытый проект не должен; к тому же пустую ленту он не пишет
// вовсе, и имя открытого разговора без вопросов просто терялось.
bool ChatController::renameThread(const QString &id, const QString &title)
{
    const QString clean = cappedThreadTitle(title);
    if (id.isEmpty() || clean.isEmpty())
        return false;
    const bool open = id == m_threadId;
    if (open && m_threadTitle == clean)
        return true;
    QString error;
    QJsonObject root = ChatThreads::read(id, &error);
    if (root.isEmpty()) {
        // У открытого разговора файла может ещё не быть (новый): имя уйдёт
        // первой же отложенной записью — она берёт его из памяти.
        if (!open)
            return false;
    } else {
        QJsonObject meta = root.value(QStringLiteral("meta")).toObject();
        meta.insert(QStringLiteral("title"), clean);
        root.insert(QStringLiteral("meta"), meta);
        if (!ChatThreads::write(id, root, &error)) {
            qInfo("[ERROR] THREAD rename %s: %s", qUtf8Printable(id), qUtf8Printable(error));
            return false;
        }
    }
    if (open)
        m_threadTitle = clean;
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
        // Открытый разговор виден при любом отборе: за ним и приходят в список
        // (переименовать, посмотреть итог токенов), а отбор «этот проект» его
        // же и прятал — в шапке окна «открыт: …», а в списке пусто.
        if (foreign && !allProjects && id != m_threadId)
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
        // Сжатый контекст (см. kContextCompactFromStep): без него «ещё раз»
        // после перезапуска ехал бы с полным текстом файла на каждом шаге.
        if (!message.contextShort.isEmpty())
            entry.insert(QStringLiteral("contextShort"), message.contextShort);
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
    // Строки прежнего стопа к новому разговору не относятся.
    m_stopRows.clear();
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
        message.contextShort = entry.value(QStringLiteral("contextShort")).toString();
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
    // Живого шага в прочитанном разговоре нет: открытые строки ответа и
    // размышлений остались в прошлом процессе.
    m_answerRow = -1;
    m_thinkingRow = -1;
    m_contextSummary = meta.value(QStringLiteral("summary")).toString();
    // Другая лента, другая граница истории, другая сводка — запрос другой.
    touchContextState();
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
    // Точка стопа — только для живого хода: повторное «стоп» в покое не должно
    // записывать вчерашние правки в новую отметку.
    const bool stopping = m_busy || m_promptRow >= 0;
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
    // Запросы ссылок, скелета, карты файла, переименования и диагностики, если
    // они в полёте, уже не наши: их ответы в ленту не нужны.
    resetPendingCalls();
    // Автопроверку правки тоже больше не ждём: вызов отменён вместе с ходом.
    dropPostEditCheck();
    m_calls = QJsonArray();
    m_stepMessages = QJsonArray();
    touchContextState();
    // Диалога шага больше нет: журнал прочитанных диапазонов без него врал бы
    // «этот текст уже выше».
    m_readCovers.clear();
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

    // Размышления шага: пустую заглушку убираем, непустые остаются в ленте
    // ступенью лестницы (просят их не терять).
    finishThinkingRow();
    // Индикатор у недописанного ответа гасим, иначе он крутится вечно.
    for (int row = 0; row < m_messages.size(); ++row) {
        if (!m_messages.at(row).pending)
            continue;
        const QString text = m_messages.at(row).text.isEmpty() ? QStringLiteral("остановлено")
                                                               : m_messages.at(row).text;
        setMessageText(row, text, false);
    }
    // Ход отменён: писать в эти строки больше некому.
    m_answerRow = -1;
    m_thinkingRow = -1;

    // Точка стопа (TASKS.md, волна 3): правки этого хода запоминаются сейчас,
    // а не выводятся потом из ленты: следующий вопрос сдвинет turnStart(), и
    // откатить эти правки было бы нечем. Список — только при живом ходе.
    if (stopping) {
        m_stopRows.clear();
        for (int row = turnStart(); row < m_messages.size(); ++row) {
            const Message &message = m_messages.at(row);
            if (!message.toolUndo.isEmpty() && !message.toolUndoSnapshot.isEmpty())
                m_stopRows.append(row);
        }
        if (!m_stopRows.isEmpty())
            emit stopMarkChanged();
    }
}
