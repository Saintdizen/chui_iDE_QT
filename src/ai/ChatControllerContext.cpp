// Контекст хода: system, сборка сообщений, бюджет токенов,
// сжатие истории, калибровка окна.
//
// Часть ChatController: см. src/ai/ChatControllerPrivate.h и ChatController.h.

#include "ai/ChatController.h"

#include "ai/ChatControllerPrivate.h"

using namespace chui::ai::chatdetail;

// Бюджет ответа: уровень размышлений (1024/4096/8192) или maxTokens из настроек,
// урезанный по окну модели. Раньше «Высокая» на модели с окном в 4К слала
// max_tokens=8192 и получала отказ сервера — шаг падал молча (TASKS.md).
int ChatController::responseBudget(int contextTokens) const
{
    // Потолок выхода профиля (TASKS.md, P6) урезает и глубину, и maxTokens:
    // объявленный профилем предел модели главнее ручных цифр — иначе
    // «Высокая» на модели с потолком 4096 снова слала бы 8192 и получала 400.
    int asked = m_settings.effortTokens() > 0 ? m_settings.effortTokens() : m_settings.maxTokens;
    const int cap = m_settings.profileMaxOutput();
    if (cap > 0)
        asked = qMin(asked, cap);
    return ContextBudget::fitAnswerTokens(asked, m_contextWindow, contextTokens);
}

// Сработал кламп бюджета по окну модели? Сказать человеку — один раз за ход
// (в settingsNote его видно в разделе AI, в журнале — целиком). Молча урезанный
// бюджет — это «Высокая», которая на деле думает как «Низкая» (TASKS.md).
void ChatController::noteClampedBudget(int budget)
{
    // budget уже посчитан по тому же массиву, что уйдёт в теле запроса
    // (см. postStep): второй сборки ради подсказки не делаем.
    const int asked =
        m_settings.effortTokens() > 0 ? m_settings.effortTokens() : m_settings.maxTokens;
    if (asked <= 0 || budget >= asked || m_budgetNoteShown)
        return;
    m_budgetNoteShown = true;
    qInfo("[INFO] BUDGET clamp %d -> %d по окну %d", asked, budget, m_contextWindow);
    setSettingsNote(QStringLiteral("бюджет ответа урезан по окну модели: %1 вместо %2 ток.")
                        .arg(budget)
                        .arg(asked));
}

// Контекст хода: активный файл редактора + вложения + упоминания @.
// Целиком в один блок — в buildBody он приклеивается к последнему вопросу.
QString ChatController::contextBlock(const QVariantMap &payload, bool compact) const
{
    QString block;

    // Сжатый контекст (шаг ≥ kContextCompactFromStep): тексты уже были в первом
    // запросе хода, здесь — только имя и путь. Нужен текст — read_file, и то
    // не всегда, а когда он модели правда понадобился.
    const auto addFile = [this, &block, compact](const QString &name, const QString &path) {
        const QString label = name.isEmpty() ? QFileInfo(path).fileName() : name;
        if (compact) {
            QString where = QDir(m_projectRoot).relativeFilePath(path);
            if (where.startsWith(QLatin1String("../")) || QDir::isAbsolutePath(where))
                where = path;
            block += QStringLiteral("Вложение %1 (%2): текст не повторяется на этом шаге — "
                                    "нужен, читай read_file.\n\n")
                         .arg(label, where);
            return;
        }
        const QString content = readContextFile(path);
        if (content.isEmpty())
            return;
        block += QStringLiteral("Файл %1:\n```\n%2\n```\n\n").arg(label, content);
    };

    // Шапка шага: где сейчас человек. Путь открытого файла и диапазон
    // выделения едут всегда — это снимает «какой файл ты имеешь в виду» и
    // целый read_file. Сам текст выделения приходит только тогда, когда его
    // прислал композер (при включённом контексте активного файла): выделение
    // бывает и на весь файл, а платим за него на каждом шаге.
    const QVariantMap editor = payload.value(QStringLiteral("editor")).toMap();
    const QString editorPath = editor.value(QStringLiteral("path")).toString();
    // Пришёл ли текст выделения: по нему решается, слать ли активный файл целиком.
    bool selectionSent = false;
    if (!editorPath.isEmpty()) {
        const int from = qMax(1, editor.value(QStringLiteral("from")).toInt());
        const int to = qMax(from, editor.value(QStringLiteral("to")).toInt());
        // Путь — от корня проекта, как у references: «../..» модели ничего
        // не говорит о том, куда смотреть.
        QString where = QDir(m_projectRoot).relativeFilePath(editorPath);
        if (where.startsWith(QLatin1String("../")) || QDir::isAbsolutePath(where))
            where = editorPath;
        // Без выделения «тут» — каретка: правило то же, что и у выделения, а
        // без него модель понимала бы «тут» как угодно.
        const bool caret = editor.value(QStringLiteral("empty")).toBool() || from == to;
        block += caret
                     ? QStringLiteral("Открыт файл %1, каретка на строке %2. «Тут» — это она.\n\n")
                           .arg(where)
                           .arg(from)
                     : QStringLiteral("Открыт файл %1, выделены строки %2–%3. «Тут» — это "
                                      "выделение.\n\n")
                           .arg(where)
                           .arg(from)
                           .arg(to);
        QString selection = editor.value(QStringLiteral("text")).toString();
        if (!selection.isEmpty()) {
            if (selection.size() > kSelectionLimit) {
                selection =
                    selection.left(kSelectionLimit) + QStringLiteral("\n… выделение обрезано");
            }
            selectionSent = true;
            block += QStringLiteral("Выделено:\n```\n%1\n```\n\n").arg(selection);
        }
        // «Спросить об этом» из панели «Проблемы»: путь и строка уже в шапке,
        // а без текста ошибки модель искала бы её сама — за свой счёт и не
        // всегда там же.
        const QString diagnostic = editor.value(QStringLiteral("diagnostic")).toString();
        if (!diagnostic.isEmpty())
            block += QStringLiteral("Диагностика в этом месте: %1\n\n").arg(diagnostic);
    }

    // Активный файл: текст приходит из документа, диск может отставать.
    // Если выше уже едет выделение из этого же файла, полный текст не
    // прикладываем: файл шёл бы дважды, а платим за него на каждом шаге.
    // Взамен — строка о том, что остального текста модель не видит.
    const QString activeText = payload.value(QStringLiteral("contextText")).toString();
    if (!activeText.isEmpty()) {
        const QString activeName = payload.value(QStringLiteral("contextName")).toString();
        const QString label = activeName.isEmpty() ? QStringLiteral("без имени") : activeName;
        if (compact)
            block += QStringLiteral("Файл %1: текст не повторяется на этом шаге — нужен, "
                                    "читай read_file.\n\n")
                         .arg(label);
        else if (selectionSent && sameContextFile(activeName, editorPath, m_projectRoot))
            block += QStringLiteral("Файл %1 целиком не приложен: выше — выделение из него. "
                                    "Нужен остальной текст — read_file.\n\n")
                         .arg(label);
        else
            block += QStringLiteral("Файл %1:\n```\n%2\n```\n\n").arg(label, activeText);
    }

    // Картинка — не текст: читать PNG как UTF-8 нельзя (в блок попал бы мусор),
    // она едет отдельной частью content (см. contextImageParts), а здесь только
    // говорим модели, что изображение приложено.
    const auto addFiles = [this, &addFile, &block, compact](const QString &key,
                                                            const QVariantMap &source) {
        const QVariantList files = source.value(key).toList();
        for (const QVariant &value : files) {
            const QVariantMap file = value.toMap();
            const QString path = file.value(QStringLiteral("path")).toString();
            if (path.isEmpty())
                continue;
            const QString name = file.value(QStringLiteral("name")).toString();
            if (file.value(QStringLiteral("type")).toString() == QLatin1String("image")) {
                const QString label = name.isEmpty() ? QFileInfo(path).fileName() : name;
                // Флаг «модель понимает изображения» выключен — картинка не едет
                // (сервер без vision ответил бы 400). Молчать нельзя: человек
                // приложил файл и ждёт, что модель его видит.
                // Картинка стоит ~8К токенов: на шаге ≥ порога она уже была
                // в диалоге, а content без image_url — та же картинка, но
                // бесплатно. Сказано словами, чтобы модель не считала её
                // пропавшей и не просила заново.
                if (compact)
                    block += QStringLiteral("Изображение %1 приложено к вопросу ранее; на этом "
                                            "шаге не отправляется.\n\n")
                                 .arg(label);
                else
                    block +=
                        m_settings.vision
                            ? QStringLiteral("Изображение %1 приложено к вопросу.\n\n").arg(label)
                            : QStringLiteral("Изображение %1 приложено, но не отправлено: "
                                             "в настройках AI у модели выключены "
                                             "изображения.\n\n")
                                  .arg(label);
                continue;
            }
            addFile(name, path);
        }
    };
    addFiles(QStringLiteral("attachments"), payload);
    addFiles(QStringLiteral("mentions"), payload);

    // Всё вместе не должно раздувать запрос: прежний предел действовал для
    // одного активного файла, теперь — на весь контекст хода. Обрезка молча
    // съела бы половину файла — модели уходит пометка, что она видит часть.
    //
    // Предел ещё и по окну модели (contextBlockLimit): активный файл в 20 КБ —
    // это ≈5–7 тыс. токенов, и на модели с окном в 8К один вопрос с ним уже
    // не влезал в окно целиком — сжатие получало запрос больше самого окна.
    // На большом окне предел остаётся прежним (kContextLimit).
    const int limit = contextBlockLimit(m_contextWindow);
    if (block.size() > limit) {
        block =
            block.left(limit) + QStringLiteral("\n… контекст обрезан: часть вложений не влезла");
    }
    return block;
}

// Компактный контекст хода: с шага kContextCompactFromStep (m_step, с нуля)
// вместо текстов активного файла и вложений едут только путь, выделение и
// имена, а картинки не отправляются вовсе. Первый запрос хода их уже нёс;
// на каждом следующем это 5–7К токенов (активный файл) плюс до 4×8К (картинки)
// — и деньги, и половина окна модели. Пустой m_contextShort (старый тред,
// контекст без файлов) — компакт не собрать, едет полный блок.
bool ChatController::contextCompact() const
{
    return m_step >= kContextCompactFromStep && !m_contextShort.isEmpty();
}

// Картинки идут не в текст, а отдельными частями content последнего вопроса:
// {"type":"image_url","image_url":{"url":"data:image/png;base64,…"}}. Так их
// 400 — поэтому у модели есть флаг «понимает изображения» в настройках, и при
// выключенном флаге картинки не отправляются вовсе (см. contextBlock).
// Правила потолков (число картинок, байты, токены) — в ChatImages.
QJsonArray ChatController::contextImageParts(const QVariantList &attachments) const
{
    if (!m_settings.vision)
        return QJsonArray();
    return ChatImages::parts(attachments);
}

// Отладочные входы модели: смоук и тесты. В продукт не входят — ни функций,
// ни их строк (см. CHUI_DEBUG_HOOKS в CMakeLists.txt).

// Токены хода: после ответа — сумма usage по шагам, до ответа — оценка
// вложений. Складывать оценку с usage нельзя: серверный prompt_tokens
// картинки уже посчитал, иначе «стоимость» удвоилась бы.
int ChatController::turnTokens() const
{
    return m_turnUsage.isEmpty() ? m_attachmentTokens : m_turnUsage.total();
}

QString ChatController::turnUsageText() const
{
    return ChatUsage::formatTurn(m_turnUsage, m_attachmentTokens);
}

// usage приезжает и в шаге с tool_calls, и в финальном ответе — копим по ходу.
// Разбирается один раз здесь (ChatUsage::fromReply), чтобы handleStep не парсил
// ответ второй раз: он и так держит разобранный root.
ChatUsage::Usage ChatController::addUsage(const QJsonObject &root)
{
    const ChatUsage::Usage step = ChatUsage::fromReply(root);
    if (step.isEmpty())
        return step;
    m_turnUsage += step;
    m_stepUsage = step;
    // Кэш префикса запроса у сервера: от него зависит порог сжатия
    // (ContextBudget::triggerPercent). Попадание в cached_tokens — сразу «кэш
    // есть»; чтобы сказать «кэша нет», нужны два шага с usage: на первом
    // запросе сеанса кэшировать ещё нечего, и промах там — норма.
    if (step.prompt > 0) {
        ++m_usageSteps;
        if (step.cached > 0)
            m_promptCache = 1;
        else if (m_promptCache < 0 && m_usageSteps >= 2)
            m_promptCache = 0;
    }
    // Цена хода — в строку вопроса: итог по разговору считается суммой по
    // строкам (threadTokens), поэтому он переживает и смену треда, и перезапуск.
    if (m_turnRow >= 0 && m_turnRow < m_messages.size())
        m_messages[m_turnRow].turnTokens = m_turnUsage.total();
    // est — оценка того же массива, что ушёл модели (contextTokens на момент
    // ответа: шаг ещё не добавил новых сообщений). Пара prompt/est в логе и есть
    // калибровка ChatUsage::estimateTokens по живому счёту сервера, а tools —
    // цена схемы инструментов, которая платится на каждом шаге цикла (TASKS.md).
    const int est = contextTokens();
    qInfo("[INFO] USAGE step=%d prompt=%d completion=%d cached=%d reasoning=%d est≈%d "
          "tools≈%d turn=%d",
          m_step + 1, step.prompt, step.completion, step.cached, step.reasoning, est, toolsTokens(),
          m_turnUsage.total());
    // Калибровка оценки токенов по живому счёту: одна пара est/prompt шумит,
    // а отношение накопленных сумм на десятке шагов и есть та поправка,
    // которую стоит внести в ChatUsage::estimateTokens (TASKS.md). Считается
    // за весь сеанс: ход — слишком короткая выборка для коэффициента.
    //
    // spread — разброс одиночных пар за сеанс. Он нужен вместе с cum: широкий
    // разброс при cum у 100% значит, что веса верны, а гуляет состав шага
    // (длинный вывод инструмента против короткой реплики), и подгонять веса по
    // одной паре нельзя — только по накопленному отношению.
    if (est > 0 && step.prompt > 0) {
        const int ratio = int(qint64(est) * 100 / step.prompt);
        m_calibEst += est;
        m_calibPrompt += step.prompt;
        // Первая пара задаёт обе границы: сравнивать с нулём значило бы
        // показывать в разбросе несуществующий ноль.
        m_calibLow = m_calibLow == 0 ? ratio : qMin(m_calibLow, ratio);
        m_calibHigh = qMax(m_calibHigh, ratio);
        qInfo("[INFO] CALIB steps=%d est≈%lld prompt=%lld ratio=%d%% spread=%d..%d%% cum=%d%%",
              m_step + 1, m_calibEst, m_calibPrompt, ratio, m_calibLow, m_calibHigh,
              calibrationPercent());
    }
    emit turnUsageChanged();
    return step;
}
// Инструкция для system: режим, доступ, команда композера. Отдельно от
// composeMessages: это единственная часть запроса, которая не сжимается
// никогда — терять её нельзя, а историю можно.
QString ChatController::systemPrompt() const
{
    // Пилюли композера (режим/доступ) влияют и на текст инструкции, и на набор
    // инструментов: файлы правит только «Агент» при полном доступе.
    QString system = QStringLiteral("Ты помогаешь в редакторе кода chui_iDE. "
                                    "Отвечай по-русски, коротко, код — в ```-блоках.");
    if (m_settings.mode == QLatin1String("plan"))
        system += QStringLiteral(" Режим «План»: сначала план шагами, код — после согласования.");
    else if (m_settings.mode == QLatin1String("agent"))
        system += QStringLiteral(" Режим «Агент»: разбирайся в проекте инструментами, "
                                 "правки — только через edit_file или write_file и только "
                                 "при полном доступе. Если задача допускает разные "
                                 "толкования — спроси пользователя инструментом ask_user и дождись "
                                 "ответа, а не угадывай.");
    else
        system += QStringLiteral(" Режим «Вопрос»: объясняй и показывай код, файлы не меняй.");
    // Три режима — три фразы: в режиме подтверждения агент должен знать, что
    // пауза перед вызовом — норма, а не помеха, которую надо обойти.
    if (m_settings.access == QLatin1String("full"))
        system += QStringLiteral(" Доступ полный: действуй без подтверждений.");
    else if (m_settings.access == QLatin1String("confirm"))
        system += QStringLiteral(" Доступ с подтверждением: каждый вызов, который меняет файлы, "
                                 "запускает команды или идёт в сеть, человек разрешает отдельно — "
                                 "жди решения, а отказ принимай как ответ и не повторяй вызов.");
    else
        system += QStringLiteral(" Доступ «Спрашивать»: перед правками перечисли шаги.");
    // Правила работы с инструментами — одним блоком здесь, а не в описаниях
    // каждого инструмента: схема едет на каждом шаге цикла, и повторять в ней
    // одно и то же семь раз дорого (замер — в тесте TestToolSchema).
    if (toolsEnabled())
        system += QLatin1Char(' ') +
                  ToolSchema::rules(m_settings.access, m_commandHint, m_settings.disabledTools);
    // Команда композера уточняет задачу на весь ход, не меняя режим.
    if (!m_commandHint.isEmpty())
        system += QLatin1Char(' ') + commandInstruction(m_commandHint);
    // Правила проекта (AGENTS.md в корне) — последними словами инструкции, но с
    // оговоркой о старшинстве: режим и доступ сказаны выше и решают при
    // расхождении. Файл правил не включает запись файлов в режиме «Вопрос».
    const QString rules = ProjectRules::text(m_projectRoot);
    if (!rules.isEmpty()) {
        system += QStringLiteral("\n\nПравила проекта (AGENTS.md). Если они расходятся с "
                                 "режимом и доступом выше — главнее режим и доступ:\n");
        system += rules;
    }
    return system;
}

// Сообщения запроса как есть. Один источник правды и для тела запроса, и для
// оценки бюджета: «счётчик контекста», считающийся по другой копии данных,
// рано или поздно разошёлся бы с тем, что реально уходит модели.
QJsonArray ChatController::composeMessages() const
{
    ++m_composeCalls;
    QJsonArray history;
    history.append(QJsonObject{{"role", "system"}, {"content", systemPrompt()}});

    // Сводка выпавшей истории — вторым system: лента показывает переписку
    // целиком, а модели едет пересказ. Именно system, а не user: это не реплика
    // человека, и спорить с ней модель не должна.
    if (!m_contextSummary.isEmpty())
        history.append(
            QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                        {QStringLiteral("content"),
                         QStringLiteral("Сводка предыдущей работы (часть переписки сжата): ") +
                             m_contextSummary}});

    // Окно истории — по сообщениям, которые реально уходят модели, а не по
    // строкам ленты (TASKS.md, «Чат»): служебные строки (usage, error,
    // notice) и карточки шагов в запрос не едут, но раньше съедали окно —
    // и предыдущий вопрос молча выпадал. Преамбулы и пустые заглушки тоже
    // не в счёт. m_historyStart сдвигает начало вперёд после сжатия.
    QVector<int> rows;
    rows.reserve(m_messages.size());
    for (int i = qMax(0, m_historyStart); i < m_messages.size(); ++i) {
        if (modelVisibleRow(m_messages.at(i)))
            rows.append(i);
    }
    // Окно — доля окна модели (historyBudgetTokens), а не число сообщений:
    // двадцать реплик — это и 500 токенов, и 15 тысяч, а платятся они на
    // каждом вопросе. Идём от свежих к старым, пока влезаем в бюджет;
    // последние kHistoryKeepRecent сообщений остаются всегда — по ним модель
    // и понимает, о чём речь. Цена контекста хода (активный файл, упоминания)
    // — из того же бюджета: иначе «≤10% окна» на деле оказывается четвертью.
    int budget = historyBudgetTokens(m_contextWindow);
    if (!m_contextBlock.isEmpty())
        budget = qMax(0, budget - ChatUsage::estimateTokens(contextCompact() ? m_contextShort
                                                                             : m_contextBlock));
    int firstInWindow = rows.size();
    int spent = 0;
    for (int pos = rows.size() - 1; pos >= 0; --pos) {
        const int cost = ChatUsage::estimateTokens(m_messages.at(rows.at(pos)).text);
        if (rows.size() - pos > kHistoryKeepRecent && spent + cost > budget)
            break;
        spent += cost;
        firstInWindow = pos;
    }
    const int from = firstInWindow < rows.size() ? rows.at(firstInWindow) : m_messages.size();
    int lastUser = -1;
    for (const int i : rows) {
        if (i >= from && m_messages.at(i).kind == QLatin1String("user"))
            lastUser = i;
    }
    for (int pos = 0; pos < rows.size(); ++pos) {
        const int i = rows.at(pos);
        if (i < from)
            continue;
        const Message &message = m_messages.at(i);
        QString content = message.text;
        // Длинный прошлый ответ едет целиком в каждом следующем запросе, пока
        // не выпадет из окна истории: блок кода на 3–4 тыс. токенов платится
        // и через десять вопросов. Последние две пары реплик не трогаем — по
        // ним модель и понимает, о чём речь, — а у более старых ответ
        // обрезается с пометкой: подробности можно спросить заново.
        if (rows.size() - pos > kHistoryKeepRecent && message.kind == QLatin1String("assistant") &&
            content.size() > kHistoryAnswerLimit)
            content = content.left(kHistoryAnswerLimit) +
                      QStringLiteral("\n… (ответ сокращён; подробности — в файлах или переспроси)");
        // Контекст (активный файл, вложения, упоминания) прикладываем к
        // последнему вопросу пользователя. Сравнивать с m_messages.size()-1
        // нельзя: после вопроса уже добавлена строка «assistant» с pending.
        // На шаге ≥ kContextCompactFromStep — без текстов активного файла и
        // вложений: они были в первом запросе хода, а платить за них 5–7К
        // токенов на каждом шаге незачем (см. contextCompact).
        if (i == lastUser && !m_contextBlock.isEmpty())
            content = (contextCompact() ? m_contextShort : m_contextBlock) + content;
        // Картинки — только у последнего вопроса: строка их не выражает, поэтому
        // content становится массивом частей [текст, image_url, …]. На компакте
        // их нет вовсе: ~8К токенов за штуку, а в блоке уже сказано, что они
        // были (см. contextBlock).
        if (i == lastUser && !m_contextImages.isEmpty() && !contextCompact()) {
            QJsonArray parts;
            parts.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                     {QStringLiteral("text"), content}});
            for (const QJsonValue &image : m_contextImages)
                parts.append(image);
            history.append(QJsonObject{{"role", message.kind}, {"content", parts}});
            continue;
        }
        history.append(QJsonObject{{"role", message.kind}, {"content", content}});
    }

    // Рабочая часть хода агента: assistant(tool_calls) и ответы инструментов.
    // В m_messages такие роли не складываются — модель бы их отфильтровала.
    for (const QJsonValue &step : m_stepMessages)
        history.append(step.toObject());
    return history;
}

QByteArray ChatController::buildBody(const QJsonArray &messages) const
{
    QJsonObject body{{"model", m_settings.model}, {"messages", messages}, {"stream", true}};
    // usage в стриме приходит только по запросу (последний чанк с пустым
    // choices): без него счётчик хода молчал бы. Сервер, который поля не знает,
    // ответит 400 — тогда m_usageOptOut снимает его со следующей попытки
    // (см. handleStep), а текст всё равно приедет.
    if (!m_usageOptOut)
        body.insert(QStringLiteral("stream_options"),
                    QJsonObject{{QStringLiteral("include_usage"), true}});
    if (toolsEnabled()) {
        const QJsonArray tools = toolsSchema();
        if (!tools.isEmpty())
            body.insert(QStringLiteral("tools"), tools);
    }
    // Глубина размышлений — отдельный параметр, если сервер объявил его уровни
    // в /models (живой DeepSeek: effort.supported_levels low/high/max, а сам
    // reasoning_effort валидируется строго — 422 на чужое значение). Уровень
    // «Авто» и молчание сервера — параметра нет: не навязывать.
    const QString reasoningEffort =
        AiSettings::effortParam(m_settings.effort, m_effortCaps.value(m_settings.model));
    if (!reasoningEffort.isEmpty())
        body.insert(QStringLiteral("reasoning_effort"), reasoningEffort);
    // Потолок ответа остаётся: глубину он не задаёт, но длину цепочки режет
    // (живой deepseek-v4-pro на простом вопросе ушёл в 2000 токенов и оборвался
    // по max_tokens). Потолок уже урезан по окну модели (см. responseBudget):
    // иначе локальная модель с окном в 4К получала бы 8192 и отказывала, а шаг
    // падал бы молча.
    const int tokens = responseBudget(contextTokensFor(messages));
    if (tokens > 0)
        body.insert(QStringLiteral("max_tokens"), tokens);
    // Reasoning-модели не поддерживают temperature/top_p — параметры игнорируются, лишнее не шлём.
    if (m_settings.temperature >= 0 && !reasoning())
        body.insert(QStringLiteral("temperature"), m_settings.temperature);
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

// Сколько токенов займёт следующий запрос: обвязка запроса, сообщения и схема
// инструментов. Оценка, а не серверный счётчик: своего токенизатора в IDE нет,
// но обвязку, которую сервер считает сверх текста, прибавляем по живому замеру
// (ContextBudget::kRequestOverhead, kToolOverhead) — иначе бюджет врёт в
// большую сторону на сотни токенов и сжатие опаздывает.
int ChatController::contextTokens() const
{
    return ContextBudget::kRequestOverhead + contextMessagesTokens() + toolsTokens();
}

// Оценка сообщений запроса с запоминанием: contextText/contextPercent зовут её
// на каждый пересчёт вёрстки из QML, toolClipLimit — на каждый вызов
// инструмента, addUsage — на каждый шаг цикла. Вход у всех один и тот же: это
// тот же запрос, что уедет следующим, и пока состояние не менялось, собирать
// массив и проходить оценкой по всем текстам второй раз нечего.
int ChatController::contextMessagesTokens() const
{
    // Опись сверяется по полям, а не склеенной строкой-ключом (см. ContextStamp):
    // join и сравнение строк — выделение памяти на каждый зов. Сравнение идёт по
    // месту и с коротким замыканием: на попадании читаются только размеры и
    // строки, на промахе — первое же несовпадение.
    const bool same =
        m_contextStamp.state == m_contextState && m_contextStamp.messages == m_messages.size() &&
        m_contextStamp.historyStart == m_historyStart &&
        m_contextStamp.stepMessages == m_stepMessages.size() &&
        m_contextStamp.contextBlock == m_contextBlock.size() &&
        m_contextStamp.compact == contextCompact() &&
        m_contextStamp.summary == m_contextSummary.size() &&
        m_contextStamp.images == m_contextImages.size() &&
        m_contextStamp.rulesSize == rulesCacheSize() && m_contextStamp.mode == m_settings.mode &&
        m_contextStamp.access == m_settings.access && m_contextStamp.commandHint == m_commandHint &&
        m_contextStamp.projectRoot == m_projectRoot &&
        m_contextStamp.disabledTools == m_settings.disabledTools &&
        m_contextStamp.vision == m_settings.vision;
    if (same)
        return m_contextCacheTokens;
    // Запоминаем ровно ту опись, по которой только что сравнили, — та же
    // последовательность полей, иначе кэш промахивался бы вечно.
    m_contextStamp.state = m_contextState;
    m_contextStamp.messages = m_messages.size();
    m_contextStamp.historyStart = m_historyStart;
    m_contextStamp.stepMessages = m_stepMessages.size();
    m_contextStamp.contextBlock = m_contextBlock.size();
    m_contextStamp.compact = contextCompact();
    m_contextStamp.summary = m_contextSummary.size();
    m_contextStamp.images = m_contextImages.size();
    m_contextStamp.rulesSize = rulesCacheSize();
    m_contextStamp.mode = m_settings.mode;
    m_contextStamp.access = m_settings.access;
    m_contextStamp.commandHint = m_commandHint;
    m_contextStamp.projectRoot = m_projectRoot;
    m_contextStamp.disabledTools = m_settings.disabledTools;
    m_contextStamp.vision = m_settings.vision;
    m_contextCacheTokens = ContextBudget::messagesTokens(composeMessages());
    return m_contextCacheTokens;
}

// Размер правил проекта для описи кэша. ProjectRules::text сам держит текст в
// кэше, но файл на диске (stat через QFileInfo) проверяет на каждый зов, а
// опись сверяется на каждый contextTokens() — из вёрстки QML тоже. Поэтому диск
// опрашивается не чаще раза в kRulesRecheckMs: запрос всё равно собирается
// заново и правила берёт свежие, здесь опаздывает только цифра оценки.
int ChatController::rulesCacheSize() const
{
    if (!m_rulesClock.isValid() || m_rulesRoot != m_projectRoot ||
        m_rulesClock.elapsed() >= kRulesRecheckMs) {
        m_rulesRoot = m_projectRoot;
        m_rulesSize = ProjectRules::text(m_projectRoot).size();
        m_rulesClock.restart();
    }
    return m_rulesSize;
}

// Опись состояния запроса (см. ContextStamp в ChatController.h). Главная часть —
// версия (m_contextState): её поднимает touchContextState() там, где меняется
// содержимое, в том числе когда текст заменяется на такой же длины. Остальное —
// страховка на забытое место и на то, что меняется мимо контроллера: размеры
// ленты, шага и контекста хода, поля system и правила проекта (AGENTS.md
// читается с диска и мог измениться — с проверкой не чаще kRulesRecheckMs).

// Содержимое запроса изменилось: следующий contextTokens() пересоберёт сообщения
// заново. Дешёвая опись (ContextStamp) ловит такое по размерам, но правка
// той же длины (переписанный вопрос, обновлённый ответ) видна только здесь.
void ChatController::touchContextState()
{
    ++m_contextState;
}

// Та же оценка, но по массиву, который уже собран: оценка и тело запроса — один
// массив, и вторая сборка на шаг не платится (TASKS.md, P5). Схема инструментов
// сюда тоже входит — она уезжает вместе с запросом.
int ChatController::contextTokensFor(const QJsonArray &messages) const
{
    return ContextBudget::kRequestOverhead + ContextBudget::messagesTokens(messages) +
           toolsTokens();
}

int ChatController::contextPercent() const
{
    return ContextBudget::percentOf(contextTokens(), m_contextWindow);
}

// Отношение накопленных est и prompt сервера в процентах — та же цифра, что
// cum в строке CALIB, но доступная снаружи: по ней живая сверка
// (TestChatController::liveEditThenDiagnosticsAndTests) говорит, врёт ли
// оценка токенов. 0 — живого счёта ещё не было, и судить не о чем.
int ChatController::calibrationPercent() const
{
    return m_calibPrompt > 0 ? int(m_calibEst * 100 / m_calibPrompt) : 0;
}

QString ChatController::contextText() const
{
    if (m_contextWindow <= 0)
        return QString();
    // Оценка считается один раз на строку: contextPercent() зовёт contextTokens()
    // заново, а каждая такая поездка — полная сборка запроса, которую QML
    // заказывает на каждый пересчёт вёрстки.
    const int tokens = contextTokens();
    // «≈» не для красоты: цифра — оценка, а не usage сервера.
    return QStringLiteral("≈ %1 / %2 ток. · %3%")
        .arg(tokens)
        .arg(m_contextWindow)
        .arg(ContextBudget::percentOf(tokens, m_contextWindow));
}

// Сжимать есть что, когда есть что выкинуть: переписка или рабочий диалог хода.
bool ChatController::canCompact() const
{
    return isConfigured() && (m_messages.size() > 2 || !m_stepMessages.isEmpty());
}

// Цена схемы инструментов: JSON уходит модели на каждом шаге цикла, поэтому
// его надо учитывать в бюджете, иначе оценка «сколько осталось» врёт в большую
// сторону. Правила работы (ToolSchema::rules) едут в system и считаются там же
// через composeMessages — дважды одни и те же токены не складываются.
int ChatController::toolsTokens() const
{
    if (!toolsEnabled())
        return 0;
    // Команда входит в ключ: тот же проект в новом ходу может прийти
    // с /explain — схема там короче, и старая цифра соврала бы в бюджете.
    // Выключенные человеком инструменты — тоже: раньше их не было в ключе, и
    // после галочки в настройках бюджет считался по старой, полной схеме.
    const QString key = m_settings.mode + QLatin1Char('|') + m_settings.access + QLatin1Char('|') +
                        m_commandHint + QLatin1Char('|') + m_projectRoot + QLatin1Char('|') +
                        m_settings.disabledTools.join(QLatin1Char(','));
    if (m_toolsTokensKey == key)
        return m_toolsTokens;
    m_toolsTokensKey = key;
    const QJsonArray schema = toolsSchema();
    // Не только JSON текстом: сервер берёт ещё и обвязку на каждый инструмент
    // (ContextBudget::kToolOverhead) — по живому замеру это 13 токенов на
    // инструмент, плюс 200 разово за само наличие tools: ≈450 на полный набор
    // из девятнадцати сверх текста схемы.
    m_toolsTokens = ContextBudget::toolSchemaTokens(schema);
    // Цифра для живого лога: сколько инструментов и токенов стоит схема этого
    // хода. Сравнивать с полной (TestToolSchema печатает её потолок) — и есть
    // замер выигрыша подмножества той же линейкой, что у остального бюджета.
    qInfo("[INFO] SCHEMA scope=%s tools=%d tokens≈%d",
          qUtf8Printable(m_commandHint.isEmpty() ? QStringLiteral("-") : m_commandHint),
          int(schema.size()), m_toolsTokens);
    return m_toolsTokens;
}

// Кэш префикса у сервера. Неизвестно (-1) — считаем, что он есть: порог 75%
// безопаснее, а решать по одному шагу «мимо кэша» значило бы резать историю зря.
bool ChatController::promptCacheActive() const
{
    return m_promptCache != 0;
}

// Потолок вывода инструмента на этом шаге: жёсткий kToolClipLimit на большом
// окне и доля остатка окна — на маленьком (см. toolClipLimitFor). Остаток
// считается по тому же массиву, что уедет в запрос: схема инструментов в нём
// уже есть, а она на игрушечном окне и есть львиная доля.
int ChatController::toolClipLimit() const
{
    return toolClipLimitFor(m_contextWindow, contextTokens());
}

// Сжатие контекста: из запроса уходят самые старые сообщения, вместо них —
// сводка модели. Лента не меняется: сжимается то, что уйдёт, а не то, что уже
// показано. force — кнопка «Сжать контекст» (без ожидания порога).
// true — что-то выпало и ждёт сводку (запрос надо отложить).
bool ChatController::compactContext(bool force, const QJsonArray &messages)
{
    // Сеть не настроена или сводка уже в пути: вторую не просим.
    if (!isConfigured() || m_compactReply)
        return false;

    // Порог считается по тому же массиву, что уйдёт в запрос (см. postStep):
    // когда postStep не сжимает, массив уже собран — второй раз не зовём.
    const int before = contextTokensFor(messages);
    // Порог — по тому, кэширует ли сервер префикс запроса: там, где кэш есть,
    // сжатие сдвигает начало истории и убивает его, а там, где нет — каждый
    // пересланный килобайт платится полностью (см. ContextBudget).
    const bool cache = promptCacheActive();
    const int trigger = int(qint64(m_contextWindow) * ContextBudget::triggerPercent(cache) / 100);
    if (!force && before <= trigger)
        return false;

    // Сколько токенов оставляем в запросе: доля окна минус запас на ответ
    // и цена схемы инструментов — она уходит целиком, её не сжать.
    int budget = int(qint64(m_contextWindow) * ContextBudget::targetPercent(cache) / 100) -
                 toolsTokens() - ContextBudget::kAnswerReserve;
    if (budget < 512)
        budget = 512;

    // 1. Видимая история: всё до последнего вопроса заменяется сводкой.
    //    Держать в запросе и пересказ, и оригинал значило бы платить дважды.
    int lastUser = -1;
    for (int i = m_messages.size() - 1; i >= qMax(0, m_historyStart); --i) {
        if (m_messages.at(i).kind == QLatin1String("user")) {
            lastUser = i;
            break;
        }
    }
    QVector<int> droppable;
    if (lastUser > m_historyStart) {
        for (int i = m_historyStart; i < lastUser; ++i) {
            const Message &message = m_messages.at(i);
            if (message.kind != QLatin1String("user") && message.kind != QLatin1String("assistant"))
                continue;
            // Пустые заглушки и преамбулы шага в запрос и так не едут.
            if (message.text.isEmpty() || message.preamble)
                continue;
            droppable.append(i);
        }
    }

    // 2. Рабочий диалог хода. Считаем, сколько токенов уже занято тем, что
    //    точно поедет: инструкция, сводка, оставшаяся история.
    int kept = ContextBudget::textTokens(systemPrompt()) + 4;
    if (!m_contextSummary.isEmpty())
        kept += ContextBudget::textTokens(m_contextSummary) + 4;
    for (int i = droppable.isEmpty() ? m_historyStart : lastUser; i < m_messages.size(); ++i) {
        const Message &message = m_messages.at(i);
        if (message.kind != QLatin1String("user") && message.kind != QLatin1String("assistant"))
            continue;
        if (message.text.isEmpty() || message.preamble)
            continue;
        kept += ContextBudget::textTokens(message.text) + 4;
    }
    const int stepBudget = qMax(512, budget - kept);
    const ContextBudget::Cut cut = ContextBudget::dropOldest(m_stepMessages, stepBudget);

    if (droppable.isEmpty() && cut.empty())
        return false; // резать нечего: запрос и так уйдёт как есть

    const QString dump = dumpForSummary(droppable, cut.dropped);
    if (!droppable.isEmpty())
        m_historyStart = lastUser;
    // Пустой cut — это «в рабочий диалог не влезло ничего лишнего»: kept
    // в нём пуст, и присваивать его без проверки значило бы стереть шаг.
    if (!cut.empty()) {
        m_stepMessages = cut.kept;
        // Часть выводов выпала из диалога шага: «этот текст уже выше» стало
        // бы ложью, и повторное чтение снова дало бы текст.
        m_readCovers.clear();
    }
    // Выпавшие сообщения и обрезанный рабочий диалог — это другой запрос.
    touchContextState();
    m_compactBefore = before;
    qInfo("[INFO] CONTEXT compact start before=%d stepDropped=%d historyDropped=%d window=%d",
          before, int(cut.dropped.size()), int(droppable.size()), m_contextWindow);
    requestCompaction(dump);
    emit contextChanged();
    return true;
}

// Что именно выпало — текстом для сводки. Прежняя сводка идёт первой: новая
// её заменяет, и без этого факты, сжатые в прошлый раз, потерялись бы.
QString ChatController::dumpForSummary(const QVector<int> &historyRows,
                                       const QJsonArray &stepMessages) const
{
    QString dump;
    if (!m_contextSummary.isEmpty())
        dump += QStringLiteral("Сводка, сделанная раньше:\n%1\n\n").arg(m_contextSummary);

    for (int row : historyRows) {
        if (row < 0 || row >= m_messages.size())
            continue;
        const Message &message = m_messages.at(row);
        const QString text = message.text.left(kCompactEntryLimit).trimmed();
        if (text.isEmpty())
            continue;
        dump += (message.kind == QLatin1String("user") ? QStringLiteral("Пользователь: ")
                                                       : QStringLiteral("Ассистент: ")) +
                text + QStringLiteral("\n\n");
    }

    for (const QJsonValue &value : stepMessages) {
        const QJsonObject message = value.toObject();
        const QString role = message.value(QStringLiteral("role")).toString();
        const QString content = message.value(QStringLiteral("content")).toString().trimmed();
        if (role == QLatin1String("tool")) {
            dump +=
                QStringLiteral("Вывод инструмента: %1\n\n").arg(content.left(kCompactEntryLimit));
            continue;
        }
        const QJsonArray calls = message.value(QStringLiteral("tool_calls")).toArray();
        QStringList names;
        for (const QJsonValue &call : calls) {
            const QJsonObject function =
                call.toObject().value(QStringLiteral("function")).toObject();
            names.append(QStringLiteral("%1(%2)").arg(
                function.value(QStringLiteral("name")).toString(),
                function.value(QStringLiteral("arguments")).toString().left(300)));
        }
        if (!names.isEmpty())
            dump += QStringLiteral("Агент вызвал: %1\n\n").arg(names.join(QStringLiteral(", ")));
        if (!content.isEmpty())
            dump += QStringLiteral("Ассистент: %1\n\n").arg(content.left(kCompactEntryLimit));
    }
    return dump.left(kCompactDumpLimit);
}

// Запрос сводки: тот же /chat/completions, но вне шагового цикла — в историю
// шага он не попадает и в счётчики токенов хода не идёт (это не ответ на
// вопрос). Ошибка связи не ломает ход: см. applyCompaction.
void ChatController::requestCompaction(const QString &dump)
{
    const QString system =
        QStringLiteral("Ты сжимаешь историю работы агента в редакторе кода. Верни только сводку на "
                       "русском языке: что просил пользователь, какие файлы читались и правились, "
                       "что выяснилось, какие решения приняты и что осталось несделанным. Пути, "
                       "имена, номера строк и найденные причины — дословно. Не пересказывай ход "
                       "рассуждений и не повторяй вывод инструментов. Не больше 200 слов.");

    QJsonArray messages;
    messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                                {QStringLiteral("content"), system}});
    messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                {QStringLiteral("content"), dump}});
    QJsonObject body{{QStringLiteral("model"), m_settings.model},
                     {QStringLiteral("messages"), messages},
                     {QStringLiteral("stream"), false},
                     {QStringLiteral("max_tokens"), kCompactMaxTokens}};
    if (m_settings.temperature >= 0 && !reasoning())
        body.insert(QStringLiteral("temperature"), m_settings.temperature);

    QNetworkRequest request{QUrl(m_settings.baseUrl + QStringLiteral("/chat/completions"))};
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!m_settings.apiKey.isEmpty())
        request.setRawHeader(m_settings.authHeaderName(), m_settings.authHeaderValue());

    setStatus(QStringLiteral("сжимаю контекст…"));
    QNetworkReply *reply =
        m_network->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_compactReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        // Ответ устарел (новый вопрос или cancel) — молча уходим.
        if (reply != m_compactReply) {
            reply->deleteLater();
            return;
        }
        m_compactReply = nullptr;
        applyCompaction(reply);
        reply->deleteLater();
    });
}

// Сводка пришла (или не пришла). Выпавшие сообщения уже не поедут — отказаться
// от сжатия на этом шаге нельзя, поэтому неудачная сводка превращается
// в честную пометку, а не в откат истории.
void ChatController::applyCompaction(QNetworkReply *reply)
{
    const QByteArray payload = reply->readAll();
    const QJsonObject root = QJsonDocument::fromJson(payload).object();
    QString summary;
    if (reply->error() == QNetworkReply::NoError) {
        const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
        if (!choices.isEmpty())
            summary = choices.first()
                          .toObject()
                          .value(QStringLiteral("message"))
                          .toObject()
                          .value(QStringLiteral("content"))
                          .toString()
                          .trimmed();
    }
    if (summary.isEmpty())
        summary = QStringLiteral("часть переписки опущена: сводку получить не удалось "
                                 "(ошибка связи или пустой ответ)");

    m_contextSummary = summary;
    touchContextState();
    const int after = contextTokens();
    qInfo("[INFO] CONTEXT compact done before=%d after=%d window=%d", m_compactBefore, after,
          m_contextWindow);

    // Строка в ленте — только когда лента свободна: вставить служебную запись
    // ПОД «думает…» значит показать её не на месте.
    const QString note = QStringLiteral("Контекст сжат: ≈ %1 → ≈ %2 ток. Лента целиком "
                                        "осталась на экране, из запроса ушла часть истории.")
                             .arg(m_compactBefore)
                             .arg(after);
    if (!m_busy && m_answerRow < 0)
        appendMessage(QStringLiteral("notice"), note);
    else
        setStatus(note);
    emit contextChanged();

    // Автосжатие откладывало шаг — самое время его отправить.
    if (m_compactPending) {
        m_compactPending = false;
        postStep();
    }
}

// Ступень перед postStep: ушли за порог — сжимаем и ждём сводку.
bool ChatController::compactBeforeStep(const QJsonArray &messages)
{
    if (!compactContext(false, messages))
        return false;
    m_compactPending = true;
    return true;
}

// Кнопка «Сжать контекст» в окне «Информация о сессии».
void ChatController::compactNow()
{
    if (m_compactReply) {
        setStatus(QStringLiteral("сжатие уже идёт…"));
        return;
    }
    if (compactContext(true, composeMessages()))
        return;
    appendMessage(QStringLiteral("notice"),
                  QStringLiteral("Сжимать нечего: переписка короткая, из запроса ничего не "
                                 "выкинуть без потери текущего шага."));
}
