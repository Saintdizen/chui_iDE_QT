// Контроллер чата целиком: ход агента, инструменты, подтверждения,
// ask_user, отмена правок, пачки вызовов, лента. Транспорт подменён, модель
// отвечает заготовками; живой прогон — только с CHUI_AI_LIVE=1.

#include "TestCommon.h"
#include "TestSupport.h"
#include "LspFixtures.h"

using namespace test_support;

namespace {
// Ответ сервера: текст и/или вызовы инструментов.
QString chatReply(const QString &content, const QJsonArray &calls = QJsonArray())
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

QJsonObject toolCall(const QString &id, const QString &name, const QJsonObject &arguments)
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
QString chatReplyThinking(const QString &thinking, const QString &content,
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
QJsonObject askUserCall(const QString &question, const QStringList &options,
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
QJsonObject findMessage(const QJsonArray &messages, const QString &role, const QString &id)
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
int lastToolRow(const ChatController &chat)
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
int promptRowOf(const ChatController &chat)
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
AiSettings liveAiSettings()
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
QString liveAiSkipReason()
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

class TestChatController : public QObject
{
    Q_OBJECT

private slots:
    void questionWaitsInsteadOfContinuing();
    void queuedQuestionWaitsForIdle();
    // /rewrite — правка выделенного промптом: команда добавляет к системе
    // инструкцию править выделенное через edit_file, а схему не режет.
    void rewriteCommandAsksForEditFile();
    void queuedQuestionSkipsAskUserPause();
    // Уведомления о ходе: конец хода и вопрос ask_user — и выключатель в
    // настройках AI.
    void notifierSignalsTurnEnd();
    // Пресет хода: именованный набор mode|access|model|effort|density.
    void presetSwitchesWholeTurn();
    // Группировка вызовов шага: настройка вида плюс раскрытие группы.
    void stepGroupingTogglesGroup();
    // Профиль провайдера: ключ, база и модель вместе — «DeepSeek ↔ Ollama»
    // одним пунктом, а ключ в подсказке меню не виден.
    void profileSwitchesProvider();
    // Свой заголовок авторизации у шлюза: имя и префикс едут в запросе,
    // хранятся в профиле и переключаются вместе с ним.
    void authHeaderFromProfile();
    // Чек-лист проверки подключения (TASKS.md, P6): 401/403/404 с причиной
    // словами сервера, а потом дешёвый запрос на один токен — жив ли чат
    // и принимает ли сервер вызов инструментов.
    void connectionCheckNamesTheReason();
    // Признаки модели в профиле (TASKS.md, P6): профиль объявляет картинки,
    // инструменты и потолки входа/выхода — и они видны в подписи, окне и
    // бюджете ответа.
    void profileTraitsCutBudgetAndTools();
    // Выключенный инструмент: галочка в настройках, имя уходит из схемы,
    // а вызов (если модель всё же назовёт) получает отказ словами.
    void disabledToolIsRefused();
    // Точка стопа: «стоп» посреди хода запоминает правки, сделанные до него,
    // и откат возвращает файлы именно к ней.
    void stopMarkRevertsToPointOfStop();
    // http на чужую машину — не заметка, а отказ: адрес не сохраняется,
    // а локальный сервер (localhost/127.0.0.1/::1) — обычное дело.
    void httpOnlyForLocalBase();
    // Профиль из старого ai.ini с http на чужую машину виден в списке,
    // но переключение на него не уводит ключ открытым текстом.
    void legacyInsecureProfileIsRefused();
    // Переключение профиля — тоже смена сервера: сброшенный уровень
    // размышлений и ключ по открытому http сказаны словами, а не молча.
    void profileSwitchSpeaksNotes();
    // В файле разговора лежит вся переписка: права только у владельца.
    void threadsAreOwnerOnly();
    void promptCountdownTicks();
    void answerContinuesTurn();
    void emptyAnswerIsSkipped();
    // Стриминг ответа (SSE): текст дописывается в ленту по ходу потока, а
    // готовый ответ собирается из дельт — вызовы инструментов тоже (аргументы
    // приходят кусками и склеиваются по index).
    void streamingTextArrivesBeforeFinish();
    void streamingReplyCompletesTurn();
    void streamingCallArgumentsJoin();
    // Старые выводы инструментов в рабочем диалоге хода: каждый следующий шаг
    // пересылал их целиком. Теперь свежие два шага остаются как были, а старые
    // ужимаются пачкой до шапки и хвоста.
    void oldToolOutputsShrinkInLongTurn();
    // Ужимание идёт пачкой: пока старых групп меньше kStepShrinkBatch, запрос
    // дословно продолжает предыдущий — кэш префикса у сервера попадает.
    void oldToolOutputsShrinkByBatch();
    // В старой группе ужимаются и аргументы вызова: полный текст
    // write_file.content ехал до конца хода и дублировал вывод.
    void oldCallArgumentsShrinkByBatch();
    // Потолок вывода делится на пачку параллельных вызовов шага: два чтения
    // по 12 КБ давали 24 КБ в одном шаге.
    void batchOutputSharesClipLimit();
    // Окно истории — доля окна модели, а не число сообщений: старые реплики
    // выпадают по цене, а не по счёту.
    void historyWindowFitsTokenBudget();
    // Повторное чтение того же диапазона того же файла в одном ходу — шапка
    // «без изменений», а не текст заново: он уже в диалоге шага.
    void repeatedReadInTurnIsShort();
    // Контекст хода (активный файл, вложения, картинки) едет текстом только
    // в первых двух запросах хода, дальше — путь, выделение и имена.
    void contextDropsTextsOnLateSteps();
    // Блок контекста хода режется не только по 20 КБ, но и по окну модели:
    // на окне в 8К вопрос с активным файлом не влезал в окно целиком.
    void activeFileBlockFitsSmallWindow();
    // Длинный старый ответ в истории обрезается: в окно по числу сообщений
    // он попадает целиком и платится в каждом следующем вопросе.
    void longOldAnswerIsShortened();
    // Выключенный инструмент убирается из схемы и из бюджета: ключ кэша цены
    // схемы раньше его не учитывал, и счётчик врал.
    void disabledToolLeavesContextBudget();
    // Вывод инструмента на маленьком окне режется по остатку окна, а не по
    // общему потолку в 12 КБ: иначе один read_file съедает весь контекст шага.
    void smallWindowClipsToolOutput();
    // Повтор при 429/5xx и обрыве сети: шаг повторяется сам, «стоп» снимает паузу.
    void retriesAfterServerError();
    // Сервер без stream_options: поле снимается, шаг повторяется сразу.
    void usageOptOutAfterUnknownField();
    // Обрезка по max_tokens: finish_reason=length виден человеку и даёт «продолжить».
    void truncatedAnswerOffersContinue();
    // Окно истории — по отправляемым сообщениям, а не по строкам ленты.
    void historyWindowCountsOnlySentMessages();
    void timeoutSkipsQuestion();
    void staleTimeoutDoesNotCloseQuestion();
    void toolCallsAfterQuestionWaitTheirTurn();
    void staleClickAndNewTurn();
    void balanceFromServer();
    void gitDiffGoesThroughCommand();
    void findReferencesGoesThroughServer();
    void findSymbolGoesThroughServer();
    void editorContextInStepHeader();
    void editorContextSkipsFullFileWithSelection();
    void renameSymbolWritesFiles();
    void renameSymbolRefusesWhenServerSaysNo();
    void codeActionListsThenApplies();
    void callHierarchyFindsCallers();
    void callHierarchyFindsCallees();
    void callHierarchyRefusesMissingDirection();
    void editFileFormatsThroughServer();
    // Автопроверка правки: ошибки файла — в том же ответе, а не отдельным
    // шагом `diagnostics`.
    void editReportsNewDiagnostics();
    void editUndoRestoresPreviousText();
    // Стек снимков в ленте: «вернуть как было» на карточке повторяется — две
    // правки одного файла откатываются на шаг глубже по одному нажатию.
    void toolUndoStepsBackTwice();
    // Список разговоров идёт от свежего к старому: последний разговор — первым.
    void threadsListNewestFirst();
    // Переименование — не продолжение разговора: чужой открытый разговор
    // от него в текущий проект не переезжает, а имя ложится в файл даже без ленты.
    void renameOpenForeignThreadKeepsProject();
    // Параллельные read-only вызовы шага: карточки и ответы инструментов — в
    // порядке вызовов, а шаг всё равно один.
    void parallelReadCallsKeepOrder();
    // Пачка рвётся на записи: правка ждёт ответов чтения того же шага.
    void parallelBatchStopsAtWrite();
    // Правка своего вопроса и «ещё раз»: откат ленты до строки вопроса — без
    // второй пары «вопрос-ответ» в истории (rewindToQuestion).
    void editQuestionRewindsTurn();
    void retryQuestionKeepsOneRow();
    // Вложения вопроса живут в строке и в файле треда: «ещё раз» и правка
    // собирают картинки заново — в том числе из перечитанного разговора.
    void attachmentsSurviveRestart();
    // Незавершённый ход: рабочий диалог шага в файле треда и «продолжить»
    // после перезапуска — без повтора уже сделанных вызовов.
    void resumeTurnContinuesInterruptedTurn();
    // Ревизия правок хода: список файлов, дифф против снимка и «вернуть весь ход».
    void turnWritesListAndRevert();
    // «Вернуть весь ход», когда один файл правили дважды: обе правки откатываются.
    void revertTurnUndoesSameFileTwice();
    // Дифф у самой карточки шага и «оставить как есть».
    void toolDiffOpensAndAccepts();
    // Поиск по переписке: строки ленты, сниппет с окном и подсветкой.
    void searchFindsMessagesInFeed();
    // Правила проекта (AGENTS.md) едут в system — и оговоркой о том, что режим
    // и доступ главнее при расхождении.
    void agentsRulesTravelInSystem();
    // Один запрос — одна сборка сообщений: тело и бюджет делят массив (P5).
    void oneRequestBuildsMessagesOnce();
    // Оценка контекста с запоминанием: пока запрос не менялся, повторные зовы
    // (счётчик вёрстки, потолок вывода) не собирают его заново.
    void contextTokensCachedUntilStateChanges();
    // Правила проекта сверяются с диском не чаще раза в секунду: правка
    // AGENTS.md доезжает до цифры бюджета после перепроверки, а не мгновенно.
    void rulesChangeReachesContextBudget();
    // Треды: файл на разговор, переключение, заголовок и итог токенов по треду.
    void threadsSwitchAndPersist();
    // Поиск по разговорам: заголовок и текст строк, со строкой совпадения.
    void searchThreadsByText();
    // Треды по проектам: в шапке файла лежит корень, с которым работал агент.
    void threadsFilteredByProject();
    // Переименование заголовка — и открытого разговора, и закрытого — переживает перечитывание.
    void renameThreadKeepsTitle();
    void diagnosticsReachModel();
    void diagnosticsPullsFromServer();
    void webAnswerReachesModel();
    void webFetchReturnsPageText();
    void webFetchEncodesPathWithSpace();
    void webFetchKeepsHttpError();
    void webFetchFollowsRedirectByHand();
    void webFetchFollowsEncodedRedirect();
    void webFetchRefusesPrivateRedirect();
    void webFetchCapsBody();
    void webFetchReportsNetworkError();
    void webFetchTimesOut();
    void webFetchStopsAtTurnBudget();
    void webFetchSpendsTimeBudget();
    void webAnswerReportsBrokenJson();
    void webNeedsFullAccess();
    void confirmModeAsksBeforeWrite();
    void confirmModeSkipsReadOnlyCalls();
    void confirmModeRefusalGoesBackToModel();
    void confirmModeTimeoutDeniesCall();
    void confirmSessionApprovalSkipsNextQuestion();
    void confirmAlwaysApprovalPersistsToDisk();
    void confirmRulesAddAndRemove();
    // Браузер — в том же разряде, что сеть и run_command: процесс, чужие
    // скрипты, исходящий трафик. Проверяется без Chrome: отказ и карточка
    // случаются раньше запуска процесса (живой браузер — TestBrowserSession).
    void browserRefusedWhenAsking();
    void browserWaitsForApproval();
    void autoCompactsOverBudget();
    void compactNowSummarizesHistory();
    void toolRulesTravelInSystem();
    void effortSelectsReasoningModel();
    void reasoningEffortGoesToRequest();
    void reasoningRemembersPreviousModel();
    void effortBudgetClampsToWindow();
    void clampedBudgetNoteRepeatsEachTurn();
    void levelResetSpeaksWords();
    void thinkingCapabilityComesFromServer();
    void thinkingStaysInTheLadder();
    // Живой прогон сети (CHUI_AI_LIVE=1): зовёт ли модель web_fetch сама,
    // хватает ли ей 12 КБ текста с шапкой и сколько это стоит по времени.
    // Объявлен раньше соседнего живого слота намеренно: тот снимает
    // CHUI_AI_LIVE перед test_command (рекурсия), и после него этот бы пропустился.
    void liveModelFetchesPage();
    // Живой прогон (CHUI_AI_LIVE=1): зовёт ли модель diagnostics и test_command
    // после правки .cpp — правило едет в system, но проверки не было.
    void liveEditThenDiagnosticsAndTests();
    // Живой pull-сервер на языке из реестра (CHUI_LSP_LIVE=1): шаг `diagnostics`
    // получает ошибку ответом на textDocument/diagnostic, а не заглушкой.
    void liveDiagnosticsPullFromServer();
};

// Вопрос — пауза шага: busy = false, второй запрос не уходит, карточка ждёт.
void TestChatController::questionWaitsInsteadOfContinuing()
{
    ChatFixture f;
    f.network.replies = {
        chatReply("", {askUserCall(QStringLiteral("Какой файл править?"),
                                   {QStringLiteral("a.cpp"), QStringLiteral("b.cpp")})}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());

    QCOMPARE(f.network.requests.size(), 1);
    QVERIFY(!f.chat->busy());
    QVERIFY(f.chat->promptTimeoutMs() > 0);

    const int row = f.promptRow();
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::TextRole).toString(),
             QStringLiteral("Какой файл править?"));
    QCOMPARE(f.role(row, ChatController::PromptOptionsRole).toStringList(),
             (QStringList{QStringLiteral("a.cpp"), QStringLiteral("b.cpp")}));
    QCOMPARE(f.role(row, ChatController::PendingRole).toBool(), true);
    QCOMPARE(f.role(row, ChatController::PromptAnsweredRole).toBool(), false);
}

// Вопрос, набранный в занятом ходе, не выбрасывается молча: он лежит в очереди
// и уходит сам, когда ход закончился (TASKS.md: «Очередь сообщений в занятом
// ходе»). Проверяется без окна — по телам запросов и busyChanged.
void TestChatController::queuedQuestionWaitsForIdle()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("первый")), chatReply(QStringLiteral("второй"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос 1")}});
    QVERIFY(f.chat->busy());
    QCOMPARE(f.chat->queuedText(), QString());

    // Enter в занятом ходе: наружу ничего не уходит, а текст виден композеру
    // (в QML — panel.queuedHint) — вопрос не теряется с концом поля ввода.
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("  вопрос 2 ")},
                                    {QStringLiteral("command"), QStringLiteral("/review")}});
    QCOMPARE(f.chat->queuedText(), QStringLiteral("вопрос 2"));
    QCOMPARE(f.network.requests.size(), 1);

    // Ход кончился — очередь ушла сама, тем же путём, что и обычный вопрос.
    QTRY_COMPARE(f.network.requests.size(), 2);
    QCOMPARE(f.chat->queuedText(), QString());
    const QJsonArray sent = f.lastMessages();
    QVERIFY(!sent.isEmpty());
    QCOMPARE(sent.last().toObject().value(QStringLiteral("role")).toString(),
             QStringLiteral("user"));
    QCOMPARE(sent.last().toObject().value(QStringLiteral("content")).toString(),
             QStringLiteral("вопрос 2"));
    // Ушёл весь запрос, а не один текст: команда /review режет схему инструментов,
    // и edit_file в ней уже нет (см. TestToolSchema::scopeDropsUnneededTools).
    const QJsonArray tools = QJsonDocument::fromJson(f.network.requests.last())
                                 .object()
                                 .value(QStringLiteral("tools"))
                                 .toArray();
    QStringList names;
    for (const QJsonValue &value : tools) {
        names.append(value.toObject()
                         .value(QStringLiteral("function"))
                         .toObject()
                         .value(QStringLiteral("name"))
                         .toString());
    }
    QVERIFY(!names.contains(QStringLiteral("edit_file")));
    QTRY_VERIFY(!f.chat->busy());
    QTRY_VERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("вопрос 2")));
}

// /rewrite — правка выделенного промптом. Человек выбрал код в редакторе и
// написал просьбу: правка идёт обычным ходом агента (edit_file), поэтому у неё
// сразу есть снимок, дифф ленты и «Вернуть как было». Здесь проверяется то, что
// решает C++, а не QML: инструкция к системе и целая схема (в /review записи нет
// вовсе — там правка была бы ошибкой).
void TestChatController::rewriteCommandAsksForEditFile()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{
        {QStringLiteral("text"), QStringLiteral("сделай snake_case")},
        {QStringLiteral("command"), QStringLiteral("/rewrite")},
        {QStringLiteral("editor"),
         QVariantMap{{QStringLiteral("path"), f.project.filePath(QStringLiteral("a.cpp"))},
                     {QStringLiteral("from"), 3},
                     {QStringLiteral("to"), 5},
                     {QStringLiteral("empty"), false},
                     {QStringLiteral("text"), QStringLiteral("int Value;")}}}});
    QTRY_COMPARE(f.network.requests.size(), 1);

    const QJsonArray messages = f.lastMessages();
    QVERIFY(!messages.isEmpty());
    // Инструкция к команде живёт в системе запроса (role = system, текст в content).
    const QJsonObject first = messages.first().toObject();
    QCOMPARE(first.value(QStringLiteral("role")).toString(), QStringLiteral("system"));
    const QString system = first.value(QStringLiteral("content")).toString();
    QVERIFY2(system.contains(QStringLiteral("/rewrite")), qPrintable(system));
    QVERIFY2(system.contains(QStringLiteral("edit_file")), qPrintable(system));

    // Схема полная: без edit_file команда не смогла бы править файл вовсе.
    QStringList names;
    for (const QJsonValue &value : f.lastRequest().value(QStringLiteral("tools")).toArray()) {
        names.append(value.toObject()
                         .value(QStringLiteral("function"))
                         .toObject()
                         .value(QStringLiteral("name"))
                         .toString());
    }
    QVERIFY2(names.contains(QStringLiteral("edit_file")), qPrintable(names.join(QLatin1Char(','))));
    QTRY_VERIFY(!f.chat->busy());
}

// Пауза ask_user — тоже busy = false, но ход жив: отложенный вопрос не должен
// снимать карточку, на которую человек ещё не ответил. Ждём настоящего конца.
void TestChatController::queuedQuestionSkipsAskUserPause()
{
    ChatFixture f;
    f.network.replies = {
        chatReply(QString(), {askUserCall(QStringLiteral("Править?"), {QStringLiteral("да")})}),
        chatReply(QStringLiteral("готово")), chatReply(QStringLiteral("третий"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос 1")}});
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос 2")}});
    QCOMPARE(f.chat->queuedText(), QStringLiteral("вопрос 2"));

    QTRY_VERIFY(f.chat->promptPending());
    // Вопрос ждёт: очередь стоит, карточка жива, нового хода нет.
    QTest::qWait(150);
    QCOMPARE(f.network.requests.size(), 1);
    QVERIFY(f.chat->promptPending());
    QCOMPARE(f.chat->queuedText(), QStringLiteral("вопрос 2"));

    // Ответ закрывает вопрос, ход доходит до конца — только тогда очередь уходит.
    const int row = f.promptRow();
    f.chat->answerPrompt(row, QStringLiteral("да"));
    QTRY_COMPARE(f.network.requests.size(), 3);
    QCOMPARE(f.chat->queuedText(), QString());
    QTRY_VERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("вопрос 2")));
}

// Уведомления: тихий сигнал на конец хода и на вопрос ask_user, и только когда
// они включены в настройках AI. Показ подменён — рабочий стол не нужен
// (TASKS.md: «Уведомление о конце хода и о вопросе ask_user»).
void TestChatController::notifierSignalsTurnEnd()
{
    ChatFixture f;
    Notifier notifier;
    QStringList shown;
    notifier.setPresenter([&shown](const QString &title, const QString &body) {
        shown.append(title + QStringLiteral(": ") + body);
    });
    notifier.attach(f.chat.get());

    f.network.replies = {chatReply(QStringLiteral("готово")), chatReply(QStringLiteral("ладно"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(shown.size(), 1);
    QVERIFY2(shown.first().startsWith(QStringLiteral("ход закончен")), qPrintable(shown.first()));

    // Выключатель в настройках AI: тишина.
    QVERIFY(f.chat->notify());
    f.chat->setNotify(false);
    QVERIFY(!f.chat->notify());
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(shown.size(), 1);
    f.chat->setNotify(true);

    // Пауза ask_user — это «ждёт ответа», а не «ход закончен»: busy гаснет,
    // но ход жив.
    f.network.replies = {
        chatReply(QString(), {askUserCall(QStringLiteral("Править?"), {QStringLiteral("да")})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("правь")}});
    QTRY_VERIFY(f.chat->promptPending());
    QCOMPARE(shown.size(), 2);
    QVERIFY2(shown.last().startsWith(QStringLiteral("агент ждёт ответа")),
             qPrintable(shown.last()));

    // Ответ закрывает вопрос, ход идёт до конца — и только там звонит снова.
    f.chat->answerPrompt(f.promptRow(), QStringLiteral("да"));
    QTRY_COMPARE(shown.size(), 3);
    QVERIFY2(shown.last().startsWith(QStringLiteral("ход закончен")), qPrintable(shown.last()));
}

// Пресет хода — именованный набор mode|access|model|effort|density: одна
// пилюля композера переключает всё сразу, а ручная правка любого значения
// снимает имя набора (TASKS.md: решено — пресет помнит и модель).
void TestChatController::presetSwitchesWholeTurn()
{
    ChatFixture f;
    QVERIFY(f.chat->preset().isEmpty());
    f.chat->setMode(QStringLiteral("agent"));
    f.chat->setAccess(QStringLiteral("full"));
    f.chat->setEffort(QStringLiteral("medium"));
    f.chat->setDensity(QStringLiteral("detailed"));
    f.chat->savePreset(QStringLiteral("быстрый"));
    QCOMPARE(f.chat->preset(), QStringLiteral("быстрый"));
    // Уровень «средний» включает модель с размышлениями — в набор уйдёт уже
    // она, а не быстрая модель фикстуры.
    const QString presetModel = f.chat->modelName();
    QVERIFY(presetModel != QStringLiteral("test-model"));

    // Меню пилюли: «свой набор» плюс сохранённый; состав — в подсказке.
    QVariantList options = f.chat->presetOptions();
    QCOMPARE(options.size(), 2);
    QCOMPARE(options.at(0).toMap().value(QStringLiteral("key")).toString(), QString());
    QCOMPARE(options.at(1).toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("быстрый"));
    QVERIFY2(options.at(1)
                 .toMap()
                 .value(QStringLiteral("hint"))
                 .toString()
                 .contains(QStringLiteral("agent")),
             qPrintable(options.at(1).toMap().value(QStringLiteral("hint")).toString()));

    // Ручная правка — это уже свой набор: имя снимается, значения остаются.
    f.chat->setMode(QStringLiteral("ask"));
    QVERIFY(f.chat->preset().isEmpty());
    QCOMPARE(f.chat->access(), QStringLiteral("full"));

    // Применение набора возвращает всё сразу, включая модель.
    f.chat->setModelName(QStringLiteral("other-model"));
    f.chat->setPreset(QStringLiteral("быстрый"));
    QCOMPARE(f.chat->preset(), QStringLiteral("быстрый"));
    QCOMPARE(f.chat->mode(), QStringLiteral("agent"));
    QCOMPARE(f.chat->access(), QStringLiteral("full"));
    QCOMPARE(f.chat->effort(), QStringLiteral("medium"));
    QCOMPARE(f.chat->density(), QStringLiteral("detailed"));
    QCOMPARE(f.chat->modelName(), presetModel);

    // Набор живёт в ai.ini: новый контроллер (тот же файл) его видит.
    {
        ChatController again;
        QCOMPARE(again.preset(), QStringLiteral("быстрый"));
        QCOMPARE(again.presetOptions().size(), 2);
    }

    // Удаление: пункт исчезает из меню, а если набор был активным — и имя.
    QVERIFY(f.chat->removePreset(QStringLiteral("быстрый")));
    QVERIFY(f.chat->preset().isEmpty());
    QCOMPARE(f.chat->presetOptions().size(), 1);
    QVERIFY(!f.chat->removePreset(QStringLiteral("быстрый")));
}

// Группировка вызовов шага (TASKS.md, P6): настройка вида (off | withThinking |
// always) пишется в ai.ini, а раскрытие группы живёт на первом вызове группы
// и приходит ленте ролью toolGroupExpanded.
void TestChatController::stepGroupingTogglesGroup()
{
    ChatFixture f;
    QCOMPARE(f.chat->stepGrouping(), QStringLiteral("off"));
    f.chat->setStepGrouping(QStringLiteral("ALWAYS"));
    QCOMPARE(f.chat->stepGrouping(), QStringLiteral("always"));
    QCOMPARE(AiSettings::load().stepGrouping, QStringLiteral("always"));
    // Незнакомое значение — прежний вид, а не что попало.
    f.chat->setStepGrouping(QStringLiteral("чепуха"));
    QCOMPARE(f.chat->stepGrouping(), QStringLiteral("off"));

    // Два вызова подряд в одном шаге — это группа.
    f.chat->setMode(QStringLiteral("agent"));
    f.chat->setAccess(QStringLiteral("full"));
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_a"), QStringLiteral("list_dir"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral(".")}}),
                   toolCall(QStringLiteral("call_b"), QStringLiteral("list_dir"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral(".")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 30000);

    const int fresh = lastToolRow(*f.chat);
    const int head = fresh - 1; // первый вызов группы старше свежего
    QCOMPARE(f.role(head, ChatController::KindRole).toString(), QStringLiteral("tool"));
    QCOMPARE(f.role(fresh, ChatController::KindRole).toString(), QStringLiteral("tool"));
    // По умолчанию группа свёрнута; переключает её первый вызов группы.
    QVERIFY(!f.role(head, ChatController::GroupExpandedRole).toBool());
    f.chat->toggleGroup(head);
    QVERIFY(f.role(head, ChatController::GroupExpandedRole).toBool());
    QVERIFY(!f.role(fresh, ChatController::GroupExpandedRole).toBool());
    f.chat->toggleGroup(head);
    QVERIFY(!f.role(head, ChatController::GroupExpandedRole).toBool());
}

// Профиль провайдера — ключ, база и модель вместе (TASKS.md, P2.6): пресет
// хода помнит режим и глубину, но не сервер, поэтому «DeepSeek ↔ Ollama» был
// правкой базы руками. Здесь: переключение одним пунктом, подсказка без ключа,
// имя снимается ручной правкой и всё это живёт в том же ai.ini.
// Заметка про открытый http — единственная защита от отправки ключа по
// открытому каналу, и проверка была перевёрнута: молчала на «http://» и
// ругалась на «https://». Теста не было ни одного — ни на один случай.
void TestChatController::httpOnlyForLocalBase()
{
    ChatFixture f;

    // http на чужую машину — адрес не принимается вовсе: ключ уходит в
    // заголовке каждого запроса, и по открытому проводу его видно целиком.
    // Ничего не меняется (иначе ключ нового сервера ушёл бы на старый адрес),
    // заметка говорит, почему.
    f.chat->applySettings(QStringLiteral("test-key"), QStringLiteral("https://api.deepseek.com"),
                          QStringLiteral("test-model"), 0, -1);
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("https://api.deepseek.com"));
    QVERIFY(f.chat->settingsNote().contains(QStringLiteral("сохранено в")));

    f.chat->applySettings(QStringLiteral("other-key"), QStringLiteral("http://api.example.com"),
                          QStringLiteral("other-model"), 0, -1);
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("https://api.deepseek.com"));
    QCOMPARE(f.chat->apiKey(), QStringLiteral("test-key"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("test-model"));
    QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("только по https")),
             qPrintable(f.chat->settingsNote()));
    QVERIFY(f.chat->settingsNote().contains(QStringLiteral("api.example.com")));

    // Своя сеть (192.168.*, 10.*) — тоже другая машина, ключ шёл бы по проводу.
    for (const QString &remote :
         {QStringLiteral("http://192.168.1.50:8000/v1"), QStringLiteral("http://10.0.0.7"),
          QStringLiteral("http://[fd00::1]:8080"), QStringLiteral("ftp://example.com")}) {
        f.chat->applySettings(QStringLiteral("test-key"), remote, QStringLiteral("test-model"), 0,
                              -1);
        QCOMPARE(f.chat->baseUrl(), QStringLiteral("https://api.deepseek.com"));
        QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("только по https")),
                 qPrintable(remote + QStringLiteral(": ") + f.chat->settingsNote()));
    }

    // Локальный сервер по http — обычное дело (ollama, llama.cpp): адрес
    // сохраняется, отказа в заметке нет.
    for (const QString &local :
         {QStringLiteral("http://127.0.0.1:11434"), QStringLiteral("http://localhost:8080"),
          QStringLiteral("http://[::1]:8000/v1")}) {
        f.chat->applySettings(QStringLiteral("test-key"), local, QStringLiteral("test-model"), 0,
                              -1);
        QCOMPARE(f.chat->baseUrl(), local);
        QVERIFY2(!f.chat->settingsNote().contains(QStringLiteral("только по https")),
                 qPrintable(local + QStringLiteral(": ") + f.chat->settingsNote()));
        QVERIFY(f.chat->settingsNote().contains(QStringLiteral("сохранено в")));
    }

    // https — как надо: адрес сохранён.
    f.chat->applySettings(QStringLiteral("test-key"), QStringLiteral("https://api.deepseek.com/"),
                          QStringLiteral("test-model"), 0, -1);
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("https://api.deepseek.com"));
    QVERIFY(!f.chat->settingsNote().contains(QStringLiteral("только по https")));
}

// Переключение профиля — тоже смена сервера: быстрый профиль гасит «Высокую»
// (сказать словами), а профиль с http на чужую машину не переключается вовсе.
void TestChatController::profileSwitchSpeaksNotes()
{
    ChatFixture f;
    // Профиль локального сервера: http на 127.0.0.1 — законный адрес.
    f.chat->applySettings(QStringLiteral("lan-key"), QStringLiteral("http://127.0.0.1:11434/v1"),
                          QStringLiteral("deepseek-flash"), 0, -1);
    f.chat->saveProfile(QStringLiteral("LAN"));
    f.chat->applySettings(QStringLiteral("test-key"), QStringLiteral("https://api.deepseek.com"),
                          QStringLiteral("deepseek-v4-pro"), 0, -1);
    f.chat->saveProfile(QStringLiteral("DeepSeek"));
    QVERIFY(f.chat->reasoning());
    f.chat->setEffort(QStringLiteral("high"));
    QCOMPARE(f.chat->effort(), QStringLiteral("high"));

    f.chat->setProfile(QStringLiteral("LAN"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-flash"));
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("http://127.0.0.1:11434/v1"));
    QCOMPARE(f.chat->effort(), QStringLiteral("auto"));
    QVERIFY2(f.chat->settingsNote().startsWith(QStringLiteral("профиль «LAN»: 127.0.0.1")),
             qPrintable(f.chat->settingsNote()));
    QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("уровень размышлений сброшен")),
             qPrintable(f.chat->settingsNote()));
    QVERIFY2(!f.chat->settingsNote().contains(QStringLiteral("только по https")),
             qPrintable(f.chat->settingsNote()));

    // Обратно — https и думающая модель: лишних строк в заметке нет.
    f.chat->setProfile(QStringLiteral("DeepSeek"));
    QVERIFY2(!f.chat->settingsNote().contains(QStringLiteral("только по https")),
             qPrintable(f.chat->settingsNote()));
    QVERIFY2(!f.chat->settingsNote().contains(QStringLiteral("уровень размышлений сброшен")),
             qPrintable(f.chat->settingsNote()));
}

// Старый ai.ini мог хранить профиль с http на чужую машину: он остаётся в
// списке (человек видит свой адрес и правит его), но переключение на него
// не уводит ключ этого профиля открытым текстом и не подменяет базу.
void TestChatController::legacyInsecureProfileIsRefused()
{
    ChatFixture f;
    f.chat->applySettings(QStringLiteral("test-key"), QStringLiteral("https://api.deepseek.com"),
                          QStringLiteral("deepseek-flash"), 0, -1);
    f.chat->saveProfile(QStringLiteral("DeepSeek"));

    QTemporaryDir config;
    QVERIFY(config.isValid());
    const QString path = config.filePath(QStringLiteral("ai.ini"));
    {
        QSettings ini(path, QSettings::IniFormat);
        ini.beginGroup(QStringLiteral("ai"));
        ini.setValue(QStringLiteral("baseUrl"), QStringLiteral("https://api.deepseek.com"));
        ini.setValue(QStringLiteral("apiKey"), QStringLiteral("test-key"));
        ini.setValue(QStringLiteral("model"), QStringLiteral("deepseek-flash"));
        ini.beginWriteArray(QStringLiteral("profiles"));
        ini.setArrayIndex(0);
        ini.setValue(QStringLiteral("name"), QStringLiteral("DeepSeek"));
        ini.setValue(QStringLiteral("baseUrl"), QStringLiteral("https://api.deepseek.com"));
        ini.setValue(QStringLiteral("apiKey"), QStringLiteral("test-key"));
        ini.setValue(QStringLiteral("model"), QStringLiteral("deepseek-flash"));
        ini.setArrayIndex(1);
        ini.setValue(QStringLiteral("name"), QStringLiteral("LAN"));
        ini.setValue(QStringLiteral("baseUrl"), QStringLiteral("http://192.168.1.50:8000/v1"));
        ini.setValue(QStringLiteral("apiKey"), QStringLiteral("lan-key"));
        ini.setValue(QStringLiteral("model"), QStringLiteral("other-model"));
        ini.endArray();
        ini.endGroup();
    }

    const QByteArray saved = qgetenv("CHUI_AI_INI");
    qputenv("CHUI_AI_INI", path.toUtf8());
    ChatController chat;
    chat.setTransport(&f.network);

    // Профиль виден в списке со своим адресом — правится он в ai.ini руками.
    QStringList hints;
    for (const QVariant &item : chat.profileOptions())
        hints << item.toMap().value(QStringLiteral("hint")).toString();
    QVERIFY2(hints.join(QLatin1Char('|')).contains(QStringLiteral("192.168.1.50")),
             qPrintable(hints.join(QLatin1Char('|'))));

    chat.setProfile(QStringLiteral("LAN"));
    QCOMPARE(chat.profile(), QString());
    QCOMPARE(chat.baseUrl(), QStringLiteral("https://api.deepseek.com"));
    QCOMPARE(chat.apiKey(), QStringLiteral("test-key"));
    QCOMPARE(chat.modelName(), QStringLiteral("deepseek-flash"));
    QVERIFY2(chat.settingsNote().contains(QStringLiteral("только по https")),
             qPrintable(chat.settingsNote()));
    QVERIFY2(chat.settingsNote().contains(QStringLiteral("192.168.1.50")),
             qPrintable(chat.settingsNote()));

    qunsetenv("CHUI_AI_INI");
    if (!saved.isEmpty())
        qputenv("CHUI_AI_INI", saved);
}

// Файл разговора — это вся переписка: вопросы, ответы и вывод команд. По umask
// 022 каталог получался 0755, а файл 0644: читаемо любому пользователю.
void TestChatController::threadsAreOwnerOnly()
{
#ifdef Q_OS_WIN
    QSKIP("на Windows права закрывает профиль пользователя");
#else
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    const QString id = QStringLiteral("rights");
    QVERIFY(
        ChatThreads::write(id, QJsonObject{{QStringLiteral("messages"), QJsonArray{}}}, nullptr));
    const QString dir = ChatThreads::dirPath();
    const QString file = ChatThreads::path(id);

    qunsetenv("CHUI_HISTORY_DIR");
    if (!savedDir.isEmpty())
        qputenv("CHUI_HISTORY_DIR", savedDir);

    QVERIFY(!file.isEmpty());
    QVERIFY2(ownerOnlyPermissions(dir, true), qPrintable(dir));
    QVERIFY2(ownerOnlyPermissions(file, false), qPrintable(file));
#endif
}

void TestChatController::profileSwitchesProvider()
{
    ChatFixture f;
    QVERIFY(f.chat->profile().isEmpty());
    QCOMPARE(f.chat->profileOptions().size(), 1);

    // Первый профиль — как есть: ключ, база (с хвостовой косой — она должна
    // уйти) и модель.
    f.chat->applySettings(QStringLiteral("deepseek-key"),
                          QStringLiteral("https://api.deepseek.com/"),
                          QStringLiteral("deepseek-flash"), 0, -1);
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("https://api.deepseek.com"));
    f.chat->saveProfile(QStringLiteral("DeepSeek"));
    QCOMPARE(f.chat->profile(), QStringLiteral("DeepSeek"));

    // Второй — своя база без ключа: локальный сервер.
    f.chat->applySettings(QString(), QStringLiteral("http://127.0.0.1:11434"),
                          QStringLiteral("qwen3:8b"), 0, -1);
    QVERIFY(f.chat->profile().isEmpty()); // ручная правка снимает имя
    f.chat->saveProfile(QStringLiteral("Ollama"));
    QCOMPARE(f.chat->profile(), QStringLiteral("Ollama"));

    // Меню: «свои настройки» плюс два профиля. Подсказка — хост и модель;
    // ключа в ней нет ни у одного пункта.
    const QVariantList options = f.chat->profileOptions();
    QCOMPARE(options.size(), 3);
    QCOMPARE(options.at(0).toMap().value(QStringLiteral("key")).toString(), QString());
    QCOMPARE(options.at(1).toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("DeepSeek"));
    QCOMPARE(options.at(1).toMap().value(QStringLiteral("hint")).toString(),
             QStringLiteral("api.deepseek.com · deepseek-flash"));
    QCOMPARE(options.at(2).toMap().value(QStringLiteral("hint")).toString(),
             QStringLiteral("127.0.0.1:11434 · qwen3:8b"));
    for (const QVariant &item : options)
        QVERIFY(!item.toMap()
                     .value(QStringLiteral("hint"))
                     .toString()
                     .contains(QStringLiteral("deepseek-key")));

    // Переключение — сразу всё три значения.
    f.chat->setProfile(QStringLiteral("deepseek")); // имя без регистра
    QCOMPARE(f.chat->profile(), QStringLiteral("DeepSeek"));
    QCOMPARE(f.chat->apiKey(), QStringLiteral("deepseek-key"));
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("https://api.deepseek.com"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-flash"));

    // Профиль живёт в ai.ini: новый контроллер (тот же файл) его видит.
    {
        ChatController again;
        QCOMPARE(again.profile(), QStringLiteral("DeepSeek"));
        QCOMPARE(again.apiKey(), QStringLiteral("deepseek-key"));
        QCOMPARE(again.profileOptions().size(), 3);
    }

    // «Свои настройки» — имя только снимается, значения остаются.
    f.chat->setProfile(QString());
    QVERIFY(f.chat->profile().isEmpty());
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("https://api.deepseek.com"));

    // Переключение туда-обратно возвращает ту же базу без ключа.
    f.chat->setProfile(QStringLiteral("Ollama"));
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("http://127.0.0.1:11434"));
    QVERIFY(f.chat->apiKey().isEmpty());

    // Во время хода профиль не переключается: tool_call из ответа одного сервера
    // другому не отправить (у него свои id вызовов) — отказ словами, а не 400.
    f.network.replies = {chatReply(
        "", {askUserCall(QStringLiteral("Какой файл править?"), {QStringLiteral("a.cpp")})})};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    f.chat->setProfile(QStringLiteral("DeepSeek"));
    QCOMPARE(f.chat->baseUrl(), QStringLiteral("http://127.0.0.1:11434"));
    QCOMPARE(f.chat->profile(), QStringLiteral("Ollama"));
    QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("идёт ход")),
             qPrintable(f.chat->settingsNote()));
    f.chat->cancel();

    // Удаление: пункт исчезает из меню, активный — снимает и имя.
    QVERIFY(f.chat->removeProfile(QStringLiteral("Ollama")));
    QVERIFY(f.chat->profile().isEmpty());
    QCOMPARE(f.chat->profileOptions().size(), 2);
    QVERIFY(!f.chat->removeProfile(QStringLiteral("Ollama")));
}

// Свой заголовок авторизации (TASKS.md, волна 3): шлюз просит «X-Api-Key»
// без префикса или «Authorization: Token …». Заголовок — часть профиля:
// переключение сервера меняет и его, а не только ключ и базу.
void TestChatController::authHeaderFromProfile()
{
    ChatFixture f;
    // По умолчанию — как раньше: Authorization: Bearer <ключ>.
    QCOMPARE(f.chat->authHeader(), QString());
    QCOMPARE(f.chat->authPrefix(), QStringLiteral("Bearer "));
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(!f.chat->busy() && !f.network.headers.isEmpty());
    QCOMPARE(f.network.headers.last().rawHeader("Authorization"), QByteArray("Bearer test-key"));

    // Шлюз со своим именем и без префикса: ключ уходит голым.
    f.chat->setAuthHeader(QStringLiteral("X-Api-Key"));
    f.chat->setAuthPrefix(QString());
    f.network.replies = {chatReply(QStringLiteral("ещё раз"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("раз")}});
    QTRY_VERIFY(!f.chat->busy() && f.network.headers.size() >= 2);
    const QNetworkRequest sent = f.network.headers.last();
    QCOMPARE(sent.rawHeader("X-Api-Key"), QByteArray("test-key"));
    QVERIFY(!sent.hasRawHeader("Authorization"));

    // Профиль забирает заголовок с собой: своя правка ключа/базы снимает имя
    // профиля, переключение — возвращает и ключ, и заголовок.
    f.chat->saveProfile(QStringLiteral("Gateway"));
    QCOMPARE(f.chat->profile(), QStringLiteral("Gateway"));
    f.chat->applySettings(QStringLiteral("other-key"), QStringLiteral("http://127.0.0.1:9"),
                          QStringLiteral("test-model"), 0, -1);
    QVERIFY(f.chat->profile().isEmpty());
    // Ручная правка настроек заголовок не трогает: он его и не меняла.
    QCOMPARE(f.chat->authHeader(), QStringLiteral("X-Api-Key"));
    f.chat->setAuthHeader(QString());
    f.chat->setAuthPrefix(QStringLiteral("Bearer "));
    f.chat->setProfile(QStringLiteral("Gateway"));
    QCOMPARE(f.chat->apiKey(), QStringLiteral("test-key"));
    QCOMPARE(f.chat->authHeader(), QStringLiteral("X-Api-Key"));
    QCOMPARE(f.chat->authPrefix(), QString());

    // И с диска: новый контроллер видит тот же профиль и тот же заголовок.
    {
        ChatController again;
        QCOMPARE(again.profile(), QStringLiteral("Gateway"));
        QCOMPARE(again.authHeader(), QStringLiteral("X-Api-Key"));
        QCOMPARE(again.authPrefix(), QString());
    }

    // Проверка связи тоже идёт своим заголовком, а не только чат.
    f.network.replies = {FakeReplySpec()};
    f.chat->setAuthHeader(QStringLiteral("X-Api-Key"));
    f.chat->setAuthPrefix(QStringLiteral("Token "));
    f.chat->testConnection();
    QTRY_VERIFY(!f.network.headers.isEmpty());
    QCOMPARE(f.network.headers.last().rawHeader("X-Api-Key"), QByteArray("Token test-key"));

    // Голые правила заголовка — на самой структуре: пустое имя и префикс
    // значат умолчания, а не пустые строки в запросе.
    AiSettings defaults;
    defaults.apiKey = QStringLiteral("k");
    QCOMPARE(defaults.authHeaderName(), QByteArray("Authorization"));
    QCOMPARE(defaults.authHeaderValue(), QByteArray("Bearer k"));
    defaults.authHeader = QStringLiteral("  X-Token  ");
    defaults.authPrefix.clear();
    QCOMPARE(defaults.authHeaderName(), QByteArray("X-Token"));
    QCOMPARE(defaults.authHeaderValue(), QByteArray("k"));
}

// Проверка подключения (TASKS.md, P6): отказ называет причину, а не «ошибка
// запроса». Код даёт подсказку (ключ, адрес и тип API, политика), тело —
// слова сервера. /models говорит про ключ и список моделей, дешёвый запрос
// в чат на один токен — про сам чат и вызов инструментов.
// Признаки модели в профиле (TASKS.md, P6): объявленные в ai.ini
// «без инструментов» и потолки входа/выхода урезают окно и бюджет ответа,
// а подпись профиля говорит о них рядом с хостом и моделью.
void TestChatController::profileTraitsCutBudgetAndTools()
{
    ChatFixture f;
    f.chat->applySettings(QStringLiteral("local-key"), QStringLiteral("http://127.0.0.1:11434/v1"),
                          QStringLiteral("qwen3:8b"), 0, -1);
    f.chat->saveProfile(QStringLiteral("Local"));

    // Объявления дописываются в профиль руками: в окне настроек правится
    // только vision, остальное — поля ai.ini, как и прочие поля профиля.
    {
        QSettings ini(AiSettings::filePath(), QSettings::IniFormat);
        ini.beginGroup(QStringLiteral("ai"));
        ini.beginWriteArray(QStringLiteral("profiles"));
        ini.setArrayIndex(0);
        ini.setValue(QStringLiteral("tools"), false);
        ini.setValue(QStringLiteral("maxInput"), 8192);
        ini.setValue(QStringLiteral("maxOutput"), 2048);
        ini.endArray();
        ini.endGroup();
    }

    ChatController again;
    again.setTransport(&f.network);
    QCOMPARE(again.profile(), QStringLiteral("Local"));
    // Потолок входа главнее таблицы и урезает окно модели.
    QCOMPARE(again.contextWindow(), 8192);
    // Потолок выхода урезает и уровни глубины: чисел больше потолка в подсказке нет.
    QVERIFY2(!again.effortBudgetText().contains(QStringLiteral("8192")),
             qPrintable(again.effortBudgetText()));
    QVERIFY(again.effortBudgetText().contains(QStringLiteral("2048")));
    QVERIFY(again.modelTraits().contains(QStringLiteral("без инструментов")));
    QVERIFY(again.modelTraits().contains(QStringLiteral("выход до 2048 ток.")));

    // Подпись профиля в меню — с объявленными признаками.
    const QVariantList options = again.profileOptions();
    QVERIFY(options.size() >= 2);
    const QString hint = options.last().toMap().value(QStringLiteral("hint")).toString();
    QVERIFY2(hint.contains(QStringLiteral("без инструментов")), qPrintable(hint));
    QVERIFY2(hint.contains(QStringLiteral("вход 8K")), qPrintable(hint));
    QVERIFY2(hint.contains(QStringLiteral("выход 2K")), qPrintable(hint));

    // Переключение на такой профиль в режиме агента сказано словами: иначе
    // человек ждал бы агента, а получил обычный чат.
    again.applySettings(QStringLiteral("local-key"), QStringLiteral("http://127.0.0.1:9/v1"),
                        QStringLiteral("other-model"), 0, -1);
    again.setMode(QStringLiteral("agent"));
    again.setProfile(QStringLiteral("Local"));
    QVERIFY2(again.settingsNote().contains(QStringLiteral("без инструментов")),
             qPrintable(again.settingsNote()));
}

void TestChatController::connectionCheckNamesTheReason()
{
    ChatFixture f;

    // 401: ключ не принят, и видно, что именно ответил сервер.
    FakeReplySpec denied(
        QStringLiteral(R"({"error":{"message":"Authentication Fails, Your api key is invalid"}})"));
    denied.status = 401;
    denied.error = QNetworkReply::AuthenticationRequiredError;
    f.network.replies = {denied};
    f.chat->testConnection();
    QTRY_VERIFY(f.chat->settingsNote().contains(QStringLiteral("401 — ключ не принят")));
    QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("Your api key is invalid")),
             qPrintable(f.chat->settingsNote()));

    // 404: адрес не тот — это URL и тип API, а не ключ.
    FakeReplySpec missing(
        QStringLiteral(R"({"error":{"message":"Not Found","type":"invalid_request_error"}})"));
    missing.status = 404;
    missing.error = QNetworkReply::ContentNotFoundError;
    f.network.replies = {missing};
    f.chat->testConnection();
    QTRY_VERIFY(f.chat->settingsNote().contains(QStringLiteral("404 — адрес не найден")));
    QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("URL и тип API")),
             qPrintable(f.chat->settingsNote()));

    // 403: ключ верный, но доступ закрыт — политика организации или тип API.
    FakeReplySpec forbidden(QStringLiteral(R"({"error":"Forbidden"})"));
    forbidden.status = 403;
    forbidden.error = QNetworkReply::ContentAccessDenied;
    f.network.replies = {forbidden};
    f.chat->testConnection();
    QTRY_VERIFY(f.chat->settingsNote().contains(QStringLiteral("403 — доступ запрещён")));
    QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("Forbidden")),
             qPrintable(f.chat->settingsNote()));

    // /models прошёл, а чат — нет: список моделей ещё не значит рабочий чат.
    const QString models = QStringLiteral(R"({"data":[{"id":"deepseek-chat"}]})");
    FakeReplySpec badChat(QStringLiteral(R"({"error":{"message":"Model Not Exist"}})"));
    badChat.status = 400;
    badChat.error = QNetworkReply::ContentOperationNotPermittedError;
    f.chat->setModelName(QStringLiteral("deepseek-chat"));
    f.network.replies = {FakeReplySpec(models), badChat};
    f.chat->testConnection();
    QTRY_VERIFY(f.chat->settingsNote().contains(QStringLiteral("чат не отвечает")));
    QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("400")) &&
                 f.chat->settingsNote().contains(QStringLiteral("Model Not Exist")),
             qPrintable(f.chat->settingsNote()));
    // Итог /models при этом не потерялся: в заметке оба шага.
    QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("связь есть")),
             qPrintable(f.chat->settingsNote()));

    // Запрос проверки дешёвый: один токен ответа и один инструмент-пустышка,
    // без потока — только тогда он годится для кнопки.
    const QJsonObject probe = f.lastRequest();
    QCOMPARE(probe.value(QStringLiteral("max_tokens")).toInt(), 1);
    QCOMPARE(probe.value(QStringLiteral("stream")).toBool(true), false);
    QCOMPARE(probe.value(QStringLiteral("model")).toString(), QStringLiteral("deepseek-chat"));
    QCOMPARE(probe.value(QStringLiteral("messages")).toArray().size(), 1);
    const QJsonArray tools = probe.value(QStringLiteral("tools")).toArray();
    QCOMPARE(tools.size(), 1);
    QCOMPARE(tools.first()
                 .toObject()
                 .value(QStringLiteral("function"))
                 .toObject()
                 .value(QStringLiteral("name"))
                 .toString(),
             QStringLiteral("ping"));

    // Чат ответил — чек-лист сходится, и первая половина заметки на месте.
    f.network.replies = {FakeReplySpec(models), FakeReplySpec(chatReply(QStringLiteral("pong")))};
    f.chat->testConnection();
    QTRY_VERIFY(f.chat->settingsNote().contains(QStringLiteral("чат отвечает")));
    QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("инструменты принимаются")),
             qPrintable(f.chat->settingsNote()));
    QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("связь есть")),
             qPrintable(f.chat->settingsNote()));
}
// Включение и выключение инструментов (TASKS.md, волна 3): список в настройках
// AI строится из самой схемы, снятая галочка убирает имя из запроса, живёт в
// ai.ini, а вызов выключенного инструмента получает честный отказ.
void TestChatController::disabledToolIsRefused()
{
    ChatFixture f;
    // Каждый инструмент схемы — строка в списке, все включены по умолчанию.
    const QVariantList options = f.chat->toolOptions();
    QCOMPARE(options.size(), toolNames(ToolSchema::definitions(QStringLiteral("full"))).size());
    for (const QVariant &item : options)
        QVERIFY(item.toMap().value(QStringLiteral("enabled")).toBool());

    // Сняли галочку у run_command.
    f.chat->setToolEnabled(QStringLiteral("run_command"), false);
    bool seen = false;
    for (const QVariant &item : f.chat->toolOptions()) {
        const QVariantMap map = item.toMap();
        if (map.value(QStringLiteral("key")).toString() != QLatin1String("run_command"))
            continue;
        seen = true;
        QCOMPARE(map.value(QStringLiteral("enabled")).toBool(), false);
    }
    QVERIFY(seen);

    // Список живёт в ai.ini: новый контроллер видит ту же снятую галочку.
    {
        ChatController again;
        QVERIFY(AiSettings::load().disabledTools.contains(QStringLiteral("run_command")));
        bool off = false;
        for (const QVariant &item : again.toolOptions()) {
            const QVariantMap map = item.toMap();
            if (map.value(QStringLiteral("key")).toString() == QLatin1String("run_command"))
                off = !map.value(QStringLiteral("enabled")).toBool();
        }
        QVERIFY(off);
    }

    // Модель всё же назвала выключенный инструмент: отказ словами, шаг идёт
    // дальше, а не падает на неизвестном вызове.
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_off"), QStringLiteral("run_command"),
                                       QJsonObject{{QStringLiteral("command"),
                                                    QStringLiteral("echo привет")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("выполни")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 30000);
    // В запросе шага run_command не объявлен — модель его не видела.
    const QJsonArray declared = f.lastRequest().value(QStringLiteral("tools")).toArray();
    const QStringList declaredNames = toolNames(declared);
    QVERIFY(!declaredNames.contains(QStringLiteral("run_command")));
    QVERIFY(declaredNames.contains(QStringLiteral("read_file")));
    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_off"));
    const QString text = message.value(QStringLiteral("content")).toString();
    QVERIFY2(text.contains(QStringLiteral("выключен человеком")), qPrintable(text));
    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);

    // Включили обратно — запись ушла с диска.
    f.chat->setToolEnabled(QStringLiteral("run_command"), true);
    QVERIFY(AiSettings::load().disabledTools.isEmpty());
}

// Точка стопа (TASKS.md, волна 3): «стоп» посреди хода не отменяет уже
// сделанного, но запоминает правки, сделанные до него. Откат возвращает
// файлы именно к этой точке — даже после того, как человек задал новый
// вопрос (у «вернуть весь ход» старые правки к тому моменту уже не видны).
void TestChatController::stopMarkRevertsToPointOfStop()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    const QString path = f.project.filePath(QStringLiteral("t.txt"));
    QVERIFY(writeFile(f.project, QStringLiteral("t.txt"), QByteArrayLiteral("old\n")) == path);

    // Шаг с правкой, а следующий запрос висит: по нему и приходит «стоп».
    FakeReplySpec hang;
    hang.hang = true;
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("t.txt")},
                                        {QStringLiteral("find"), QStringLiteral("old")},
                                        {QStringLiteral("replace"), QStringLiteral("new")}})}),
        hang};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("замени")}});
    QTRY_VERIFY_WITH_TIMEOUT(readFileText(path) == QStringLiteral("new\n"), 20000);
    QTRY_VERIFY(f.chat->busy());
    // До «стоп» отметки нет: ход ещё идёт, и точкой это не считается.
    QVERIFY(!f.chat->stopMarkAvailable());
    QCOMPARE(f.chat->stopMarkHint(), QString());

    f.chat->cancel();
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(f.chat->stopMarkAvailable());
    QVERIFY2(f.chat->stopMarkHint().contains(QStringLiteral("правок в файлах 1")),
             qPrintable(f.chat->stopMarkHint()));

    // Откат — к точке стопа: файл возвращается к тому, что было до правки.
    const QString reverted = f.chat->revertToStopMark();
    QVERIFY2(reverted.contains(QStringLiteral("вернул")), qPrintable(reverted));
    QCOMPARE(readFileText(path), QStringLiteral("old\n"));
    QVERIFY(!f.chat->stopMarkAvailable());
    QVERIFY2(f.chat->revertToStopMark().contains(QStringLiteral("нет")),
             qPrintable(f.chat->revertToStopMark()));

    // Отметка живёт до нового вопроса: новый вопрос сдвигает начало хода, но
    // сделанное до стопа откатывается и после него.
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit2"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("t.txt")},
                                        {QStringLiteral("find"), QStringLiteral("old")},
                                        {QStringLiteral("replace"), QStringLiteral("new")}})}),
        hang};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё")}});
    QTRY_VERIFY_WITH_TIMEOUT(readFileText(path) == QStringLiteral("new\n"), 20000);
    QTRY_VERIFY(f.chat->busy());
    f.chat->cancel();
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(f.chat->stopMarkAvailable());

    f.network.replies = {hang};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("дальше")}});
    QTRY_VERIFY(f.chat->busy());
    QVERIFY(!f.chat->stopMarkAvailable());
    f.chat->cancel();
    QTRY_VERIFY(!f.chat->busy());

    // «Оставить» снимает отметку и файлы не трогает.
    QCOMPARE(readFileText(path), QStringLiteral("new\n"));
    QVERIFY(!f.chat->stopMarkAvailable());

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Остаток времени на карточке: его тикает модель (а не QML-таймер в делегате
// с reuseItems), строка та же, что в statusText, а после ответа счётчик
// гаснет вместе с вопросом.
void TestChatController::promptCountdownTicks()
{
    ChatFixture f(QByteArrayLiteral("30"));
    QCOMPARE(f.chat->promptTimeoutMs(), 30000);
    f.network.replies = {
        chatReply("", {askUserCall(QStringLiteral("Править?"), {QStringLiteral("да")})}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    QCOMPARE(f.role(row, ChatController::PromptCountdownRole).toString(),
             QStringLiteral("осталось 0:30"));
    QVERIFY(f.chat->statusText().contains(QStringLiteral("0:30")));

    // Секунда прошла — и карточка, и статус показывают меньший остаток.
    // Сверяем не точное значение: за время ожидания могла пройти не одна.
    QTRY_VERIFY_WITH_TIMEOUT(f.role(row, ChatController::PromptCountdownRole).toString() !=
                                 QStringLiteral("осталось 0:30"),
                             3000);
    QVERIFY(f.role(row, ChatController::PromptCountdownRole)
                .toString()
                .startsWith(QStringLiteral("осталось 0:2")));
    QVERIFY(f.chat->statusText().contains(QStringLiteral("0:2")));

    // Ответ закрывает вопрос: счётчика у карточки больше нет и он не тикает.
    f.chat->answerPrompt(row, QStringLiteral("да"));
    QCOMPARE(f.role(row, ChatController::PromptCountdownRole).toString(), QString());
    QTest::qWait(1200);
    QCOMPARE(f.role(row, ChatController::PromptCountdownRole).toString(), QString());
    QTRY_VERIFY(!f.chat->busy());
}

// Ответ закрывает карточку и уходит модели выводом инструмента — с тем же
// tool_call_id, иначе следующий шаг упрётся в «tool_calls missing».
void TestChatController::answerContinuesTurn()
{
    ChatFixture f;
    f.network.replies = {
        chatReply("", {askUserCall(QStringLiteral("Править?"),
                                   {QStringLiteral("да"), QStringLiteral("нет")})}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    f.chat->answerPrompt(row, QStringLiteral("  да \n"));

    QVERIFY(!f.chat->promptPending());
    QCOMPARE(f.role(row, ChatController::PromptAnsweredRole).toBool(), true);
    QCOMPARE(f.role(row, ChatController::PromptAnswerRole).toString(), QStringLiteral("да"));
    QCOMPARE(f.role(row, ChatController::PendingRole).toBool(), false);

    QTRY_COMPARE(f.network.requests.size(), 2);
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_ask"));
    QVERIFY(!tool.isEmpty());
    QCOMPARE(tool.value(QStringLiteral("content")).toString(), QStringLiteral("да"));
    // Второй шаг закрылся финальным ответом — ход завершён, стадия «ответ».
    QTRY_VERIFY(!f.chat->busy());
    // Текст появляется чуть позже busy: блоки markdown считает пул агента.
    QTRY_VERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("готово")));
}

// «Пропустить» (пустая строка) — тоже tool-сообщение: без него шаг не поедет.
void TestChatController::emptyAnswerIsSkipped()
{
    ChatFixture f;
    f.network.replies = {chatReply("", {askUserCall(QStringLiteral("Править?"), {})}),
                         chatReply(QStringLiteral("ладно"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    f.chat->answerPrompt(row, QString());

    QCOMPARE(f.role(row, ChatController::PromptAnswerRole).toString(), QString());
    QCOMPARE(f.role(row, ChatController::PromptAnsweredRole).toBool(), true);
    QTRY_COMPARE(f.network.requests.size(), 2);
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_ask"));
    QVERIFY(
        tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("без ответа")));
    QTRY_VERIFY(!f.chat->busy());
}

// Стриминг — ради ожидания человека: текст виден до конца ответа. Поток здесь
// не закрывается вовсе (hang), поэтому проверка не зависит от того, успел ли
// цикл событий дойти до finished.
void TestChatController::streamingTextArrivesBeforeFinish()
{
    ChatFixture f;
    FakeReplySpec spec;
    spec.chunks = {QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"При\"}}]}\n\n"),
                   QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"вет\"}}]}\n\n")};
    spec.hang = true;
    f.network.replies = {spec};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("здорово")}});

    // Строка ещё «думает» (pending), а текст уже в ней и виден в ленте.
    QTRY_VERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("Привет")));
    QVERIFY(f.chat->busy());
    const int row = f.chat->rowCount() - 1;
    QCOMPARE(f.role(row, ChatController::KindRole).toString(), QStringLiteral("assistant"));
    QCOMPARE(f.role(row, ChatController::TextRole).toString(), QStringLiteral("Привет"));
    QCOMPARE(f.role(row, ChatController::PendingRole).toBool(), true);
    // Блоки markdown до конца ответа не считаются: делегат показывает сырой текст.
    QCOMPARE(f.role(row, ChatController::BlocksRole).toList().size(), 0);

    // «Стоп» оставляет уже полученное в ленте и закрывает строку.
    f.chat->cancel();
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(f.role(row, ChatController::PendingRole).toBool(), false);
    QVERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("Привет")));
}

// Полный поток: текст собирается из дельт, usage последнего чанка доходит до
// счётчика хода, а строка закрывается обычным путём — с разбором markdown.
void TestChatController::streamingReplyCompletesTurn()
{
    ChatFixture f;
    FakeReplySpec spec;
    spec.chunks = {
        QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"гото\"}}]}\n\n"),
        QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"во\"}}]}\n\n"),
        QStringLiteral("data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"),
        QStringLiteral("data: {\"choices\":[],\"usage\":{\"prompt_tokens\":100,"
                       "\"completion_tokens\":5}}\n\n"),
        QStringLiteral("data: [DONE]\n\n")};
    f.network.replies = {spec};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(!f.chat->busy());

    const int row = f.chat->rowCount() - 1;
    QCOMPARE(f.role(row, ChatController::KindRole).toString(), QStringLiteral("assistant"));
    QCOMPARE(f.role(row, ChatController::TextRole).toString(), QStringLiteral("готово"));
    QCOMPARE(f.role(row, ChatController::TruncatedRole).toBool(), false);
    // usage пришёл последним чанком — счётчик хода его увидел.
    QCOMPARE(f.chat->turnTokens(), 105);
    // Запрос просит поток и usage вместе с ним.
    const QJsonObject request = f.lastRequest();
    QCOMPARE(request.value(QStringLiteral("stream")).toBool(), true);
    QCOMPARE(request.value(QStringLiteral("stream_options"))
                 .toObject()
                 .value(QStringLiteral("include_usage"))
                 .toBool(),
             true);
}

// Шесть шагов с чтением одного файла разными диапазонами: к седьмому запросу
// пачка старых групп набралась и ужалась, свежие две остались с полным
// текстом. Раньше все группы ехали целиком и каждый шаг стоил бы как первый.
void TestChatController::oldToolOutputsShrinkInLongTurn()
{
    ChatFixture f;
    QStringList lines;
    for (int i = 1; i <= 150; ++i)
        lines.append(QStringLiteral("int value%1 = %1; // строка файла").arg(i));
    QFile file(f.project.filePath(QStringLiteral("big.cpp")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(lines.join('\n').toUtf8());
    file.close();

    // Разные диапазоны одного файла: каждый отдаёт свой текст целиком (иначе
    // второй ответил бы «без изменений» — см. repeatedReadInTurnIsShort), и
    // видно, что ужимаются старые группы, а свежие — нет.
    const auto rangeArgs = [](int from, int to) {
        return QJsonObject{{QStringLiteral("path"), QStringLiteral("big.cpp")},
                           {QStringLiteral("start_line"), from},
                           {QStringLiteral("end_line"), to}};
    };
    const auto readCall = [&rangeArgs](const QString &id, int from, int to) {
        return toolCall(id, QStringLiteral("read_file"), rangeArgs(from, to));
    };
    f.network.replies = {chatReply(QString(), {readCall(QStringLiteral("call_1"), 1, 25)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_2"), 26, 50)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_3"), 51, 75)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_4"), 76, 100)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_5"), 101, 125)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_6"), 126, 150)}),
                         chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("прочитай")}});
    QTRY_COMPARE(f.network.requests.size(), 7);
    QTRY_VERIFY(!f.chat->busy());

    const QJsonArray sent = f.lastMessages();
    const auto toolOutput = [&sent](const QString &id) {
        return findMessage(sent, QStringLiteral("tool"), id)
            .value(QStringLiteral("content"))
            .toString();
    };
    const QString first = toolOutput(QStringLiteral("call_1"));
    const QString fourth = toolOutput(QStringLiteral("call_4"));
    const QString fifth = toolOutput(QStringLiteral("call_5"));
    const QString last = toolOutput(QStringLiteral("call_6"));
    // Старые группы (пачка из четырёх): шапка и пометка, а не строки файла.
    QVERIFY(first.contains(QStringLiteral("вывод шага сокращён")));
    QVERIFY(first.contains(QStringLiteral("big.cpp")));
    QVERIFY(!first.contains(QStringLiteral("15|int value15 = 15;")));
    QVERIFY(first.size() < 1200);
    QVERIFY(fourth.contains(QStringLiteral("вывод шага сокращён")));
    QVERIFY(!fourth.contains(QStringLiteral("90|int value90 = 90;")));
    // Свежие группы не тронуты: по ним модель ещё работает.
    QVERIFY(fifth.contains(QStringLiteral("110|int value110 = 110;")));
    QVERIFY(!fifth.contains(QStringLiteral("вывод шага сокращён")));
    QVERIFY(last.contains(QStringLiteral("140|int value140 = 140;")));
    QVERIFY(!last.contains(QStringLiteral("вывод шага сокращён")));
    // Сжатие ужимает старый шаг, а не ломает пару tool_calls–вывод.
    QVERIFY(!findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_1")).isEmpty());
}

// Кэш префикса: проход ужимания переписывает середину префикса, и кэш
// сервера после него промахивается целиком. Пока пачка kStepShrinkBatch групп
// не набралась, запрос дословно продолжает предыдущий (растёт только хвост),
// а ужимание случается один раз, а не на каждом шаге.
void TestChatController::oldToolOutputsShrinkByBatch()
{
    ChatFixture f;
    QStringList lines;
    for (int i = 1; i <= 150; ++i)
        lines.append(QStringLiteral("int value%1 = %1; // строка файла").arg(i));
    QFile file(f.project.filePath(QStringLiteral("big.cpp")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(lines.join('\n').toUtf8());
    file.close();

    const auto rangeArgs = [](int from, int to) {
        return QJsonObject{{QStringLiteral("path"), QStringLiteral("big.cpp")},
                           {QStringLiteral("start_line"), from},
                           {QStringLiteral("end_line"), to}};
    };
    const auto readCall = [&rangeArgs](const QString &id, int from, int to) {
        return toolCall(id, QStringLiteral("read_file"), rangeArgs(from, to));
    };
    f.network.replies = {chatReply(QString(), {readCall(QStringLiteral("call_1"), 1, 25)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_2"), 26, 50)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_3"), 51, 75)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_4"), 76, 100)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_5"), 101, 125)}),
                         chatReply(QString(), {readCall(QStringLiteral("call_6"), 126, 150)}),
                         chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("прочитай")}});
    QTRY_COMPARE(f.network.requests.size(), 7);
    QTRY_VERIFY(!f.chat->busy());

    const auto sent = [&f](int index) {
        return QJsonDocument::fromJson(f.network.requests.at(index))
            .object()
            .value(QStringLiteral("messages"))
            .toArray();
    };
    // Запросы 0..5 — шаги, где пачка ещё не набралась: каждый следующий
    // дословно продолжает предыдущий, значит префикс у сервера тот же.
    for (int i = 0; i < 5; ++i) {
        const QJsonArray prev = sent(i);
        const QJsonArray next = sent(i + 1);
        QVERIFY2(next.size() > prev.size(),
                 qPrintable(QStringLiteral("запрос %1 не вырос").arg(i + 1)));
        for (int j = 0; j < prev.size(); ++j) {
            QVERIFY2(next.at(j) == prev.at(j),
                     qPrintable(QStringLiteral("префикс запроса %1 изменился на сообщении %2")
                                    .arg(i + 1)
                                    .arg(j)));
        }
    }
    // На пятом шаге (запрос 5) старая группа ещё цела: пачка не набралась.
    // На шестом (запрос 6) групп старше kStepKeepGroups стало четыре — пачка
    // ужалась целиком, и вот тут префикс меняется один раз.
    const QString before = findMessage(sent(5), QStringLiteral("tool"), QStringLiteral("call_1"))
                               .value(QStringLiteral("content"))
                               .toString();
    const QString after = findMessage(sent(6), QStringLiteral("tool"), QStringLiteral("call_1"))
                              .value(QStringLiteral("content"))
                              .toString();
    QVERIFY(before.contains(QStringLiteral("15|int value15 = 15;")));
    QVERIFY(!before.contains(QStringLiteral("вывод шага сокращён")));
    QVERIFY(after.contains(QStringLiteral("вывод шага сокращён")));
    QVERIFY(!after.contains(QStringLiteral("15|int value15 = 15;")));
}

namespace {
// Аргументы вызова инструмента с этим id в сообщениях запроса.
QString callArguments(const QJsonArray &messages, const QString &id)
{
    for (const QJsonValue &value : messages) {
        const QJsonObject message = value.toObject();
        for (const QJsonValue &call : message.value(QStringLiteral("tool_calls")).toArray()) {
            if (call.toObject().value(QStringLiteral("id")).toString() != id)
                continue;
            return call.toObject()
                .value(QStringLiteral("function"))
                .toObject()
                .value(QStringLiteral("arguments"))
                .toString();
        }
    }
    return QString();
}
} // namespace

// В старой группе ужимаются не только выводы, но и аргументы: write_file с
// полным текстом файла ехал в контексте до конца хода и дублировал вывод
// («файл записан»), хотя модель уже сделала работу.
void TestChatController::oldCallArgumentsShrinkByBatch()
{
    ChatFixture f;
    const QString body = QString(2000, QLatin1Char('x'));
    const auto writeCall = [&body](int index) {
        return toolCall(QStringLiteral("call_%1").arg(index), QStringLiteral("write_file"),
                        QJsonObject{{QStringLiteral("path"), QStringLiteral("f%1.txt").arg(index)},
                                    {QStringLiteral("content"), body}});
    };
    f.network.replies = {chatReply(QString(), {writeCall(1)}), chatReply(QString(), {writeCall(2)}),
                         chatReply(QString(), {writeCall(3)}), chatReply(QString(), {writeCall(4)}),
                         chatReply(QString(), {writeCall(5)}), chatReply(QString(), {writeCall(6)}),
                         chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("запиши")}});
    QTRY_COMPARE(f.network.requests.size(), 7);
    QTRY_VERIFY(!f.chat->busy());

    const auto sent = [&f](int index) {
        return QJsonDocument::fromJson(f.network.requests.at(index))
            .object()
            .value(QStringLiteral("messages"))
            .toArray();
    };
    // Вывод write_file короткий, а текст в аргументах велик: до этой правки
    // такая группа не ужималась никогда (порог считался по выводу).
    QVERIFY(callArguments(sent(5), QStringLiteral("call_1")).contains(body));
    const QString shrunk = callArguments(sent(6), QStringLiteral("call_1"));
    QVERIFY2(shrunk.contains(QStringLiteral("shrunk")), qPrintable(shrunk));
    QVERIFY(shrunk.contains(QStringLiteral("f1.txt")));
    QVERIFY(shrunk.contains(QStringLiteral("sha1")));
    QVERIFY(!shrunk.contains(body));
    QVERIFY(callArguments(sent(6), QStringLiteral("call_4")).contains(QStringLiteral("shrunk")));
    // Свежие группы не тронуты: по ним модель ещё работает.
    QVERIFY(callArguments(sent(6), QStringLiteral("call_5")).contains(body));
    QVERIFY(callArguments(sent(6), QStringLiteral("call_6")).contains(body));
}

// Потолок вывода делится на пачку параллельных вызовов шага: четыре чтения
// по kToolClipLimit давали до 48 КБ (≈12K токенов) в одном шаге.
void TestChatController::batchOutputSharesClipLimit()
{
    // Окно задано явно: тогда потолок вывода — ровно kToolClipLimit, и
    // деление его на пачку видно по размеру, а не по остатку окна.
    ChatFixture f(QByteArray(), QByteArrayLiteral("131072"));
    QStringList lines;
    for (int i = 1; i <= 400; ++i)
        lines.append(QStringLiteral("line %1: %2")
                         .arg(i, 4, 10, QLatin1Char('0'))
                         .arg(QString(50, QLatin1Char('x'))));
    for (const QString &name : {QStringLiteral("a.cpp"), QStringLiteral("b.cpp")}) {
        QFile file(f.project.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(lines.join('\n').toUtf8());
        file.close();
    }

    const auto readCall = [](const QString &id, const QString &path) {
        return toolCall(id, QStringLiteral("read_file"),
                        QJsonObject{{QStringLiteral("path"), path},
                                    {QStringLiteral("start_line"), 1},
                                    {QStringLiteral("end_line"), 400}});
    };
    f.network.replies = {
        chatReply(QString(), {readCall(QStringLiteral("call_1"), QStringLiteral("a.cpp")),
                              readCall(QStringLiteral("call_2"), QStringLiteral("b.cpp"))}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("прочитай оба")}});
    QTRY_COMPARE(f.network.requests.size(), 2);
    QTRY_VERIFY(!f.chat->busy());

    const QJsonArray sent = f.lastMessages();
    const int first = findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_1"))
                          .value(QStringLiteral("content"))
                          .toString()
                          .size();
    const int second = findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_2"))
                           .value(QStringLiteral("content"))
                           .toString()
                           .size();
    // Половина потолка на вызов: 12 КБ на двоих, а не 12 КБ каждому.
    QVERIFY2(first <= 6000, qPrintable(QString::number(first)));
    QVERIFY2(second <= 6000, qPrintable(QString::number(second)));
    // И это именно деление пачки, а не скупой потолок: вдвоём они дают
    // почти целый kToolClipLimit.
    QVERIFY(first + second > 8000);
}

// Окно истории — доля окна модели, а не число сообщений: двадцать реплик —
// это и 500 токенов, и 15 тысяч, а платятся они на каждом вопросе.
void TestChatController::historyWindowFitsTokenBudget()
{
    // Окно 8000 токенов → бюджет истории 1200 токенов (10% в границах), а
    // порог сжатия (75% окна) ещё далеко: проверяется окно, а не сводка.
    ChatFixture f(QByteArray(), QByteArrayLiteral("8000"));
    // Ответ на 8 КБ: серия одинаковых латинских символов стоит ≈1000 токенов
    // (ChatUsage::estimateTokens), а бюджет истории — 1200: две такие реплики
    // в окно уже не влезают, и старые вопросы выпадают.
    const QString longAnswer = QString(8000, QLatin1Char('a'));
    const auto ask = [&f](const QString &question, const QString &reply) {
        f.network.replies = {chatReply(reply)};
        f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), question}});
        QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(
            !f.role(f.chat->rowCount() - 1, ChatController::TextRole).toString().isEmpty(), 20000);
    };
    ask(QStringLiteral("вопрос первый"), longAnswer);
    ask(QStringLiteral("вопрос второй"), longAnswer);
    ask(QStringLiteral("вопрос третий"), longAnswer);
    ask(QStringLiteral("вопрос четвёртый"), QStringLiteral("готово"));

    const QJsonArray sent = f.lastMessages();
    const QString history = QString::fromUtf8(QJsonDocument(sent).toJson(QJsonDocument::Compact));
    // Свежие реплики на месте: без них модели не к чему привязать ответ.
    QVERIFY(history.contains(QStringLiteral("вопрос четвёртый")));
    QVERIFY(history.contains(QStringLiteral("вопрос третий")));
    // А первый вопрос по цене не влез — раньше окно считало реплики, а не
    // токены, и он ехал бы в каждом вопросе.
    QVERIFY(!history.contains(QStringLiteral("вопрос первый")));
}

void TestChatController::repeatedReadInTurnIsShort()
{
    ChatFixture f;
    QStringList lines;
    for (int i = 1; i <= 60; ++i)
        lines.append(QStringLiteral("int value%1 = %1;").arg(i));
    QFile file(f.project.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(lines.join('\n').toUtf8());
    file.close();

    const QJsonObject readArgs{{QStringLiteral("path"), QStringLiteral("a.cpp")},
                               {QStringLiteral("start_line"), 5},
                               {QStringLiteral("end_line"), 50}};
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_1"), QStringLiteral("read_file"), readArgs)}),
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_2"), QStringLiteral("read_file"), readArgs)}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("прочитай")}});
    QTRY_COMPARE(f.network.requests.size(), 3);
    QTRY_VERIFY(!f.chat->busy());

    const QJsonArray sent = f.lastMessages();
    const QString first = findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_1"))
                              .value(QStringLiteral("content"))
                              .toString();
    const QString second = findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_2"))
                               .value(QStringLiteral("content"))
                               .toString();
    // Первое чтение — текст, второе — шапка «без изменений»: тот же диапазон
    // того же файла уже в диалоге шага.
    QVERIFY(first.contains(QStringLiteral("5|int value5 = 5;")));
    QVERIFY(second.contains(QStringLiteral("без изменений")));
    QVERIFY(!second.contains(QStringLiteral("int value5 = 5;")));
    // Шапка второго чтения короче первого на порядок — в этом и экономия.
    QVERIFY2(second.size() * 4 < first.size(), qPrintable(second));
}

// Контекст хода — самая дорогая его часть, которая не меняется от шага к шагу:
// активный файл (до 20 КБ ≈ 5–7К токенов) и картинки (до 4 × ~8К). Первый
// запрос хода их несёт, дальше они уже были в диалоге — в запросе остаются
// путь, выделение и имена, а картинки не отправляются вовсе.
void TestChatController::contextDropsTextsOnLateSteps()
{
    ChatFixture f;
    QStringList lines;
    for (int i = 1; i <= 200; ++i)
        lines.append(QStringLiteral("int active%1 = %1; // строка активного файла").arg(i));
    const QString body = lines.join('\n');
    QVERIFY(body.size() > 7000);
    const QString notePath = f.project.filePath(QStringLiteral("note.txt"));
    QVERIFY(!writeFile(f.project, QStringLiteral("note.txt"),
                       QByteArrayLiteral("секретный текст вложения"))
                 .isEmpty());
    QVERIFY(
        !writeFile(f.project, QStringLiteral("small.cpp"), QByteArrayLiteral("int small = 1;\n"))
             .isEmpty());
    const QString imagePath = f.project.filePath(QStringLiteral("shot.png"));
    QVERIFY(testImage(64, 64).save(imagePath, "PNG"));
    f.chat->setVision(true);

    const QJsonObject readArgs{{QStringLiteral("path"), QStringLiteral("small.cpp")}};
    const auto readCall = [&readArgs](const QString &id) {
        return toolCall(id, QStringLiteral("read_file"), readArgs);
    };
    f.network.replies = {chatReply(QString(), {readCall(QStringLiteral("call_1"))}),
                         chatReply(QString(), {readCall(QStringLiteral("call_2"))}),
                         chatReply(QString(), {readCall(QStringLiteral("call_3"))}),
                         chatReply(QStringLiteral("готово"))};

    const QVariantMap file{{QStringLiteral("name"), QStringLiteral("note.txt")},
                           {QStringLiteral("path"), notePath}};
    const QVariantMap image{{QStringLiteral("name"), QStringLiteral("shot.png")},
                            {QStringLiteral("path"), imagePath},
                            {QStringLiteral("type"), QStringLiteral("image")},
                            {QStringLiteral("width"), 64},
                            {QStringLiteral("height"), 64},
                            {QStringLiteral("tokens"), 1200}};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри")},
                                    {QStringLiteral("contextName"), QStringLiteral("active.cpp")},
                                    {QStringLiteral("contextText"), body},
                                    {QStringLiteral("attachments"), QVariantList{file, image}}});
    QTRY_COMPARE(f.network.requests.size(), 4);
    QTRY_VERIFY(!f.chat->busy());
    const auto userMessage = [&f](int index) {
        const QJsonArray messages = QJsonDocument::fromJson(f.network.requests.at(index))
                                        .object()
                                        .value(QStringLiteral("messages"))
                                        .toArray();
        for (const QJsonValue &value : messages) {
            const QJsonObject message = value.toObject();
            if (message.value(QStringLiteral("role")).toString() == QLatin1String("user"))
                return message;
        }
        return QJsonObject();
    };
    // Текст вопроса: строкой или частью type=text, когда к нему приложены
    // картинки (content тогда — массив частей).
    const auto userText = [&userMessage](int index) {
        const QJsonValue content = userMessage(index).value(QStringLiteral("content"));
        if (!content.isArray())
            return content.toString();
        QStringList parts;
        for (const QJsonValue &part : content.toArray()) {
            const QJsonObject object = part.toObject();
            if (object.value(QStringLiteral("type")).toString() == QLatin1String("text"))
                parts.append(object.value(QStringLiteral("text")).toString());
        }
        return parts.join('\n');
    };
    // Запросы 0 и 1 (шаги 0 и 1): контекст целиком — модель читает файл и
    // начинает править, картинка едет отдельной частью content.
    QVERIFY(userText(0).contains(QStringLiteral("int active1 = 1;")));
    QVERIFY(userText(0).contains(QStringLiteral("секретный текст вложения")));
    QVERIFY(userMessage(0).value(QStringLiteral("content")).isArray());
    QVERIFY(userText(1).contains(QStringLiteral("int active1 = 1;")));

    // С шага 2 — только путь и пометка, что текст надо читать инструментом.
    const QString late = userText(2);
    QVERIFY(late.contains(QStringLiteral("active.cpp")));
    QVERIFY(late.contains(QStringLiteral("read_file")));
    QVERIFY(late.contains(QStringLiteral("note.txt")));
    QVERIFY(late.contains(QStringLiteral("shot.png")));
    QVERIFY(!late.contains(QStringLiteral("int active1 = 1;")));
    QVERIFY(!late.contains(QStringLiteral("int active200 = 200;")));
    QVERIFY(!late.contains(QStringLiteral("секретный текст вложения")));
    // Картинки на компакте не отправляются вовсе: content — строка, не части.
    QVERIFY(!userMessage(2).value(QStringLiteral("content")).isArray());
    // Вопрос на шаге 3 тот же самый: префикс не меняется второй раз.
    QCOMPARE(userText(3), late);
    // И весь запрос шага 2 короче запроса шага 1 — в этом и экономия.
    QVERIFY(f.network.requests.at(2).size() < f.network.requests.at(1).size());
}
// Активный файл в блоке контекста хода: предел — не только 20 КБ, но и окно
// модели. На окне в 8К двадцать килобайт текста — это ≈5 тыс. токенов, и
// вопрос вместе с ними не влезал в окно целиком: сжатие получало запрос
// больше самого окна.
void TestChatController::activeFileBlockFitsSmallWindow()
{
    ChatFixture f(QByteArray(), QByteArrayLiteral("8000"));
    QStringList lines;
    for (int i = 1; i <= 400; ++i)
        lines.append(QStringLiteral("int activeLine%1 = %1; // строка активного файла").arg(i));
    const QString body = lines.join('\n');
    QVERIFY(body.size() > 15000);

    const auto lastUser = [&f]() {
        QString text;
        for (const QJsonValue &value : f.lastMessages()) {
            const QJsonObject message = value.toObject();
            if (message.value(QStringLiteral("role")).toString() == QLatin1String("user"))
                text = message.value(QStringLiteral("content")).toString();
        }
        return text;
    };

    f.network.replies = {chatReply(QStringLiteral("вижу файл"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что тут?")},
                                    {QStringLiteral("contextName"), QStringLiteral("big.cpp")},
                                    {QStringLiteral("contextText"), body}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const QString user = lastUser();
    // Блок обрезан по окну, а не по 20 КБ, и пометка об этом на месте:
    // молча урезанный файл модель приняла бы за файл целиком.
    QVERIFY2(user.contains(QStringLiteral("контекст обрезан")), qPrintable(user.right(200)));
    QVERIFY2(user.size() < 9000, qPrintable(QString::number(user.size())));
    QVERIFY(user.contains(QStringLiteral("int activeLine1 = 1;")));
    QVERIFY(!user.contains(QStringLiteral("int activeLine400 = 400;")));
}

// Внутри окна истории длинный старый ответ не едет целиком: последние две
// пары реплик остаются как были, у более старых ответ ассистента обрезается
// с пометкой.
void TestChatController::longOldAnswerIsShortened()
{
    ChatFixture f;
    const QString longAnswer = QStringLiteral("начало ответа ") + QString(3000, QLatin1Char('a')) +
                               QStringLiteral(" хвост-ответа");

    // Ответ ложится в строку асинхронно (блоки markdown считаются в пуле):
    // без ожидания следующий вопрос снял бы ещё пустую заглушку, и до модели
    // не доехал бы вовсе.
    const auto ask = [&f](const QString &question, const QString &reply) {
        f.network.replies = {chatReply(reply)};
        f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), question}});
        QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(
            !f.role(f.chat->rowCount() - 1, ChatController::TextRole).toString().isEmpty(), 20000);
    };

    ask(QStringLiteral("вопрос 1"), longAnswer);
    // Ещё три пары: первая уходит за пределы последних двух пар.
    for (int i = 2; i <= 4; ++i)
        ask(QStringLiteral("вопрос %1").arg(i), QStringLiteral("короткий ответ %1").arg(i));

    const QJsonArray sent = f.lastMessages();
    QString firstAnswer;
    QString lastAnswer;
    for (const QJsonValue &value : sent) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() != QLatin1String("assistant"))
            continue;
        const QString content = message.value(QStringLiteral("content")).toString();
        if (content.contains(QStringLiteral("начало ответа")))
            firstAnswer = content;
        if (content.contains(QStringLiteral("короткий ответ 3")))
            lastAnswer = content;
    }
    // Старый длинный ответ обрезан и помечен: хвост до модели не доехал.
    QVERIFY2(firstAnswer.contains(QStringLiteral("ответ сокращён")), qPrintable(firstAnswer));
    QVERIFY(!firstAnswer.contains(QStringLiteral("хвост-ответа")));
    QVERIFY(firstAnswer.size() < 2000);
    // Свежие пары не тронуты: по ним модель и понимает, о чём речь.
    QCOMPARE(lastAnswer, QStringLiteral("короткий ответ 3"));
}

// Выключенный человеком инструмент уходит из схемы — значит и цена схемы в
// бюджете меняется. Ключ кэша цены схемы раньше галочек не учитывал, и
// счётчик контекста оставался от прежнего набора.
void TestChatController::disabledToolLeavesContextBudget()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("ок"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int before = f.chat->contextTokens();
    f.chat->setToolEnabled(QStringLiteral("run_command"), false);
    const int after = f.chat->contextTokens();
    QVERIFY2(after < before, qPrintable(QStringLiteral("%1 -> %2").arg(before).arg(after)));

    // Галочка обратно — цена схемы возвращается: кэш не залип на урезанной.
    f.chat->setToolEnabled(QStringLiteral("run_command"), true);
    QCOMPARE(f.chat->contextTokens(), before);
}

// Маленькое окно: потолок вывода считается от остатка окна, а не берётся
// константой 12 КБ — иначе один read_file съедает весь контекст шага.
void TestChatController::smallWindowClipsToolOutput()
{
    ChatFixture f(QByteArray(), QByteArrayLiteral("8000"));
    QStringList lines;
    for (int i = 1; i <= 400; ++i)
        lines.append(QStringLiteral("int line%1 = %1; // длинная строка файла для замера").arg(i));
    QFile file(f.project.filePath(QStringLiteral("wide.cpp")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(lines.join('\n').toUtf8());
    file.close();

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_read"), QStringLiteral("read_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("wide.cpp")},
                                        {QStringLiteral("start_line"), 1},
                                        {QStringLiteral("end_line"), 400}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри файл")}});
    QTRY_COMPARE_WITH_TIMEOUT(f.network.requests.size(), 2, 20000);
    QTRY_VERIFY(!f.chat->busy());

    const QJsonArray sent = f.lastMessages();
    const QString content = findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_read"))
                                .value(QStringLiteral("content"))
                                .toString();
    QVERIFY(!content.isEmpty());
    // Файл целиком — 19 КБ; в окно 8000 он не влезает даже обрезанным по
    // общему потолку, поэтому предел — доля остатка окна.
    QVERIFY2(content.size() < 6000, qPrintable(QString::number(content.size())));
    // Пометка об обрезке на месте: молча урезанного вывода модель не поймёт.
    QVERIFY2(content.contains(QStringLiteral("обрезан")), qPrintable(content.right(200)));
}

// Аргументы вызова в потоке приходят кусками: без склейки по index инструмент
// получил бы половину JSON.
void TestChatController::streamingCallArgumentsJoin()
{
    ChatFixture f;
    QFile file(f.project.filePath(QStringLiteral("a.cpp")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("int main() {}\n");
    file.close();

    const auto deltaLine = [](const QJsonObject &delta) {
        const QJsonObject chunk{
            {QStringLiteral("choices"), QJsonArray{QJsonObject{{QStringLiteral("delta"), delta}}}}};
        return QStringLiteral("data: ") +
               QString::fromUtf8(QJsonDocument(chunk).toJson(QJsonDocument::Compact)) +
               QStringLiteral("\n\n");
    };
    const auto callFragment = [](const QJsonObject &function, const QString &id) {
        QJsonObject call{{QStringLiteral("index"), 0}, {QStringLiteral("function"), function}};
        if (!id.isEmpty()) {
            call.insert(QStringLiteral("id"), id);
            call.insert(QStringLiteral("type"), QStringLiteral("function"));
        }
        return QJsonObject{{QStringLiteral("tool_calls"), QJsonArray{call}}};
    };
    FakeReplySpec spec;
    spec.chunks = {
        deltaLine(callFragment(
            QJsonObject{{QStringLiteral("name"), QStringLiteral("read_file")},
                        {QStringLiteral("arguments"), QStringLiteral("{\"path\":\"a")}},
            QStringLiteral("call_read"))),
        deltaLine(callFragment(
            QJsonObject{{QStringLiteral("arguments"), QStringLiteral(".cpp\"}")}}, QString())),
        QStringLiteral("data: {\"choices\":[{\"delta\":{},\"finish_reason\":"
                       "\"tool_calls\"}]}\n\n")};
    f.network.replies = {spec, chatReply(QStringLiteral("прочитал"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри a.cpp")}});
    QTRY_COMPARE(f.network.requests.size(), 2);
    QTRY_VERIFY(!f.chat->busy());

    // Второй запрос несёт вызов дословно и с полными аргументами.
    QJsonArray calls;
    const QJsonArray messages = f.lastMessages();
    for (const QJsonValue &value : messages) {
        const QJsonArray found = value.toObject().value(QStringLiteral("tool_calls")).toArray();
        if (!found.isEmpty())
            calls = found;
    }
    QCOMPARE(calls.size(), 1);
    const QJsonObject call = calls.first().toObject();
    QCOMPARE(call.value(QStringLiteral("id")).toString(), QStringLiteral("call_read"));
    const QJsonObject function = call.value(QStringLiteral("function")).toObject();
    QCOMPARE(function.value(QStringLiteral("name")).toString(), QStringLiteral("read_file"));
    const QJsonObject arguments =
        QJsonDocument::fromJson(function.value(QStringLiteral("arguments")).toString().toUtf8())
            .object();
    QCOMPARE(arguments.value(QStringLiteral("path")).toString(), QStringLiteral("a.cpp"));

    // И вызов действительно отработал: текст файла ушёл модели ответом.
    const int toolRow = lastToolRow(*f.chat);
    QVERIFY(toolRow >= 0);
    QVERIFY(
        f.role(toolRow, ChatController::TextRole).toString().contains(QStringLiteral("int main")));
}

// 503 — не «ответа нет», а «попробуем ещё»: шаг повторяется сам, а в ленте
// видно, какой это повтор. Ошибки в ленте при этом нет.
void TestChatController::retriesAfterServerError()
{
    ChatFixture f;
    FakeReplySpec busy;
    busy.status = 503;
    busy.error = QNetworkReply::ServiceUnavailableError;
    busy.body = QStringLiteral("{\"error\":{\"message\":\"перегрузка\"}}");
    f.network.replies = {busy, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_COMPARE_WITH_TIMEOUT(f.network.requests.size(), 2, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 5000);
    QVERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("повтор 2 из 3")));
    // Текст ответа появляется чуть позже busy: блоки markdown считает пул агента.
    QTRY_VERIFY_WITH_TIMEOUT(f.chat->debugDumpFeed().contains(QStringLiteral("готово")), 5000);
    for (int row = 0; row < f.chat->rowCount(); ++row) {
        QVERIFY2(f.role(row, ChatController::KindRole).toString() != QLatin1String("error"),
                 qPrintable(f.chat->debugDumpFeed()));
    }
}

// `stream_options` есть не у всех: сервер, который его не знает (400/422),
// получает запрос второй раз без поля — и уже с текстом, только без счётчика.
void TestChatController::usageOptOutAfterUnknownField()
{
    ChatFixture f;
    FakeReplySpec bad;
    bad.status = 400;
    bad.error = QNetworkReply::ProtocolInvalidOperationError;
    bad.body = QStringLiteral("{\"error\":{\"message\":\"unknown field: stream_options\"}}");
    f.network.replies = {bad, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_COMPARE_WITH_TIMEOUT(f.network.requests.size(), 2, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 5000);

    // Первый запрос просил usage, второй — уже нет.
    QVERIFY(f.network.requests.first().contains("stream_options"));
    QVERIFY(!f.network.requests.last().contains("stream_options"));
    // Поток при этом остаётся включённым, а причина названа в ленте.
    QCOMPARE(f.lastRequest().value(QStringLiteral("stream")).toBool(), true);
    QVERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("stream_options")));
    QTRY_VERIFY_WITH_TIMEOUT(f.chat->debugDumpFeed().contains(QStringLiteral("готово")), 5000);
}

// Потолок ответа режет текст посередине: человек это видит, а «продолжить»
// дошлёт ответ без повтора вопроса — оборванная строка уже есть в истории.
void TestChatController::truncatedAnswerOffersContinue()
{
    ChatFixture f;
    const QJsonObject root{
        {QStringLiteral("choices"),
         QJsonArray{QJsonObject{
             {QStringLiteral("message"),
              QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                          {QStringLiteral("content"), QStringLiteral("начало ответа")}}},
             {QStringLiteral("finish_reason"), QStringLiteral("length")}}}},
        {QStringLiteral("usage"), QJsonObject{{QStringLiteral("prompt_tokens"), 100},
                                              {QStringLiteral("completion_tokens"), 10}}}};
    f.network.replies = {QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)),
                         chatReply(QStringLiteral("продолжение"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("напиши длинно")}});
    QTRY_VERIFY(!f.chat->busy());

    int row = -1;
    for (int i = f.chat->rowCount() - 1; i >= 0; --i) {
        if (f.role(i, ChatController::KindRole).toString() == QLatin1String("assistant")) {
            row = i;
            break;
        }
    }
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::TruncatedRole).toBool(), true);
    QVERIFY(f.chat->debugDumpFeed().contains(QStringLiteral("оборван")));
    // Блоки (и текст вместе с ними) пишет пул агента: досылу нужен уже
    // готовый текст строки, иначе в истории запроса была бы пустота.
    QTRY_COMPARE(f.role(row, ChatController::TextRole).toString(), QStringLiteral("начало ответа"));

    QVERIFY(f.chat->continueAnswer(row));
    QTRY_COMPARE(f.network.requests.size(), 2);
    QTRY_VERIFY(!f.chat->busy());

    bool sawPartial = false;
    bool sawContinuation = false;
    const QJsonArray messages = f.lastMessages();
    for (const QJsonValue &value : messages) {
        const QJsonObject message = value.toObject();
        const QString content = message.value(QStringLiteral("content")).toString();
        if (message.value(QStringLiteral("role")).toString() == QLatin1String("assistant") &&
            content.contains(QStringLiteral("начало ответа")))
            sawPartial = true;
        if (message.value(QStringLiteral("role")).toString() == QLatin1String("user") &&
            content.contains(QStringLiteral("продолжи")))
            sawContinuation = true;
    }
    QVERIFY(sawPartial);
    QVERIFY(sawContinuation);
    // Кнопка снята: эта строка больше не обещает «продолжить».
    QCOMPARE(f.role(row, ChatController::TruncatedRole).toBool(), false);
}

// Окно истории считается по сообщениям, которые реально уходят модели:
// служебные строки ленты (карточки) в него не входят.
void TestChatController::historyWindowCountsOnlySentMessages()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("первый")), chatReply(QStringLiteral("второй"))};

    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("самый первый вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    // Агентский ход оставляет в ленте десятки служебных строк — ровно они и
    // съедали окно истории.
    for (int i = 0; i < 30; ++i)
        f.chat->debugAppend(QStringLiteral("usage"), QStringLiteral("шаг %1 · 100 ток.").arg(i));

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("второй вопрос")}});
    QTRY_COMPARE(f.network.requests.size(), 2);
    QTRY_VERIFY(!f.chat->busy());

    bool sawFirstQuestion = false;
    const QJsonArray messages = f.lastMessages();
    for (const QJsonValue &value : messages) {
        if (value.toObject()
                .value(QStringLiteral("content"))
                .toString()
                .contains(QStringLiteral("самый первый вопрос")))
            sawFirstQuestion = true;
    }
    QVERIFY(sawFirstQuestion);
}

// Вопрос без таймаута замораживал бы ход навсегда: по таймауту он закрывается
// как пропущенный, а шаг продолжается сам.
void TestChatController::timeoutSkipsQuestion()
{
    ChatFixture f(QByteArrayLiteral("1")); // CHUI_AI_PROMPT_TIMEOUT=1 с
    QCOMPARE(f.chat->promptTimeoutMs(), 1000);
    f.network.replies = {
        chatReply("", {askUserCall(QStringLiteral("Править?"), {QStringLiteral("да")})}),
        chatReply(QStringLiteral("действую сам"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();

    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->promptPending(), 5000);
    QCOMPARE(f.role(row, ChatController::PromptAnsweredRole).toBool(), true);
    QVERIFY(f.role(row, ChatController::PromptAnswerRole)
                .toString()
                .contains(QStringLiteral("пропущено")));

    QTRY_COMPARE(f.network.requests.size(), 2);
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_ask"));
    QVERIFY(
        tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("не ответил")));
    QTRY_VERIFY(!f.chat->busy());
}

// Запоздавшее срабатывание таймера прошлого вопроса не должно закрывать
// чужой вопрос: человек уже ответил, шаг поехал дальше — таймер, поставленный
// первому вопросу, к этому моменту уже неактуален.
void TestChatController::staleTimeoutDoesNotCloseQuestion()
{
    ChatFixture f;
    f.network.replies = {
        chatReply(QString(), {askUserCall(QStringLiteral("Править?"), {QStringLiteral("да")})}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();

    // Чужое поколение — вопрос остаётся висящим, второй запрос не уходит.
    QVERIFY(f.chat->debugFirePromptTimeout(true));
    QVERIFY(f.chat->promptPending());
    QCOMPARE(f.role(row, ChatController::PromptAnsweredRole).toBool(), false);
    QCOMPARE(f.role(row, ChatController::PromptAnswerRole).toString(), QString());
    QCOMPARE(f.network.requests.size(), 1);

    // Своё поколение — закрывает вопрос как пропущенный и продолжает шаг.
    QVERIFY(f.chat->debugFirePromptTimeout(false));
    QVERIFY(!f.chat->promptPending());
    QCOMPARE(f.role(row, ChatController::PromptAnsweredRole).toBool(), true);
    QTRY_COMPARE(f.network.requests.size(), 2);
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_ask"));
    QVERIFY(
        tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("не ответил")));
    QTRY_VERIFY(!f.chat->busy());
    // Вопроса больше нет — запоздавшему таймеру закрывать нечего.
    QVERIFY(!f.chat->debugFirePromptTimeout(true));
}

// ask_user рядом с write_file в одном шаге: второй вызов ждёт ответа и только
// потом выполняется, а оба tool-сообщения уходят в порядке вызовов.
void TestChatController::toolCallsAfterQuestionWaitTheirTurn()
{
    ChatFixture f;
    const QString target = f.project.filePath(QStringLiteral("note.txt"));
    f.network.replies = {
        chatReply(QString(),
                  {askUserCall(QStringLiteral("Писать?"), {QStringLiteral("да")}),
                   toolCall(QStringLiteral("call_write"), QStringLiteral("write_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("note.txt")},
                                        {QStringLiteral("content"), QStringLiteral("ok")}})}),
        chatReply(QStringLiteral("записал"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("пиши")}});
    QTRY_VERIFY(f.chat->promptPending());
    // Пока вопрос висит, write_file не выполняется.
    QVERIFY(!QFile::exists(target));
    QCOMPARE(f.network.requests.size(), 1);

    const int row = f.promptRow();
    f.chat->answerPrompt(row, QStringLiteral("да"));
    QTRY_VERIFY(QFile::exists(target));
    QFile written(target);
    QVERIFY(written.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(written.readAll()), QStringLiteral("ok"));
    written.close();

    QTRY_COMPARE(f.network.requests.size(), 2);
    const QJsonArray messages = f.lastMessages();
    const QJsonObject asked =
        findMessage(messages, QStringLiteral("tool"), QStringLiteral("call_ask"));
    const QJsonObject wrote =
        findMessage(messages, QStringLiteral("tool"), QStringLiteral("call_write"));
    QVERIFY(!asked.isEmpty());
    QVERIFY(!wrote.isEmpty());
    // Порядок вызовов сохранён: ask_user идёт раньше write_file.
    int askAt = -1;
    int writeAt = -1;
    for (int i = 0; i < messages.size(); ++i) {
        const QString id =
            messages.at(i).toObject().value(QStringLiteral("tool_call_id")).toString();
        if (id == QLatin1String("call_ask"))
            askAt = i;
        if (id == QLatin1String("call_write"))
            writeAt = i;
    }
    QVERIFY(askAt >= 0 && writeAt > askAt);
    QTRY_VERIFY(!f.chat->busy());
}

// Клик по уже закрытой карточке ничего не делает, а новый ход закрывает
// висящий вопрос: карточка не должна остаться «живой» навсегда.
void TestChatController::staleClickAndNewTurn()
{
    ChatFixture f;
    f.network.replies = {
        chatReply("", {askUserCall(QStringLiteral("Править?"), {QStringLiteral("да")})}),
        chatReply(QStringLiteral("первый")),
        // Второй ход: снова вопрос, а затем — снятие и ответ.
        chatReply("", {askUserCall(QStringLiteral("И снова править?"), {QStringLiteral("нет")},
                                   QStringLiteral("call_ask_2"))}),
        chatReply(QStringLiteral("третий"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("первый вопрос")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    f.chat->answerPrompt(row, QStringLiteral("да"));
    QTRY_VERIFY(!f.chat->busy());

    // Повторный клик по закрытой строке — no-op: новых запросов не появляется.
    const int before = f.network.requests.size();
    f.chat->answerPrompt(row, QStringLiteral("ещё раз"));
    QTest::qWait(50);
    QCOMPARE(f.network.requests.size(), before);
    QCOMPARE(f.role(row, ChatController::PromptAnswerRole).toString(), QStringLiteral("да"));

    // Второй ход: вопрос висит, а новый вопрос человека снимает его.
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("второй ход")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int second = f.promptRow();
    QVERIFY(second > row);

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("третий ход")}});
    QCOMPARE(f.role(second, ChatController::PromptAnsweredRole).toBool(), true);
    QVERIFY(f.role(second, ChatController::PromptAnswerRole)
                .toString()
                .contains(QStringLiteral("снят")));
    QVERIFY(!f.chat->promptPending());
    QTRY_VERIFY(!f.chat->busy());
}

// Остаток на счёте: окно «Информация о сессии» спрашивает его по требованию
// (GET /user/balance), а строку собирает AiBalance, а не QML.
void TestChatController::balanceFromServer()
{
    ChatFixture f;
    // До первого запроса остатка нет — окно рисует «неизвестен».
    QCOMPARE(f.chat->balanceText(), QString());
    QVERIFY(!f.chat->balanceBusy());

    const QJsonObject reply{
        {QStringLiteral("is_available"), true},
        {QStringLiteral("balance_infos"),
         QJsonArray{QJsonObject{{QStringLiteral("currency"), QStringLiteral("CNY")},
                                {QStringLiteral("total_balance"), QStringLiteral("110.00")}}}}};
    f.network.replies = {QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact))};

    f.chat->refreshBalance();
    QVERIFY(f.chat->balanceBusy());
    QTRY_VERIFY(!f.chat->balanceBusy());
    QCOMPARE(f.chat->balanceText(), QStringLiteral("остаток: 110.00 CNY"));
    QCOMPARE(f.chat->balanceNote(), QString());

    // Сервер ответил, но остатка не прислал (так делают чужие
    // OpenAI-совместимые прокси): цифра остаётся прежней, а пояснение
    // говорит, почему она не обновилась.
    f.network.replies = {QStringLiteral("{}")};
    f.chat->refreshBalance();
    QTRY_VERIFY(!f.chat->balanceBusy());
    QCOMPARE(f.chat->balanceText(), QStringLiteral("остаток: 110.00 CNY"));
    QVERIFY(f.chat->balanceNote().contains(QStringLiteral("остатка в ответе нет")));
}

// git_diff — не файловый инструмент, а готовая команда: карточка должна
// получить настоящий diff из репозитория проекта, а не отказ «неизвестный
// инструмент».
void TestChatController::gitDiffGoesThroughCommand()
{
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        QSKIP("git не установлен");

    ChatFixture f;
    QVERIFY(runGit(f.project.path(), {QStringLiteral("init"), QStringLiteral("-q")}));
    const QString file = f.project.path() + QStringLiteral("/a.txt");
    QFile a(file);
    QVERIFY(a.open(QIODevice::WriteOnly));
    a.write("one\n");
    a.close();
    QVERIFY(runGit(f.project.path(), {QStringLiteral("add"), QStringLiteral("a.txt")}));
    QVERIFY(runGit(f.project.path(),
                   {QStringLiteral("-c"), QStringLiteral("user.email=t@t"), QStringLiteral("-c"),
                    QStringLiteral("user.name=t"), QStringLiteral("commit"), QStringLiteral("-qm"),
                    QStringLiteral("init")}));
    QVERIFY(a.open(QIODevice::WriteOnly));
    a.write("two\n");
    a.close();

    f.network.replies = {chatReply("", {toolCall(QStringLiteral("call_diff"),
                                                 QStringLiteral("git_diff"), QJsonObject())}),
                         chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что изменилось?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    int row = -1;
    for (int i = f.chat->rowCount() - 1; i >= 0; --i) {
        if (f.role(i, ChatController::KindRole).toString() == QLatin1String("tool")) {
            row = i;
            break;
        }
    }
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("git_diff"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY(card.contains(QStringLiteral("-one")));
    QVERIFY(card.contains(QStringLiteral("+two")));
}

// find_references — единственный инструмент, чей ответ ждёт языковой сервер.
// Проверяется вся цепочка: вызов в схеме → запрос менеджеру → чтение строк
// контекста → карточка и tool-сообщение модели.
void TestChatController::findReferencesGoesThroughServer()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("a.qml"));
    const QString other = f.project.filePath(QStringLiteral("other.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("a.qml"),
                      QByteArrayLiteral("int foo = 1;\nint bar = foo;\n")) == a);
    QVERIFY(
        !writeFile(f.project, QStringLiteral("other.qml"), QByteArrayLiteral("int baz = foo;\n"))
             .isEmpty());

    // Настройки серверов и заглушка — во временных файлах, как у TestLsp.
    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    // Тот же приём, что и в TestLsp: боевой lsp.ini машины не должен решать,
    // поднимается ли сервер в тесте.
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    // Холодный старт: сервер сначала поднимается, и первый вызов ответил бы
    // «ещё запускается» — прогреваем, как это делает открытая вкладка.
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsReferences(a), 10000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_ref"), QStringLiteral("find_references"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("a.qml")},
                                        {QStringLiteral("line"), 2}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("кто использует foo?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(),
             QStringLiteral("find_references"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    // Место в открытом файле и место в файле, которого сервер не открывал:
    // путь берётся из ответа, а строка-контекст — с диска.
    QVERIFY2(card.contains(QStringLiteral("a.qml:2: int bar = foo;")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("other.qml:1: int baz = foo;")), qPrintable(card));

    // Модели ушёл тот же список: без tool-сообщения шаг упрётся в «tool_calls missing».
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_ref"));
    QVERIFY(tool.contains(QStringLiteral("content")));
    QVERIFY(
        tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("other.qml:1")));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// find_symbol — «где объявлен» без чтения файлов: имя уходит серверу
// (workspace/symbol), ответ сводится к «container::name (вид) — путь:строка».
// Объявление без диапазона остаётся путём: такой ответ не пропадает.
void TestChatController::findSymbolGoesThroughServer()
{
    ChatFixture f;
    // Заглушка отвечает на объявления URI открытого документа — он и нужен.
    const QString a = f.project.filePath(QStringLiteral("a.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("a.qml"),
                      QByteArrayLiteral("int foo = 1;\nint bar = foo;\n")) == a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    // Открытых документов нет: сервер поднимается для первого файла проекта.
    manager.prepareWorkspaceSymbols();
    QTRY_VERIFY_WITH_TIMEOUT(manager.prepareWorkspaceSymbols(), 10000);
    // Заглушка называет объявления по URI открытого документа: открываем файл
    // после подъёма сервера — проверены оба пути, и старт с нуля, и ответ.
    QVERIFY(manager.prepareDocument(a));

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_sym"), QStringLiteral("find_symbol"),
                            QJsonObject{{QStringLiteral("query"), QStringLiteral("send")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("где объявлен send?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("find_symbol"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    // Контейнер, вид и место с диапазоном — одной строкой, строка — с 1.
    QVERIFY2(card.contains(QStringLiteral("Chat::send (method) — a.qml:3")), qPrintable(card));
    // Объявление без диапазона — только путь, но тоже в списке.
    QVERIFY2(card.contains(QStringLiteral("sendImpl (function) — a.qml")), qPrintable(card));

    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_sym"));
    QVERIFY(
        tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("Chat::send")));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// Шапка шага: путь открытого файла и диапазон выделения едут в первом же
// сообщении — «поправь тут» перестаёт требовать read_file. Текст выделения —
// только если его прислал композер (флаг контекста активного файла).
void TestChatController::editorContextInStepHeader()
{
    ChatFixture f;
    // Файл в корне проекта: writeFile не создаёт каталогов, а путь в шапке
    // всё равно проверяется от корня ("foo.cpp", не абсолютный).
    const QString path = f.project.filePath(QStringLiteral("foo.cpp"));
    QVERIFY(!writeFile(f.project, QStringLiteral("foo.cpp"),
                       QByteArrayLiteral("int a = 1;\nint b = 2;\n"))
                 .isEmpty());

    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("поправь тут")},
                    {QStringLiteral("editor"),
                     QVariantMap{{QStringLiteral("path"), path},
                                 {QStringLiteral("from"), 3},
                                 {QStringLiteral("to"), 4},
                                 {QStringLiteral("text"), QStringLiteral("int a = 1;")}}}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    QString user;
    const QJsonArray messages = f.lastMessages();
    for (const QJsonValue &value : messages) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() == QLatin1String("user"))
            user = message.value(QStringLiteral("content")).toString();
    }
    // Путь — от корня проекта, строки — как в редакторе (с 1), и правило
    // «тут» рядом с диапазоном, а не отдельным блоком правил.
    QVERIFY2(user.contains(QStringLiteral("Открыт файл foo.cpp, выделены строки 3–4")),
             qPrintable(user));
    QVERIFY2(user.contains(QStringLiteral("«Тут» — это выделение")), qPrintable(user));
    QVERIFY2(user.contains(QStringLiteral("Выделено:")), qPrintable(user));
    QVERIFY2(user.contains(QStringLiteral("int a = 1;")), qPrintable(user));
    // Сам вопрос — после шапки: модель читает сверху вниз и «тут» уже знает.
    QVERIFY(user.indexOf(QStringLiteral("Открыт файл")) <
            user.indexOf(QStringLiteral("поправь тут")));
}

// Полный текст активного документа при выделении не едет вторым блоком: файл
// шёл дважды (шапка с выделением плюс всё содержимое), а платили за него на
// каждом шаге. Взамен приходит строка о том, что остального текста модель не
// видит. Без выделения (каретка) файл по-прежнему едет целиком: экономить
// не на чем.
void TestChatController::editorContextSkipsFullFileWithSelection()
{
    ChatFixture f;
    const QString path = f.project.filePath(QStringLiteral("foo.cpp"));
    const QByteArray body = QByteArrayLiteral("int a = 1;\nint b = 2;\n");
    QVERIFY(!writeFile(f.project, QStringLiteral("foo.cpp"), body).isEmpty());

    // Содержимое последнего вопроса человека: шапка контекста приклеена к нему.
    const auto lastUser = [&f]() {
        QString text;
        const QJsonArray messages = f.lastMessages();
        for (const QJsonValue &value : messages) {
            const QJsonObject message = value.toObject();
            if (message.value(QStringLiteral("role")).toString() == QLatin1String("user"))
                text = message.value(QStringLiteral("content")).toString();
        }
        return text;
    };

    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("поправь тут")},
                    {QStringLiteral("contextName"), QStringLiteral("foo.cpp")},
                    {QStringLiteral("contextText"), QString::fromUtf8(body)},
                    {QStringLiteral("editor"),
                     QVariantMap{{QStringLiteral("path"), path},
                                 {QStringLiteral("from"), 1},
                                 {QStringLiteral("to"), 1},
                                 {QStringLiteral("text"), QStringLiteral("int a = 1;")}}}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    QString user = lastUser();
    QVERIFY2(user.contains(QStringLiteral("Выделено:")), qPrintable(user));
    QVERIFY2(user.contains(QStringLiteral("целиком не приложен")), qPrintable(user));
    // Вторая строка есть только в полном тексте — его в этом ходу быть не должно.
    QVERIFY2(!user.contains(QStringLiteral("int b = 2;")), qPrintable(user));

    // Каретка без выделения: полный текст едет, иначе модели нечего читать.
    f.network.replies = {chatReply(QStringLiteral("ладно"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("что в файле?")},
                    {QStringLiteral("contextName"), QStringLiteral("foo.cpp")},
                    {QStringLiteral("contextText"), QString::fromUtf8(body)},
                    {QStringLiteral("editor"), QVariantMap{{QStringLiteral("path"), path},
                                                           {QStringLiteral("from"), 2},
                                                           {QStringLiteral("to"), 2},
                                                           {QStringLiteral("empty"), true}}}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    user = lastUser();
    QVERIFY2(user.contains(QStringLiteral("int b = 2;")), qPrintable(user));
    QVERIFY2(!user.contains(QStringLiteral("целиком не приложен")), qPrintable(user));
}

// Форматирование после правки: edit_file пишет файл, а выровнять тронутые
// строки агент просит у сервера — сразу, своим запросом rangeFormatting.
// Заглушка вставляет отступ в начало файла, тест проверяет, что правка
// форматирования легла на диск и что вызов завершился как успешный.
void TestChatController::editFileFormatsThroughServer()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("c.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("c.qml"), QByteArrayLiteral("int foo = 1;\n")) ==
            a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    // Прогрев: на холодном старте агент честно не ждёт форматирование.
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsRangeFormatting(a), 10000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("c.qml")},
                                        {QStringLiteral("find"), QStringLiteral("1")},
                                        {QStringLiteral("replace"), QStringLiteral("2")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("поправь единицу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("edit_file"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    // Правка инструмента + правка форматирования: заглушка вставляет четыре
    // пробела в начало файла.
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()), QStringLiteral("    int foo = 2;\n"));
    file.close();

    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_edit"));
    QVERIFY(tool.value(QStringLiteral("content"))
                .toString()
                .contains(QStringLiteral("отформатировано")));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// Автопроверка правки: после edit_file ошибки файла приходят в том же ответе
// инструмента, а не отдельным шагом `diagnostics` (TASKS.md). Срез берётся из
// панели «Проблемы» после pull-запроса того же вида, что у самого инструмента.
void TestChatController::editReportsNewDiagnostics()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("post.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("post.qml"), QByteArrayLiteral("int foo = 1;\n")) ==
            a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_PULL", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    DiagnosticsModel model;
    model.setRootPath(f.project.path());
    LspManager manager;
    manager.setProjectRoot(f.project.path());
    // Модель панели в приложении обновляет ApplicationController; в тесте его нет.
    QObject::connect(&manager, &LspManager::diagnostics, &model,
                     [&model](const QString &path, const QVariantList &items) {
                         model.setFileDiagnostics(path, items);
                     });
    f.chat->setLsp(&manager);
    f.chat->setDiagnostics(&model);

    // Прогрев: правке нужен живой сервер, а не «starting».
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsPullDiagnostics(a), 10000);
    // До правки проблем в модели нет — значит всё, что придёт после записи, новое.
    model.clearAll();

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("post.qml")},
                                        {QStringLiteral("find"), QStringLiteral("1")},
                                        {QStringLiteral("replace"), QStringLiteral("2")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("поправь")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("edit_file"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_edit"));
    const QString content = tool.value(QStringLiteral("content")).toString();
    QVERIFY2(content.contains(QStringLiteral("новых ошибок 1")), qPrintable(content));
    QVERIFY2(content.contains(QStringLiteral("post.qml")), qPrintable(content));

    // Второй заход: та же ошибка была в файле и до правки — новых нет.
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit2"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("post.qml")},
                                        {QStringLiteral("find"), QStringLiteral("2")},
                                        {QStringLiteral("replace"), QStringLiteral("3")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё раз")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    const QJsonObject tool2 =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_edit2"));
    const QString content2 = tool2.value(QStringLiteral("content")).toString();
    QVERIFY2(content2.contains(QStringLiteral("новых ошибок нет")), qPrintable(content2));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    f.chat->setDiagnostics(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_PULL");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// «Вернуть как было» в ленте шага: карточка правки помнит снимок прежнего
// текста (ai/FileHistory), кнопка возвращает файл к нему и после этого
// откатывать больше нечего — повторный вызов пуст, файл не тронут.
void TestChatController::editUndoRestoresPreviousText()
{
    ChatFixture f;
    const QString path = f.project.filePath(QStringLiteral("u.txt"));
    QVERIFY(writeFile(f.project, QStringLiteral("u.txt"), QByteArrayLiteral("old\n")) == path);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("u.txt")},
                                        {QStringLiteral("find"), QStringLiteral("old")},
                                        {QStringLiteral("replace"), QStringLiteral("new")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("замени")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("edit_file"));
    // Путь в роли — не просто признак: по нему QML рисует кнопку, а человек
    // видит, что именно откатится.
    QCOMPARE(f.role(row, ChatController::ToolUndoRole).toString(), QStringLiteral("u.txt"));
    QCOMPARE(readFileText(path), QStringLiteral("new\n"));

    const QString reverted = f.chat->revertToolWrite(row);
    QVERIFY2(reverted.contains(QStringLiteral("вернул")), qPrintable(reverted));
    QCOMPARE(readFileText(path), QStringLiteral("old\n"));
    QVERIFY(f.role(row, ChatController::ToolUndoRole).toString().isEmpty());
    QVERIFY(f.role(row, ChatController::ToolSummaryRole)
                .toString()
                .contains(QStringLiteral("возвращено")));

    // Снимок израсходован: повторный откат ничего не делает и ничего не портит.
    QVERIFY(f.chat->revertToolWrite(row).isEmpty());
    QCOMPARE(readFileText(path), QStringLiteral("old\n"));
}
// Снимки файла лежат стеком (ai/FileHistory): две правки одного файла — две
// карточки, и верхняя откатывает на шаг назад дважды, сначала до текста перед
// второй правкой, а потом до того, что был до первой.
void TestChatController::toolUndoStepsBackTwice()
{
    ChatFixture f;
    const QString path = f.project.filePath(QStringLiteral("s.txt"));
    QVERIFY(writeFile(f.project, QStringLiteral("s.txt"), QByteArrayLiteral("one\n")) == path);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_one"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("s.txt")},
                                        {QStringLiteral("find"), QStringLiteral("one")},
                                        {QStringLiteral("replace"), QStringLiteral("two")}})}),
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_two"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("s.txt")},
                                        {QStringLiteral("find"), QStringLiteral("two")},
                                        {QStringLiteral("replace"), QStringLiteral("three")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("поправь дважды")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(readFileText(path), QStringLiteral("three\n"));

    // Верхняя карточка — вторая правка.
    const int second = lastToolRow(*f.chat);
    QVERIFY(second >= 0);
    QCOMPARE(f.role(second, ChatController::ToolUndoRole).toString(), QStringLiteral("s.txt"));

    const QString first = f.chat->revertToolWrite(second);
    QVERIFY2(first.contains(QStringLiteral("вернул")), qPrintable(first));
    QCOMPARE(readFileText(path), QStringLiteral("two\n"));
    // Снимок не израсходован до конца: под ним есть ещё шаг назад.
    QCOMPARE(f.role(second, ChatController::ToolUndoRole).toString(), QStringLiteral("s.txt"));
    QVERIFY(f.role(second, ChatController::ToolSummaryRole)
                .toString()
                .contains(QStringLiteral("ещё шаг")));

    const QString deeper = f.chat->revertToolWrite(second);
    QVERIFY2(deeper.contains(QStringLiteral("вернул")), qPrintable(deeper));
    QCOMPARE(readFileText(path), QStringLiteral("one\n"));
    // Ниже стек пуст: третий шаг возвращать нечем, и файл не трогается.
    QVERIFY(f.role(second, ChatController::ToolUndoRole).toString().isEmpty());
    QVERIFY(f.chat->revertToolWrite(second).isEmpty());
    QCOMPARE(readFileText(path), QStringLiteral("one\n"));
}

// Переименование — не продолжение разговора: чужой открытый разговор от него
// в текущий проект не переезжает (иначе он молча терялся бы в списке своего
// проекта), а имя ложится в файл даже у разговора без ленты: saveThread()
// пустой разговор на диск не пишет вовсе, и имя терялось.
void TestChatController::renameOpenForeignThreadKeepsProject()
{
    QTemporaryDir history;
    QTemporaryDir other;
    QVERIFY(history.isValid());
    QVERIFY(other.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    const QString foreignId = QStringLiteral("foreign-thread");
    const QString otherRoot = QDir(other.path()).absolutePath();
    QVERIFY(ChatThreads::write(
        foreignId,
        QJsonObject{{QStringLiteral("meta"),
                     QJsonObject{{QStringLiteral("title"), QStringLiteral("чужой")},
                                 {QStringLiteral("updated"),
                                  QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
                                 {QStringLiteral("project"), otherRoot}}},
                    {QStringLiteral("messages"), QJsonArray{}}},
        nullptr));
    QVERIFY(f.chat->openThread(foreignId));
    QVERIFY(f.chat->renameThread(foreignId, QStringLiteral("названный")));
    QCOMPARE(f.chat->threadTitle(), QStringLiteral("названный"));

    // В файле — новое имя и прежний проект: переименование — не переезд.
    const QJsonObject meta = ChatThreads::read(foreignId).value(QStringLiteral("meta")).toObject();
    QCOMPARE(meta.value(QStringLiteral("title")).toString(), QStringLiteral("названный"));
    QCOMPARE(meta.value(QStringLiteral("project")).toString(), otherRoot);

    // И в списке «этот проект» открытый разговор виден — уже с новым именем.
    bool seen = false;
    for (const QVariant &value : f.chat->threads()) {
        const QVariantMap row = value.toMap();
        if (row.value(QStringLiteral("id")).toString() != foreignId)
            continue;
        seen = true;
        QCOMPARE(row.value(QStringLiteral("title")).toString(), QStringLiteral("названный"));
        QVERIFY(row.value(QStringLiteral("foreign")).toBool());
    }
    QVERIFY(seen);

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Порядок списка разговоров: последний — первым. Без своих времён проверка
// была бы слепой: две записи подряд попадают в один тик часов. В окне
// «Разговоры» свежий разговор из-за этого оказывался внизу списка.
void TestChatController::threadsListNewestFirst()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    const QString older = QStringLiteral("older-thread");
    const QString newer = QStringLiteral("newer-thread");
    QVERIFY(ChatThreads::write(older, QJsonObject{{QStringLiteral("messages"), QJsonArray{}}},
                               nullptr));
    QVERIFY(ChatThreads::write(newer, QJsonObject{{QStringLiteral("messages"), QJsonArray{}}},
                               nullptr));
    const QDateTime hourAgo = QDateTime::currentDateTimeUtc().addSecs(-3600);
    QFile olderFile(ChatThreads::path(older));
    QVERIFY(olderFile.open(QIODevice::ReadOnly));
    QVERIFY(olderFile.setFileTime(hourAgo, QFileDevice::FileModificationTime));
    olderFile.close();

    QCOMPARE(ChatThreads::ids(), QStringList({newer, older}));

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Пачка read-only вызовов одного шага считается одновременно, но в ленту и в
// рабочий диалог попадает в порядке вызовов: ответы инструментов обязаны идти
// в том же порядке, в каком объявлены tool_calls, иначе сервер отверг бы шаг.
void TestChatController::parallelReadCallsKeepOrder()
{
    ChatFixture f;
    QVERIFY(!writeFile(f.project, QStringLiteral("a.txt"), QByteArrayLiteral("алфа\n")).isEmpty());
    QVERIFY(!writeFile(f.project, QStringLiteral("b.txt"), QByteArrayLiteral("бета\n")).isEmpty());

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_a"), QStringLiteral("read_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("a.txt")}}),
                   toolCall(QStringLiteral("call_b"), QStringLiteral("read_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("b.txt")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("прочитай оба")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    // Обе карточки на месте, и текст в них — про свой файл.
    QVector<int> rows;
    for (int row = 0; row < f.chat->rowCount(); ++row) {
        if (f.role(row, ChatController::KindRole).toString() == QLatin1String("tool"))
            rows.append(row);
    }
    QCOMPARE(rows.size(), 2);
    QVERIFY(
        f.role(rows.at(0), ChatController::TextRole).toString().contains(QStringLiteral("алфа")));
    QVERIFY(
        f.role(rows.at(1), ChatController::TextRole).toString().contains(QStringLiteral("бета")));

    // Модели ответы ушли в том же порядке, в каком объявлены вызовы.
    const QJsonArray sent = f.lastMessages();
    QStringList ids;
    for (const QJsonValue &value : sent) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() == QLatin1String("tool"))
            ids.append(message.value(QStringLiteral("tool_call_id")).toString());
    }
    QCOMPARE(ids, QStringList({QStringLiteral("call_a"), QStringLiteral("call_b")}));
    // Шаг всё равно один: ход кончился ответом модели, а не вторым запросом на
    // каждый вызов (два запроса — вызовы и финальный ответ).
    QCOMPARE(f.network.requests.size(), 2);
}

// Пачка берёт только чтение: правка того же шага ждёт ответов чтения, а не
// идёт с ними вместе — иначе модель получила бы вывод до того, как файл
// прочитан, а порядок ответов перестал бы быть порядком вызовов.
void TestChatController::parallelBatchStopsAtWrite()
{
    ChatFixture f;
    const QString path = f.project.filePath(QStringLiteral("c.txt"));
    QVERIFY(writeFile(f.project, QStringLiteral("c.txt"), QByteArrayLiteral("old\n")) == path);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_r"), QStringLiteral("read_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("c.txt")}}),
                   toolCall(QStringLiteral("call_w"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("c.txt")},
                                        {QStringLiteral("find"), QStringLiteral("old")},
                                        {QStringLiteral("replace"), QStringLiteral("new")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("прочитай и поправь")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(readFileText(path), QStringLiteral("new\n"));

    const QJsonArray sent = f.lastMessages();
    QStringList ids;
    for (const QJsonValue &value : sent) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() == QLatin1String("tool"))
            ids.append(message.value(QStringLiteral("tool_call_id")).toString());
    }
    QCOMPARE(ids, QStringList({QStringLiteral("call_r"), QStringLiteral("call_w")}));
}

// «Вернуть весь ход», когда один и тот же файл правили дважды: слои стека
// снимаются в обратном порядке, поэтому возвращаются обе правки, а не только
// последняя.
void TestChatController::revertTurnUndoesSameFileTwice()
{
    ChatFixture f;
    const QString path = f.project.filePath(QStringLiteral("t.txt"));
    QVERIFY(writeFile(f.project, QStringLiteral("t.txt"), QByteArrayLiteral("old\n")) == path);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_a"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("t.txt")},
                                        {QStringLiteral("find"), QStringLiteral("old")},
                                        {QStringLiteral("replace"), QStringLiteral("mid")}})}),
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_b"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("t.txt")},
                                        {QStringLiteral("find"), QStringLiteral("mid")},
                                        {QStringLiteral("replace"), QStringLiteral("new")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("две правки")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(readFileText(path), QStringLiteral("new\n"));
    // Обе правки видны панели «Правки хода» — по строке на карточку.
    QCOMPARE(f.chat->turnWrites().size(), 2);

    const QString text = f.chat->revertTurnWrites();
    QVERIFY2(text.contains(QStringLiteral("вернул файлов: 2")), qPrintable(text));
    QCOMPARE(readFileText(path), QStringLiteral("old\n"));
    QVERIFY(f.chat->turnWrites().isEmpty());
}

// Правка своего вопроса: лента откатывается до строки вопроса, текст в ней
// заменяется, и ход начинается заново — второй пары «вопрос-ответ» в истории
// не появляется, а модели уходит именно исправленный вопрос.
void TestChatController::editQuestionRewindsTurn()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("первый ответ")),
                         chatReply(QStringLiteral("второй ответ"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("первый вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    const int afterFirst = f.chat->rowCount();
    QVERIFY(afterFirst >= 2);
    QCOMPARE(f.chat->questionText(0), QStringLiteral("первый вопрос"));
    // Не вопрос — нечего и править.
    QVERIFY(f.chat->questionText(afterFirst - 1).isEmpty());

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("исправленный вопрос")},
                                    {QStringLiteral("rewindRow"), 0}});
    QTRY_VERIFY(!f.chat->busy());

    // Строк столько же: хвост снят, а вторая пара не добавилась.
    QCOMPARE(f.chat->rowCount(), afterFirst);
    QCOMPARE(f.role(0, ChatController::KindRole).toString(), QStringLiteral("user"));
    QCOMPARE(f.role(0, ChatController::TextRole).toString(), QStringLiteral("исправленный вопрос"));
    // Ответ приезжает уже после busy = false: markdown разбирается в пуле.
    QTRY_COMPARE(f.role(afterFirst - 1, ChatController::TextRole).toString(),
                 QStringLiteral("второй ответ"));
    // Модели ушёл ровно один вопрос — исправленный.
    const QJsonArray sent = f.lastMessages();
    QCOMPARE(findMessage(sent, QStringLiteral("user"), QString())
                 .value(QStringLiteral("content"))
                 .toString(),
             QStringLiteral("исправленный вопрос"));
    int userRows = 0;
    for (int row = 0; row < f.chat->rowCount(); ++row) {
        if (f.role(row, ChatController::KindRole).toString() == QLatin1String("user"))
            ++userRows;
    }
    QCOMPARE(userRows, 1);
}

// «Ещё раз»: тот же вопрос без второй пары в ленте — строка вопроса остаётся
// одна, ответ перезаписывается, а не копится.
void TestChatController::retryQuestionKeepsOneRow()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("первый ответ")),
                         chatReply(QStringLiteral("второй ответ"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    const int afterFirst = f.chat->rowCount();

    QVERIFY(f.chat->retryQuestion(0));
    QTRY_VERIFY(!f.chat->busy());

    QCOMPARE(f.network.requests.size(), 2);
    QCOMPARE(f.chat->rowCount(), afterFirst);
    QCOMPARE(f.role(0, ChatController::TextRole).toString(), QStringLiteral("вопрос"));
    QTRY_COMPARE(f.role(afterFirst - 1, ChatController::TextRole).toString(),
                 QStringLiteral("второй ответ"));
    // Строку без вопроса откатывать некуда — «ещё раз» честно отказывает.
    QVERIFY(!f.chat->retryQuestion(afterFirst - 1));
}

// Вложения переживают перезапуск (TASKS.md, P2.6): в строке и в файле треда
// лежат пути и размеры, а не байты, поэтому картинка читается с диска заново.
// Проверяется три входа: ход с вложением, «ещё раз» не у последнего вопроса и
// «ещё раз» после переоткрытия разговора.
void TestChatController::attachmentsSurviveRestart()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    const QString imagePath = f.project.filePath(QStringLiteral("shot.png"));
    QVERIFY(testImage(64, 64).save(imagePath, "PNG"));
    f.chat->setVision(true);

    // Сколько раз картинка реально уехала частями content.
    const auto imageParts = [](const QJsonArray &messages) {
        int count = 0;
        for (const QJsonValue &value : messages) {
            const QJsonArray parts = value.toObject().value(QStringLiteral("content")).toArray();
            for (const QJsonValue &part : parts) {
                if (part.toObject().value(QStringLiteral("type")).toString() ==
                    QLatin1String("image_url"))
                    ++count;
            }
        }
        return count;
    };

    f.network.replies = {
        chatReply(QStringLiteral("первый ответ")), chatReply(QStringLiteral("второй ответ")),
        chatReply(QStringLiteral("третий ответ")), chatReply(QStringLiteral("четвёртый ответ"))};
    const QVariantMap attachment{{QStringLiteral("name"), QStringLiteral("shot.png")},
                                 {QStringLiteral("path"), imagePath},
                                 {QStringLiteral("type"), QStringLiteral("image")},
                                 {QStringLiteral("width"), 64},
                                 {QStringLiteral("height"), 64},
                                 {QStringLiteral("tokens"), 1200}};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что на картинке")},
                                    {QStringLiteral("attachments"), QVariantList{attachment}}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(imageParts(f.lastMessages()), 1);

    // Второй вопрос без вложений: строка первого вопроса перестала быть последней.
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("а теперь без картинки")}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(imageParts(f.lastMessages()), 0);

    // «Ещё раз» не у последнего вопроса: картинки берутся из самой строки.
    QVERIFY(f.chat->retryQuestion(0));
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(imageParts(f.lastMessages()), 1);

    // В файле треда — путь, а не байты: иначе разговор с картинкой весил бы
    // мегабайты, а откат первого вопроса стал бы невозможен после перезапуска.
    QVERIFY(f.chat->saveThread());
    const QString id = f.chat->threadId();
    bool foundThread = false;
    for (QDirIterator walk(history.path(), {QStringLiteral("*.json")}, QDir::Files,
                           QDirIterator::Subdirectories);
         walk.hasNext();) {
        QFile file(walk.next());
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray json = file.readAll();
        if (!json.contains("shot.png"))
            continue;
        foundThread = true;
        QVERIFY(!json.contains("base64"));
    }
    QVERIFY(foundThread);

    // Перезапуск: тот же файл, пустая лента в памяти — «ещё раз» из треда.
    f.chat->newThread();
    QVERIFY(f.chat->openThread(id));
    // Чипы в пузыре вопроса: роль отдаёт вложения строки, а не композера —
    // у картинки есть превью, у файла оно пустое (чип покажет имя).
    const QVariantList chips = f.role(0, ChatController::AttachmentsRole).toList();
    QCOMPARE(chips.size(), 1);
    const QVariantMap chip = chips.first().toMap();
    QCOMPARE(chip.value(QStringLiteral("name")).toString(), QStringLiteral("shot.png"));
    QVERIFY(chip.value(QStringLiteral("image")).toBool());
    QVERIFY(
        chip.value(QStringLiteral("previewUrl")).toString().startsWith(QStringLiteral("file://")));
    QVERIFY(f.chat->retryQuestion(0));
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(imageParts(f.lastMessages()), 1);
    // Индикатор хода знает цену вложений до ответа сервера — оценка из строки.
    QVERIFY(f.chat->turnUsageText().contains(QStringLiteral("1200")));

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Ход, оборванный перезапуском (TASKS.md, P2.6): в файле треда остаётся рабочий
// диалог шага, поэтому продолжение идёт с того же места — сделанный вызов не
// повторяется и второго вопроса в ленте не появляется.
void TestChatController::resumeTurnContinuesInterruptedTurn()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    QString threadId;
    {
        ChatFixture f;
        QVERIFY(
            !writeFile(f.project, QStringLiteral("a.txt"), QByteArrayLiteral("hello\n")).isEmpty());
        // Первый шаг — вызов инструмента, второй запрос висит: так выглядит
        // оборванный ход (аналог падения — процесса-владельца больше нет).
        FakeReplySpec hang;
        hang.hang = true;
        f.network.replies = {
            chatReply(QString(),
                      {toolCall(QStringLiteral("call_read"), QStringLiteral("read_file"),
                                QJsonObject{{QStringLiteral("path"), QStringLiteral("a.txt")}})}),
            hang};
        f.chat->sendRequest(
            QVariantMap{{QStringLiteral("text"), QStringLiteral("прочитай a.txt")}});
        // Второй запрос ушёл — первый шаг закрыт целиком (вызов и ответ на него).
        QTRY_COMPARE(f.network.requests.size(), 2);
        QVERIFY(lastToolRow(*f.chat) > 0);
        QVERIFY(f.chat->busy());
        // Именно так ход и попадает на диск в бою: на границе шага (postStep).
        QVERIFY(f.chat->saveThread());
        threadId = f.chat->threadId();
    }

    // Перезапуск: другой контроллер, тот же файл треда и тот же каталог истории.
    ChatFixture g;
    QVERIFY(g.chat->openThread(threadId));
    QVERIFY(g.chat->resumeAvailable());
    QVERIFY2(g.chat->resumeHint().contains(QStringLiteral("1")), qPrintable(g.chat->resumeHint()));
    // Идущий ход продолжать нельзя — только оборванный.
    QVERIFY(!g.chat->busy());

    g.network.replies = {chatReply(QStringLiteral("готово"))};
    QVERIFY(g.chat->resumeTurn());
    QVERIFY(!g.chat->resumeAvailable());
    QTRY_VERIFY(!g.chat->busy());

    // Модели ушёл тот же рабочий диалог: её вызов и ответ инструмента — без
    // второго вопроса и без повторного чтения файла.
    const QJsonArray sent = g.lastMessages();
    const QJsonObject tool = findMessage(sent, QStringLiteral("tool"), QStringLiteral("call_read"));
    QVERIFY(!tool.isEmpty());
    QVERIFY(tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("hello")));
    bool callBack = false;
    for (const QJsonValue &value : sent) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() != QLatin1String("assistant"))
            continue;
        if (!message.value(QStringLiteral("tool_calls")).toArray().isEmpty())
            callBack = true;
    }
    QVERIFY(callBack);
    QCOMPARE(findMessage(sent, QStringLiteral("user"), QString())
                 .value(QStringLiteral("content"))
                 .toString(),
             QStringLiteral("прочитай a.txt"));
    QTRY_VERIFY(g.chat->debugDumpFeed().contains(QStringLiteral("готово")));

    // Ход дошёл до ответа — продолжать в нём больше нечего, и в файл он тоже
    // больше не пишется.
    QTRY_VERIFY(g.chat->rowCount() > 0);
    QVERIFY(g.chat->saveThread());
    QVERIFY(!g.chat->resumeAvailable());
    bool turnInFile = false;
    for (QDirIterator walk(history.path(), {QStringLiteral("*.json")}, QDir::Files,
                           QDirIterator::Subdirectories);
         walk.hasNext();) {
        QFile file(walk.next());
        QVERIFY(file.open(QIODevice::ReadOnly));
        if (file.readAll().contains("\"turn\""))
            turnInFile = true;
    }
    QVERIFY(!turnInFile);

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Ревизия правок хода: список того, что тронул ход, дифф «на диске» против
// снимка и откат всего хода. Честная граница проверяется отдельно: снимок один
// на файл, поэтому после отката список пуст.
void TestChatController::turnWritesListAndRevert()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    const QString path = f.project.filePath(QStringLiteral("t.txt"));
    QVERIFY(writeFile(f.project, QStringLiteral("t.txt"), QByteArrayLiteral("old\n")) == path);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("t.txt")},
                                        {QStringLiteral("find"), QStringLiteral("old")},
                                        {QStringLiteral("replace"), QStringLiteral("new")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("замени")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(readFileText(path), QStringLiteral("new\n"));

    const QVariantList writes = f.chat->turnWrites();
    QCOMPARE(writes.size(), 1);
    const QVariantMap write = writes.first().toMap();
    QCOMPARE(write.value(QStringLiteral("path")).toString(), QStringLiteral("t.txt"));

    // Дифф — readonly-просмотр для панели: снимок «old» против диска «new».
    const QString diff = f.chat->turnWriteDiff(write.value(QStringLiteral("row")).toInt());
    QVERIFY2(diff.contains(QStringLiteral("new")), qPrintable(diff));
    QVERIFY2(diff.contains(QStringLiteral("old")), qPrintable(diff));

    const QString reverted = f.chat->revertTurnWrites();
    QVERIFY2(reverted.contains(QStringLiteral("вернул")), qPrintable(reverted));
    QCOMPARE(readFileText(path), QStringLiteral("old\n"));
    // Снимок израсходован: список правок хода пуст, второй откат нечего делать.
    QVERIFY(f.chat->turnWrites().isEmpty());
    QVERIFY(f.chat->revertTurnWrites().contains(QStringLiteral("нечего")));

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Дифф прямо в ленте (TASKS.md, «Чат»): та же строка, что у панели «Правки
// хода», но у самой карточки шага — и «оставить как есть» без правки файла.
void TestChatController::toolDiffOpensAndAccepts()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    const QString path = f.project.filePath(QStringLiteral("t.txt"));
    QVERIFY(writeFile(f.project, QStringLiteral("t.txt"), QByteArrayLiteral("old\n")) == path);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_edit"), QStringLiteral("edit_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("t.txt")},
                                        {QStringLiteral("find"), QStringLiteral("old")},
                                        {QStringLiteral("replace"), QStringLiteral("new")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("замени")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    // По умолчанию блок спрятан: дифф читает файл с диска, а не бесплатен.
    QCOMPARE(f.role(row, ChatController::ToolDiffRole).toString(), QString());

    // Первый клик — открыть, второй — закрыть: состояние живёт в модели.
    const QString diff = f.chat->toggleToolDiff(row);
    QVERIFY2(diff.contains(QStringLiteral("new")), qPrintable(diff));
    QVERIFY2(diff.contains(QStringLiteral("old")), qPrintable(diff));
    QCOMPARE(f.role(row, ChatController::ToolDiffRole).toString(), diff);
    QCOMPARE(f.chat->toggleToolDiff(row), QString());
    QCOMPARE(f.role(row, ChatController::ToolDiffRole).toString(), QString());

    // «Оставить как есть» — решение человека, а не правка файла: снимок
    // забывается, откат по этой карточке больше не предлагается.
    f.chat->toggleToolDiff(row);
    QVERIFY2(f.chat->acceptToolWrite(row).contains(QStringLiteral("оставил")), "нет итога");
    QCOMPARE(f.role(row, ChatController::ToolUndoRole).toString(), QString());
    QCOMPARE(f.role(row, ChatController::ToolDiffRole).toString(), QString());
    QVERIFY(f.role(row, ChatController::ToolSummaryRole)
                .toString()
                .contains(QStringLiteral("оставлено")));
    QCOMPARE(readFileText(path), QStringLiteral("new\n"));
    QVERIFY(f.chat->turnWrites().isEmpty());
    // И диффа, и откатa больше нет: снимок израсходован решением, а не правкой.
    QCOMPARE(f.chat->toggleToolDiff(row), QString());
    QVERIFY(f.chat->revertToolWrite(row).isEmpty());

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Поиск по переписке: по строке на совпадение, с окном вокруг него и
// подсветкой. Пустой запрос — пустой список: «искать всё» — это не поиск.
void TestChatController::searchFindsMessagesInFeed()
{
    ChatFixture f;
    f.chat->debugAppend(QStringLiteral("user"), QStringLiteral("где чинится падение?"));
    f.chat->debugAppend(QStringLiteral("tool"),
                        QStringLiteral("строка без совпадения\n"
                                       "  int Broken(void) { return 1; }  \n"));
    f.chat->debugAppend(QStringLiteral("assistant"), QStringLiteral("в функции <Broken>"));

    QVERIFY(f.chat->searchMessages(QString()).isEmpty());
    QVERIFY(f.chat->searchMessages(QStringLiteral("   ")).isEmpty());
    QVERIFY(f.chat->searchMessages(QStringLiteral("нет-такого")).isEmpty());

    const QVariantList hits = f.chat->searchMessages(QStringLiteral("broken"));
    QCOMPARE(hits.size(), 2);
    const QVariantMap first = hits.at(0).toMap();
    // Номер строки — как у ленты: по нему QML прокручивает к найденному.
    QCOMPARE(first.value(QStringLiteral("row")).toInt(), 1);
    QCOMPARE(first.value(QStringLiteral("kind")).toString(), QStringLiteral("tool"));
    // Отступы срезаны, совпадение — внутри строки, а не в её начале.
    QCOMPARE(first.value(QStringLiteral("snippet")).toString(),
             QStringLiteral("int Broken(void) { return 1; }"));
    QVERIFY(
        first.value(QStringLiteral("html")).toString().contains(QStringLiteral("<b>Broken</b>")));

    // «<» в тексте экранируется: подсветка не должна превращаться в разметку
    // из чужого ответа.
    const QVariantMap second = hits.at(1).toMap();
    QCOMPARE(second.value(QStringLiteral("row")).toInt(), 2);
    const QString html = second.value(QStringLiteral("html")).toString();
    QVERIFY2(html.contains(QStringLiteral("&lt;")), qPrintable(html));
    QVERIFY2(!html.contains(QStringLiteral("<Broken>")), qPrintable(html));

    // Длинная строка обрезается окном вокруг совпадения: в минифицированном
    // коде начало строки совпадения не показывает.
    f.chat->debugAppend(QStringLiteral("tool"), QString(200, QLatin1Char('a')) +
                                                    QStringLiteral("Needle") +
                                                    QString(200, QLatin1Char('b')));
    const QVariantList longHits = f.chat->searchMessages(QStringLiteral("needle"));
    QCOMPARE(longHits.size(), 1);
    const QString snippet = longHits.first().toMap().value(QStringLiteral("snippet")).toString();
    QVERIFY2(snippet.size() <= 122, qPrintable(snippet));
    QVERIFY2(snippet.contains(QStringLiteral("Needle")), qPrintable(snippet));
    QVERIFY2(snippet.startsWith(QStringLiteral("…")), qPrintable(snippet));
    QVERIFY2(snippet.endsWith(QStringLiteral("…")), qPrintable(snippet));
}

// Правила проекта: AGENTS.md в корне едет в system, а не в историю, и стоит
// после режима и доступа — файл не может включить запись в режиме «Вопрос».
void TestChatController::agentsRulesTravelInSystem()
{
    ChatFixture f;
    const QString rule = QStringLiteral("Собирать только через cmake --build build.");
    QVERIFY(writeFile(f.project, QStringLiteral("AGENTS.md"), rule.toUtf8() + "\n") ==
            f.project.filePath(QStringLiteral("AGENTS.md")));

    f.network.replies = {chatReply(QStringLiteral("ок"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(!f.chat->busy());

    const QJsonObject system = findMessage(f.lastMessages(), QStringLiteral("system"), QString());
    const QString text = system.value(QStringLiteral("content")).toString();
    QVERIFY2(text.contains(rule), qPrintable(text));
    QVERIFY(text.contains(QStringLiteral("главнее режим и доступ")));
    // Режим и доступ по-прежнему впереди правил: файл их не заменяет.
    QVERIFY(text.indexOf(QStringLiteral("Доступ полный")) < text.indexOf(rule));

    // Файла нет — и блока правил в system тоже нет, без пустой шапки.
    QVERIFY(QFile::remove(f.project.filePath(QStringLiteral("AGENTS.md"))));
    f.network.replies = {chatReply(QStringLiteral("ок"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё")}});
    QTRY_VERIFY(!f.chat->busy());
    const QString next = findMessage(f.lastMessages(), QStringLiteral("system"), QString())
                             .value(QStringLiteral("content"))
                             .toString();
    QVERIFY(!next.contains(QStringLiteral("Правила проекта")));
}

// Один шаг — одна сборка сообщений (TASKS.md, P5): массив, который ушёл в теле
// запроса, — это и тот, по которому посчитаны порог сжатия и потолок ответа.
// До правки на шаг приходилось три сборки (сжатие, подсказка про урезанный
// бюджет, тело). Вторая, которая остаётся, — не про запрос: addUsage считает
// по ней est для калибровки уже после ответа (в ленте к тому времени стоит
// текст ответа, и массив другой).
void TestChatController::oneRequestBuildsMessagesOnce()
{
    ChatFixture f;
    const int before = f.chat->composeCount();
    f.network.replies = {chatReply(QStringLiteral("ок"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(f.network.requests.size(), 1);
    QCOMPARE(f.chat->composeCount() - before, 2);
}

// Оценку контекста зовут часто и по разным поводам: contextText/contextPercent —
// на каждый пересчёт вёрстки из QML, toolClipLimit — на каждый вызов
// инструмента, addUsage — на каждый шаг цикла. Пока запрос не менялся, вход у
// всех один и тот же — сборка нужна один раз; изменилось содержимое — кэш снят.
void TestChatController::contextTokensCachedUntilStateChanges()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("ок ответ"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    // Ответ ложится в строку асинхронно (блоки markdown считаются в пуле):
    // без ожидания оценка считалась бы по ещё пустой заглушке.
    QTRY_VERIFY_WITH_TIMEOUT(
        !f.role(f.chat->rowCount() - 1, ChatController::TextRole).toString().isEmpty(), 20000);

    const int before = f.chat->composeCount();
    const int tokens = f.chat->contextTokens();
    QCOMPARE(f.chat->composeCount() - before, 1);
    QCOMPARE(f.chat->contextTokens(), tokens);
    QVERIFY(!f.chat->contextText().isEmpty());
    QVERIFY(f.chat->contextPercent() >= 0);
    QCOMPARE(f.chat->composeCount() - before, 1);

    // Лента выросла (новый вопрос и ответ) — запрос другой, и кэш снят: оценка
    // пересобирает его заново, а не показывает вчерашнюю цифру.
    f.network.replies = {chatReply(QStringLiteral("второй ответ"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("второй вопрос подлиннее")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QTRY_VERIFY_WITH_TIMEOUT(
        !f.role(f.chat->rowCount() - 1, ChatController::TextRole).toString().isEmpty(), 20000);

    const int afterTurn = f.chat->composeCount();
    const int grown = f.chat->contextTokens();
    QCOMPARE(f.chat->composeCount() - afterTurn, 1);
    QVERIFY2(grown > tokens, qPrintable(QStringLiteral("%1 -> %2").arg(tokens).arg(grown)));
    // И снова без пересборки, сколько ни спрашивай.
    f.chat->contextTokens();
    f.chat->contextText();
    QCOMPARE(f.chat->composeCount() - afterTurn, 1);
}

// Опись кэша оценки сверяется по полям, а правила проекта — с диска: AGENTS.md
// проверяется статом на каждый зов ProjectRules::text, поэтому опись опрашивает
// его не чаще раза в kRulesRecheckMs. Правка правил доезжает до цифры бюджета
// после перепроверки (сам запрос всё это время собирается заново и правила берёт
// свежие), а до неё оценки не пересобираются зря.
void TestChatController::rulesChangeReachesContextBudget()
{
    ChatFixture f;
    QVERIFY(writeFile(f.project, QStringLiteral("AGENTS.md"), QByteArray("Коротко.\n")) ==
            f.project.filePath(QStringLiteral("AGENTS.md")));
    const int before = f.chat->contextTokens();
    const int composes = f.chat->composeCount();

    QByteArray big;
    for (int i = 0; i < 60; ++i)
        big += QByteArray("Собирать только через cmake --build build, иначе мимо.\n");
    QVERIFY(writeFile(f.project, QStringLiteral("AGENTS.md"), big) ==
            f.project.filePath(QStringLiteral("AGENTS.md")));

    // Тут же после записи — ещё старая цифра и ни одной сборки: диск опрашивается
    // по часам, а не на каждый зов вёрстки.
    QCOMPARE(f.chat->contextTokens(), before);
    QCOMPARE(f.chat->composeCount(), composes);
    // Перепроверка прошла — правила выросли, и оценка это увидела.
    QTRY_VERIFY_WITH_TIMEOUT(f.chat->contextTokens() > before, 5000);
}

// Треды: разговор — файл в каталоге истории. Новый разговор сохраняет прежний,
// переключение возвращает его ленту, заголовок берётся из первого вопроса, а
// итог токенов считается по строкам, а не по текущему ходу.
void TestChatController::threadsSwitchAndPersist()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("ответ один")),
                         chatReply(QStringLiteral("ответ два"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("первый вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    const int rowsOfFirst = f.chat->rowCount();
    const QString firstId = f.chat->threadId();
    QVERIFY(!firstId.isEmpty());
    QCOMPARE(f.chat->threadTitle(), QStringLiteral("первый вопрос"));
    // Итог по треду — сумма по строкам вопросов: 100 вход + 10 выход из заглушки.
    QCOMPARE(f.chat->threadUsageText(), QStringLiteral("тред: 110 ток."));
    QVERIFY(f.chat->saveThread());

    // Новый разговор: лента пустая, прежний лежит в списке.
    f.chat->newThread();
    QCOMPARE(f.chat->rowCount(), 0);
    QVERIFY(f.chat->threadId().isEmpty());
    const QVariantList threads = f.chat->threads();
    QCOMPARE(threads.size(), 1);
    const QVariantMap meta = threads.first().toMap();
    QCOMPARE(meta.value(QStringLiteral("id")).toString(), firstId);
    QCOMPARE(meta.value(QStringLiteral("title")).toString(), QStringLiteral("первый вопрос"));
    QCOMPARE(meta.value(QStringLiteral("tokens")).toInt(), 110);

    // Второй разговор — отдельным файлом, а не поверх первого.
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("второй вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(f.chat->threadId() != firstId);
    QVERIFY(f.chat->saveThread());
    QCOMPARE(f.chat->threads().size(), 2);

    // Переключение возвращает ленту первого разговора целиком.
    QVERIFY(f.chat->openThread(firstId));
    QCOMPARE(f.chat->rowCount(), rowsOfFirst);
    QCOMPARE(f.role(0, ChatController::TextRole).toString(), QStringLiteral("первый вопрос"));
    QCOMPARE(f.chat->threadTitle(), QStringLiteral("первый вопрос"));
    QCOMPARE(f.chat->threadUsageText(), QStringLiteral("тред: 110 ток."));
    // Ход не идёт: цена хода у перечитанного разговора своя и нулевая.
    QCOMPARE(f.chat->turnUsageText(), QString());

    // Удаление: файла больше нет, и открыть его нельзя.
    QVERIFY(f.chat->removeThread(firstId));
    QCOMPARE(f.chat->rowCount(), 0);
    QVERIFY(!f.chat->openThread(firstId));

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}
// Поиск по разговорам: заголовок и текст строк одного файла — поэтому ищет
// контроллер, а список разговоров остаётся тем же списком.
void TestChatController::searchThreadsByText()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("про полимеры")),
                         chatReply(QStringLiteral("про другое")),
                         chatReply(QStringLiteral("про третье"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("первый вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    // Текст ответа пишется после разбора markdown в пуле агента: к моменту
    // «ход кончился» строка уже есть, а текст в ней ещё пуст — ждём его, иначе
    // на диск уйдёт пустой ответ.
    QTRY_VERIFY(f.chat->rowCount() > 1);
    QTRY_VERIFY(!f.role(1, ChatController::TextRole).toString().isEmpty());
    QVERIFY(f.chat->saveThread());
    const QString firstId = f.chat->threadId();
    f.chat->newThread();
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("второй вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    QTRY_VERIFY(f.chat->rowCount() > 1);
    QTRY_VERIFY(!f.role(1, ChatController::TextRole).toString().isEmpty());
    QVERIFY(f.chat->saveThread());
    const QString secondId = f.chat->threadId();

    // Пустой запрос — не поиск: список остаётся списком.
    QCOMPARE(f.chat->searchThreads(QStringLiteral("  ")).size(), 2);
    QVERIFY(f.chat->searchThreads(QStringLiteral("нет-такого")).isEmpty());

    // Совпадение в тексте ответа: разговор найден вместе со строкой ленты,
    // на которой его открывать.
    const QVariantList byText = f.chat->searchThreads(QStringLiteral("полимер"));
    QCOMPARE(byText.size(), 1);
    const QVariantMap textHit = byText.first().toMap();
    QCOMPARE(textHit.value(QStringLiteral("id")).toString(), firstId);
    QCOMPARE(textHit.value(QStringLiteral("row")).toInt(), 1);
    QVERIFY(
        textHit.value(QStringLiteral("snippet")).toString().contains(QStringLiteral("полимер")));

    // Совпадение в тексте первого вопроса второго разговора — тоже строка 0.
    const QVariantList byPrompt = f.chat->searchThreads(QStringLiteral("второй"));
    QCOMPARE(byPrompt.size(), 1);
    QCOMPARE(byPrompt.first().toMap().value(QStringLiteral("id")).toString(), secondId);
    QCOMPARE(byPrompt.first().toMap().value(QStringLiteral("row")).toInt(), 0);

    // Заголовок и текст расходятся после «правки вопроса»: заголовок остаётся
    // от первого вопроса, а строка уже другая. Тогда разговор находится по
    // заголовку, и строки для перехода нет (−1) — открывается начало.
    QVERIFY(f.chat->openThread(firstId));
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("совсем другой вопрос")},
                    {QStringLiteral("rewindRow"), 0}});
    QTRY_VERIFY(!f.chat->busy());
    QTRY_VERIFY(!f.role(1, ChatController::TextRole).toString().isEmpty());
    QVERIFY(f.chat->saveThread());
    const QVariantList byTitle = f.chat->searchThreads(QStringLiteral("первый"));
    QCOMPARE(byTitle.size(), 1);
    const QVariantMap titleHit = byTitle.first().toMap();
    QCOMPARE(titleHit.value(QStringLiteral("id")).toString(), firstId);
    QCOMPARE(titleHit.value(QStringLiteral("row")).toInt(), -1);
    QVERIFY(
        titleHit.value(QStringLiteral("snippet")).toString().contains(QStringLiteral("заголовке")));

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Проект разговора — часть шапки файла (meta.project): по нему список
// показывает свои разговоры и прячет чужие. Файл без поля (разговор записан
// до обновления) виден всегда: иначе после обновления список был бы пустым.
void TestChatController::threadsFilteredByProject()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("ответ один")),
                         chatReply(QStringLiteral("ответ два")),
                         chatReply(QStringLiteral("ответ три"))};

    // Первый разговор — в проекте фикстуры.
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("в своём проекте")}});
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(f.chat->saveThread());
    const QString ownId = f.chat->threadId();
    QCOMPARE(f.chat->threadProject(), QDir(f.project.path()).absolutePath());

    // Второй — в другом проекте: корень подменяется, как при открытии папки.
    QTemporaryDir other;
    QVERIFY(other.isValid());
    f.chat->newThread();
    f.chat->setProjectRoot(other.path());
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("в другом проекте")}});
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(f.chat->saveThread());
    const QString otherId = f.chat->threadId();
    QCOMPARE(f.chat->threadProject(), QDir(other.path()).absolutePath());

    // Файл без поля project — как у разговоров, записанных до обновления.
    const QString legacyId = QStringLiteral("legacy-thread");
    QVERIFY(ChatThreads::write(
        legacyId,
        QJsonObject{{QStringLiteral("meta"),
                     QJsonObject{{QStringLiteral("title"), QStringLiteral("старый")},
                                 {QStringLiteral("updated"),
                                  QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}}},
                    {QStringLiteral("messages"), QJsonArray{}}},
        nullptr));

    // Свой проект — открытый: разговор из другого проекта спрятан, а файл без
    // поля остался (его проект неизвестен — прятать его не за что).
    const QVariantList current = f.chat->threads();
    QCOMPARE(current.size(), 2);
    bool otherSeen = false;
    bool legacySeen = false;
    for (const QVariant &value : current) {
        const QVariantMap row = value.toMap();
        const QString id = row.value(QStringLiteral("id")).toString();
        if (id == otherId) {
            otherSeen = true;
            QCOMPARE(row.value(QStringLiteral("project")).toString(),
                     QFileInfo(other.path()).fileName());
            QVERIFY(!row.value(QStringLiteral("foreign")).toBool());
        } else if (id == legacyId) {
            legacySeen = true;
            QCOMPARE(row.value(QStringLiteral("project")).toString(), QString());
            QVERIFY(!row.value(QStringLiteral("foreign")).toBool());
        }
    }
    QVERIFY(otherSeen);
    QVERIFY(legacySeen);

    // «Все проекты»: прежний разговор возвращается в список — уже как чужой.
    const QVariantList all = f.chat->threads(true);
    QCOMPARE(all.size(), 3);
    for (const QVariant &value : all) {
        const QVariantMap row = value.toMap();
        if (row.value(QStringLiteral("id")).toString() != ownId)
            continue;
        QVERIFY(row.value(QStringLiteral("foreign")).toBool());
        QCOMPARE(row.value(QStringLiteral("project")).toString(),
                 QFileInfo(f.project.path()).fileName());
    }

    // Поиск идёт тем же отбором: чужой разговор не находится, пока не
    // включены все проекты.
    QCOMPARE(f.chat->searchThreads(QStringLiteral("в своём проекте")).size(), 0);
    QCOMPARE(f.chat->searchThreads(QStringLiteral("в своём проекте"), true).size(), 1);

    // Открытый разговор виден при любом отборе. Корень вернулся к проекту
    // фикстуры — otherId теперь чужой, но он же и открытый: список «этот
    // проект» обязан его показать, иначе в шапке окна «открыт: …», а строки
    // этого разговора в списке нет (переименовать его из списка нечем).
    const QString closedForeign = QStringLiteral("closed-foreign");
    QVERIFY(ChatThreads::write(
        closedForeign,
        QJsonObject{{QStringLiteral("meta"),
                     QJsonObject{{QStringLiteral("title"), QStringLiteral("закрытый чужой")},
                                 {QStringLiteral("updated"),
                                  QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
                                 {QStringLiteral("project"), QDir(other.path()).absolutePath()}}},
                    {QStringLiteral("messages"), QJsonArray{}}},
        nullptr));
    f.chat->setProjectRoot(QDir(f.project.path()).absolutePath());
    const QVariantList withCurrent = f.chat->threads();
    QCOMPARE(withCurrent.size(), 3); // свой, открытый чужой и файл без поля
    bool currentForeignSeen = false;
    for (const QVariant &value : withCurrent) {
        const QVariantMap row = value.toMap();
        if (row.value(QStringLiteral("id")).toString() != otherId)
            continue;
        currentForeignSeen = true;
        QVERIFY(row.value(QStringLiteral("current")).toBool());
        QVERIFY(row.value(QStringLiteral("foreign")).toBool());
        QCOMPARE(row.value(QStringLiteral("project")).toString(),
                 QFileInfo(other.path()).fileName());
    }
    QVERIFY(currentForeignSeen);
    // Закрытый чужой по-прежнему спрятан, пока не включены все проекты.
    QCOMPARE(f.chat->threads(true).size(), 4);
    QVERIFY(ChatThreads::remove(closedForeign));
    f.chat->setProjectRoot(QDir(other.path()).absolutePath());

    // Продолжение в другом проекте переписывает шапку: разговор переезжает в
    // текущий проект, а не остаётся в старом списке.
    QVERIFY(f.chat->openThread(ownId));
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("продолжим")}});
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(f.chat->saveThread());
    QCOMPARE(f.chat->threadProject(), QDir(other.path()).absolutePath());
    QCOMPARE(f.chat->threads().size(), 3);

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// Заголовок — не приговор первого вопроса: имя правится (renameThread) и у
// открытого разговора, и у закрытого, переживает перечитывание файла, а
// пустое имя — отказ.
void TestChatController::renameThreadKeepsTitle()
{
    QTemporaryDir history;
    QVERIFY(history.isValid());
    const QByteArray savedDir = qgetenv("CHUI_HISTORY_DIR");
    qputenv("CHUI_HISTORY_DIR", QFile::encodeName(history.path()));

    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("ответ один")),
                         chatReply(QStringLiteral("ответ два"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("первый вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(f.chat->saveThread());
    const QString firstId = f.chat->threadId();
    QCOMPARE(f.chat->threadTitle(), QStringLiteral("первый вопрос"));

    // Открытый разговор: имя меняется сразу, лишние пробелы снимаются, а файл
    // пишется тем же путём, что и отложенная запись.
    QVERIFY(f.chat->renameThread(firstId, QStringLiteral("  про панель  ")));
    QCOMPARE(f.chat->threadTitle(), QStringLiteral("про панель"));
    QCOMPARE(f.chat->threads().first().toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("про панель"));

    // Пустое имя и неизвестный id — отказ: заголовок остаётся прежним.
    QVERIFY(!f.chat->renameThread(firstId, QStringLiteral("   ")));
    QCOMPARE(f.chat->threadTitle(), QStringLiteral("про панель"));
    QVERIFY(!f.chat->renameThread(QStringLiteral("нет-такого"), QStringLiteral("имя")));

    // Перечитывание с диска: имя берётся из шапки, а не из первого вопроса.
    f.chat->newThread();
    QVERIFY(f.chat->openThread(firstId));
    QCOMPARE(f.chat->threadTitle(), QStringLiteral("про панель"));

    // Закрытый разговор: имя пишется мимо памяти — только в файл. Второй
    // разговор заводится с нуля: вопрос в открытом остался бы его же строкой,
    // а нужен именно отдельный файл.
    f.chat->newThread();
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("второй вопрос")}});
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(f.chat->saveThread());
    const QString secondId = f.chat->threadId();
    QVERIFY(secondId != firstId);
    QVERIFY(f.chat->openThread(firstId));
    QVERIFY(f.chat->renameThread(secondId, QStringLiteral("второй, названный")));
    bool renamed = false;
    for (const QVariant &value : f.chat->threads()) {
        const QVariantMap row = value.toMap();
        if (row.value(QStringLiteral("id")).toString() != secondId)
            continue;
        renamed = true;
        QCOMPARE(row.value(QStringLiteral("title")).toString(),
                 QStringLiteral("второй, названный"));
    }
    QVERIFY(renamed);
    // Лента переименованного разговора цела: правка идёт в шапку, а не в тело.
    QVERIFY(f.chat->openThread(secondId));
    QCOMPARE(f.chat->threadTitle(), QStringLiteral("второй, названный"));
    QCOMPARE(f.role(0, ChatController::TextRole).toString(), QStringLiteral("второй вопрос"));

    // Потолок заголовка тот же, что у первого вопроса: список — одна строка.
    QVERIFY(f.chat->renameThread(secondId, QString(80, QChar(0x044F))));
    QCOMPARE(f.chat->threadTitle().size(), 48);
    QVERIFY(f.chat->threadTitle().endsWith(QChar(0x2026)));

    if (savedDir.isEmpty())
        qunsetenv("CHUI_HISTORY_DIR");
    else
        qputenv("CHUI_HISTORY_DIR", savedDir);
}

// rename_symbol — три шага: подготовка, правки у сервера, запись на диск.
// Проверяется и то, что правки легли именно в файл, а не только в карточку:
// модель после ответа работает с диском как с источником истины.
void TestChatController::renameSymbolWritesFiles()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("a.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("a.qml"),
                      QByteArrayLiteral("int foo = 1;\nint bar = foo;\n")) == a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsRename(a), 10000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_rename"), QStringLiteral("rename_symbol"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("a.qml")},
                                        {QStringLiteral("line"), 1},
                                        {QStringLiteral("character"), 5},
                                        {QStringLiteral("new_name"), QStringLiteral("qux")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("переименуй foo в qux")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("rename_symbol"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("qux")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("a.qml")), qPrintable(card));

    // Правка на диске: заглушка меняет первое имя в строке 0.
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(file.readAll());
    file.close();
    QCOMPARE(text, QStringLiteral("int qux = 1;\nint bar = foo;\n"));

    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_rename"));
    QVERIFY(tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("qux")));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// prepareRename с null — «переименовать нельзя»: вызов обязан закончиться
// ошибкой с причиной, а не «правок нет» и не записью вслепую.
void TestChatController::renameSymbolRefusesWhenServerSaysNo()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("b.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("b.qml"), QByteArrayLiteral("int foo = 1;\n")) ==
            a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsRename(a), 10000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_rename"), QStringLiteral("rename_symbol"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("b.qml")},
                                        {QStringLiteral("line"), 1},
                                        // Колонка 100 — то самое «нельзя» (0-based 99).
                                        {QStringLiteral("character"), 100},
                                        {QStringLiteral("new_name"), QStringLiteral("qux")}})}),
        chatReply(QStringLiteral("не вышло"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("переименуй")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("rename_symbol"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    QVERIFY(f.role(row, ChatController::TextRole).toString().contains(QStringLiteral("нельзя")));

    // Файл не тронут: отказ до правок.
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()), QStringLiteral("int foo = 1;\n"));
    file.close();

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// code_action — два ответа сервера подряд, как у rename: без index агент
// получает список действий с номерами, с index — применяет выбранное. Проверяется
// и то, что правки легли в файл, и что недоступное действие честно помечено.
void TestChatController::codeActionListsThenApplies()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("act.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("act.qml"), QByteArrayLiteral("int foo = 1;\n")) ==
            a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsCodeActions(a), 10000);

    // Три ответа модели: список, применение выбранного номера и итог.
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_actions"), QStringLiteral("code_action"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("act.qml")},
                                        {QStringLiteral("line"), 1}})}),
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_apply"), QStringLiteral("code_action"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("act.qml")},
                                        {QStringLiteral("line"), 1},
                                        {QStringLiteral("index"), 1}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(
        QVariantMap{{QStringLiteral("text"), QStringLiteral("поправь ошибку в act.qml")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 30000);

    // Список: номера с 1 (по ним и повторяют вызов) и причина недоступности
    // второго действия — без неё модель тыкала бы в него вслепую.
    const QJsonObject listed =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_actions"));
    const QString listText = listed.value(QStringLiteral("content")).toString();
    QVERIFY2(listText.contains(QStringLiteral("1. Добавить #include <cstdio> [quickfix]")),
             qPrintable(listText));
    QVERIFY2(listText.contains(QStringLiteral("недоступно: нужен C++20")), qPrintable(listText));
    QVERIFY2(listText.contains(QStringLiteral("повтори вызов с index")), qPrintable(listText));

    // Применение: правка сервера на диске, а не только в карточке.
    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("code_action"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    QFile file(a);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()),
             QStringLiteral("#include <cstdio>\nint foo = 1;\n"));
    file.close();

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// call_hierarchy — «кто это зовёт»: обратный ход к find_references. Заглушка
// отдаёт один вызывающий символ с двумя местами вызова; в карточке должны быть
// имя символа, имя вызывающего и строка ВЫЗОВА (из fromRanges), а не строка
// объявления вызывающего.
void TestChatController::callHierarchyFindsCallers()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("call.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("call.qml"),
                      QByteArrayLiteral("function foo() {}\nfunction caller() {\n")) == a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsCallHierarchy(a), 10000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_hier"), QStringLiteral("call_hierarchy"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("call.qml")},
                                        {QStringLiteral("line"), 1},
                                        {QStringLiteral("character"), 10}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("кто зовёт foo")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 30000);

    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_hier"));
    const QString text = message.value(QStringLiteral("content")).toString();
    QVERIFY2(text.contains(QStringLiteral("символ: foo (function)")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("вызовов: 1")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("bar")), qPrintable(text));
    // Строка 6 (с 1) — место вызова из fromRanges; строка 2 было бы объявление.
    QVERIFY2(text.contains(QStringLiteral("call.qml:6")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("зовёт 2 раз")), qPrintable(text));

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(),
             QStringLiteral("call_hierarchy"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// Второе направление того же инструмента: direction=outgoing возвращает не
// вызывающих, а тех, кого зовёт сам символ. Разбор ответа другой (to вместо
// from), поэтому проверяется отдельно: строка — из fromRanges, а не из
// объявления вызываемого.
void TestChatController::callHierarchyFindsCallees()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("call.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("call.qml"),
                      QByteArrayLiteral("function foo() { baz() }\nfunction baz() {}\n")) == a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsCallHierarchy(a), 10000);
    QVERIFY(manager.supportsOutgoingCalls(a));

    f.network.replies = {
        chatReply(
            QString(),
            {toolCall(QStringLiteral("call_out"), QStringLiteral("call_hierarchy"),
                      QJsonObject{{QStringLiteral("path"), QStringLiteral("call.qml")},
                                  {QStringLiteral("line"), 1},
                                  {QStringLiteral("character"), 10},
                                  {QStringLiteral("direction"), QStringLiteral("outgoing")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("кого зовёт foo")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 30000);

    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_out"));
    const QString text = message.value(QStringLiteral("content")).toString();
    QVERIFY2(text.contains(QStringLiteral("символ: foo (function)")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("исходящих вызовов: 1")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("baz")), qPrintable(text));
    // Строка 7 (с 1) — место вызова из fromRanges; 4 было бы объявление baz.
    QVERIFY2(text.contains(QStringLiteral("call.qml:7")), qPrintable(text));

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// Сервер объявил только incomingCalls: второе направление должно отказать
// словами, а не вернуть пустой список («никого не зовёт»).
void TestChatController::callHierarchyRefusesMissingDirection()
{
    ChatFixture f;
    const QString a = f.project.filePath(QStringLiteral("call.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("call.qml"),
                      QByteArrayLiteral("function foo() {}\n")) == a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_STUB_NO_OUT", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    f.chat->setLsp(&manager);
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsIncomingCalls(a), 10000);
    QVERIFY(!manager.supportsOutgoingCalls(a));

    f.network.replies = {
        chatReply(
            QString(),
            {toolCall(QStringLiteral("call_out"), QStringLiteral("call_hierarchy"),
                      QJsonObject{{QStringLiteral("path"), QStringLiteral("call.qml")},
                                  {QStringLiteral("line"), 1},
                                  {QStringLiteral("direction"), QStringLiteral("outgoing")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("кого зовёт foo")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 30000);

    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_out"));
    const QString text = message.value(QStringLiteral("content")).toString();
    QVERIFY2(text.contains(QStringLiteral("не умеет искать исходящие вызовы")), qPrintable(text));

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);

    manager.stopAll();
    f.chat->setLsp(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_STUB_NO_OUT");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// diagnostics — срез модели в UI-потоке: запроса к серверу нет, ошибки уже
// пришли push-ом. Проверяется, что до модели дошли строки, а не голая «нет»,
// и что отбор по файлу работает.
void TestChatController::diagnosticsReachModel()
{
    ChatFixture f;
    DiagnosticsModel model;
    model.setRootPath(f.project.path());
    const QString a = f.project.filePath(QStringLiteral("a.cpp"));
    // Строки и колонки — LSP-координаты (с нуля), как их прислал бы сервер.
    model.setFileDiagnostics(
        a,
        QVariantList{QVariantMap{{QStringLiteral("line"), 2},
                                 {QStringLiteral("character"), 4},
                                 {QStringLiteral("severity"), 1},
                                 {QStringLiteral("message"), QStringLiteral("нет такой функции")},
                                 {QStringLiteral("source"), QStringLiteral("clangd")}}});
    f.chat->setDiagnostics(&model);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_diag"), QStringLiteral("diagnostics"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("a.cpp")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что сломалось?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("diagnostics"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    // Строка с 1, источник в скобках — то, что нужно модели, чтобы понять,
    // чей сервер это сказал.
    QVERIFY2(card.contains(QStringLiteral("a.cpp:3: ошибка: нет такой функции (clangd)")),
             qPrintable(card));
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_diag"));
    QVERIFY(tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("ошибок 1")));

    // Файл без диагностики — честное «проблем нет», а не пустая карточка и не
    // ошибка инструмента: сервер просто ничего не говорил про этот файл.
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_clean"), QStringLiteral("diagnostics"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("b.cpp")}})}),
        chatReply(QStringLiteral("чисто"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("а b.cpp?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    const int cleanRow = lastToolRow(*f.chat);
    QVERIFY(cleanRow >= 0);
    QCOMPARE(f.role(cleanRow, ChatController::ToolOkRole).toBool(), true);
    QVERIFY2(f.role(cleanRow, ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("b.cpp: проблем нет")),
             qPrintable(f.role(cleanRow, ChatController::TextRole).toString()));

    f.chat->setDiagnostics(nullptr);
}

// Диагностика по запросу: агент пишет файлы мимо редактора, а clangd 3.17 push
// после такой правки не шлёт — поэтому ветка `diagnostics` сначала спрашивает
// сервер сама и ждёт ответа (не дольше kDiagnosticsTimeoutMs), и только потом
// отдаёт срез модели.
void TestChatController::diagnosticsPullsFromServer()
{
    ChatFixture f;
    DiagnosticsModel model;
    model.setRootPath(f.project.path());
    const QString a = f.project.filePath(QStringLiteral("pull.qml"));
    QVERIFY(writeFile(f.project, QStringLiteral("pull.qml"),
                      QByteArrayLiteral("int foo = 1;\nint bar = 2;\n")) == a);

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    qputenv("CHUI_LSP_INI", QFile::encodeName(lspDir.filePath(QStringLiteral("lsp.ini"))));
    qputenv("CHUI_LSP_STUB", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_PULL", QByteArrayLiteral("1"));
    qputenv("CHUI_LSP_QML", QCoreApplication::applicationFilePath().toUtf8());

    LspManager manager;
    manager.setProjectRoot(f.project.path());
    // Модель панели в приложении обновляет ApplicationController; в тесте его
    // нет, поэтому сигнал менеджера ведём в модель сами — так же, как это
    // делает агент в бою.
    QObject::connect(&manager, &LspManager::diagnostics, &model,
                     [&model](const QString &path, const QVariantList &items) {
                         model.setFileDiagnostics(path, items);
                     });
    f.chat->setLsp(&manager);
    f.chat->setDiagnostics(&model);

    // Холодный старт: без открытого документа спросить некого.
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsPullDiagnostics(a), 10000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_pull"), QStringLiteral("diagnostics"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("pull.qml")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что с ошибками?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    // Ошибка пришла из ответа на запрос, а не из push: заглушка push шлёт —
    // сразу после ответа на workspace/configuration, — но вызов агента ждёт
    // pullDiagnostics (строка 1 в push, строка 2 в ответе на запрос).
    QCOMPARE(model.count(), 1);
    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("diagnostics"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("pull.qml:2: ошибка")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("ошибок 1")), qPrintable(card));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    f.chat->setDiagnostics(nullptr);
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_PULL");
    qunsetenv("CHUI_LSP_QML");
    qunsetenv("CHUI_LSP_INI");
}

// web_answer — свой асинхронный путь: не QProcess, а QNetworkReply, и шаг
// продолжается из его finished. Проверяем, что тело Instant Answer дошло до
// модели tool-сообщением с тем же id, а в ленту легла разобранная карточка.
void TestChatController::webAnswerReachesModel()
{
    ChatFixture f;
    const QJsonObject instant{
        {QStringLiteral("Heading"), QStringLiteral("Qt")},
        {QStringLiteral("AbstractText"), QStringLiteral("Кроссплатформенный фреймворк.")},
        {QStringLiteral("AbstractURL"), QStringLiteral("https://ru.wikipedia.org/wiki/Qt")}};
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_web"), QStringLiteral("web_answer"),
                            QJsonObject{{QStringLiteral("query"), QStringLiteral("qt")}})}),
        QString::fromUtf8(QJsonDocument(instant).toJson(QJsonDocument::Compact)),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что такое Qt?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    int row = -1;
    for (int i = f.chat->rowCount() - 1; i >= 0; --i) {
        if (f.role(i, ChatController::KindRole).toString() == QLatin1String("tool")) {
            row = i;
            break;
        }
    }
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("web_answer"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("Кроссплатформенный фреймворк.")), qPrintable(card));

    // Следующий запрос обязан увидеть tool-сообщение с тем же id: иначе сервер
    // ответит «assistant message with tool_calls missing».
    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_web"));
    QVERIFY(!message.isEmpty());
    QVERIFY(message.value(QStringLiteral("content"))
                .toString()
                .contains(QStringLiteral("мгновенный ответ")));

    // Схема при полном доступе объявляет сетевые инструменты — иначе модель
    // о них не знает, сколько бы кода ни было в контроллере.
    const QJsonArray tools = f.lastRequest().value(QStringLiteral("tools")).toArray();
    QVERIFY(toolNames(tools).contains(QStringLiteral("web_answer")));
    QVERIFY(toolNames(tools).contains(QStringLiteral("web_fetch")));
}

// ── Транспорт сети: страница, код ответа, редирект, потолки, права ───────────
// Транспорт — единственное место сетевых инструментов, которое до сих пор не
// было покрыто: проверки адреса и разбор HTML живут в TestWebTools, а что
// делает handleWebReply с настоящим ответом сервера — видно только здесь.
void TestChatController::webFetchReturnsPageText()
{
    ChatFixture f;
    FakeReplySpec page{
        QStringLiteral("<html><head><title>Т</title></head><body><h1>Заголовок</h1>"
                       "<script>var x = 1;</script><p>Первый абзац &amp; хвост</p></body></html>")};
    page.contentType = QStringLiteral("text/html; charset=utf-8");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/a")}})}),
        page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("web_fetch"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    // Шапка: адрес, код, тип. Без неё модель гадает по обрывку текста.
    QVERIFY2(card.contains(QStringLiteral("url: https://example.com/a")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("http: 200")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("тип: text/html; charset=utf-8")), qPrintable(card));
    // HTML разобран в текст: ни разметки, ни скриптов в выводе нет.
    QVERIFY2(card.contains(QStringLiteral("Первый абзац & хвост")), qPrintable(card));
    QVERIFY(!card.contains(QStringLiteral("var x")));
    QVERIFY(!card.contains(QStringLiteral("<h1>")));

    // GET ушёл по адресу инструмента; в очереди адресов он второй (первый —
    // запрос шага, третий — продолжение шага после инструмента).
    QCOMPARE(f.network.urls.size(), 3);
    QCOMPARE(f.network.urls.at(1).toString(), QStringLiteral("https://example.com/a"));
}

// Ссылка с пробелом в пути («…/Qt (framework)») доходит до сервера: раньше
// строгий разбор адреса отвергал её до запроса. В сеть уходит канонический
// адрес с %20 — тот же, который проверили (checkUrl отдаёт его наружу).
void TestChatController::webFetchEncodesPathWithSpace()
{
    ChatFixture f;
    FakeReplySpec page{QStringLiteral("<html><body><p>страница</p></body></html>")};
    page.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                            QJsonObject{{QStringLiteral("url"),
                                         QStringLiteral("https://example.com/Qt (framework)")}})}),
        page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    QCOMPARE(f.network.urls.size(), 3);
    // Сравниваем кодированный вид: QUrl::toString() пробел раскодирует.
    QCOMPARE(QString::fromUtf8(f.network.urls.at(1).toEncoded()),
             QStringLiteral("https://example.com/Qt%20(framework)"));
}

// Страница с 404 — всё ещё текст для модели, но зелёной карточка быть не должна.
void TestChatController::webFetchKeepsHttpError()
{
    ChatFixture f;
    FakeReplySpec missing{QStringLiteral("<html><body><p>Страница не найдена</p></body></html>")};
    missing.status = 404;
    missing.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/gone")}})}),
        missing, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("http: 404")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("Страница не найдена")), qPrintable(card));
}

// Редирект идёт вторым запросом, а не внутри QNetworkAccessManager: каждый хоп
// проверяется заново, и в карточке — конечный адрес, а не первый.
void TestChatController::webFetchFollowsRedirectByHand()
{
    ChatFixture f;
    FakeReplySpec jump;
    jump.status = 302;
    jump.redirect = QStringLiteral("https://example.com/final");
    FakeReplySpec page{QStringLiteral("<p>Конец маршрута</p>")};
    page.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                            QJsonObject{{QStringLiteral("url"),
                                         QStringLiteral("https://example.com/start")}})}),
        jump, page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("url: https://example.com/final")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("Конец маршрута")), qPrintable(card));

    // Два GET: start и final. Одного запроса с автоматическим редиректом быть не
    // должно — именно поэтому политика редиректов ручная.
    QCOMPARE(f.network.urls.size(), 4);
    QCOMPARE(f.network.urls.at(2).toString(), QStringLiteral("https://example.com/final"));
}

// Адрес редиректа QUrl отдаёт раскодированным: «%20» в query превращался в
// пробел, и собранный нами же адрес получал отказ «url не разобран». Проверка
// приватности должна видеть адрес в том виде, в каком он уйдёт в сеть.
void TestChatController::webFetchFollowsEncodedRedirect()
{
    ChatFixture f;
    FakeReplySpec jump;
    jump.status = 302;
    jump.redirect = QStringLiteral("https://example.com/final?q=Qt%20Creator");
    FakeReplySpec page{QStringLiteral("<p>Поиск по Qt Creator</p>")};
    page.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                            QJsonObject{{QStringLiteral("url"),
                                         QStringLiteral("https://example.com/start")}})}),
        jump, page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    QVERIFY2(f.role(row, ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("Поиск по Qt Creator")),
             qPrintable(f.role(row, ChatController::TextRole).toString()));

    // Второй хоп ушёл туда же, куда вёл Location, и ничего не потерял в пути.
    QCOMPARE(f.network.urls.size(), 4);
    QCOMPARE(f.network.urls.at(2).toEncoded(),
             QByteArrayLiteral("https://example.com/final?q=Qt%20Creator"));
}

// Публичная ссылка на приватный адрес — главный обход запрета: второй хоп не
// должен уйти вообще.
void TestChatController::webFetchRefusesPrivateRedirect()
{
    ChatFixture f;
    FakeReplySpec jump;
    jump.status = 302;
    jump.redirect = QStringLiteral("http://192.168.1.1/admin");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/jump")}})}),
        jump, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("редирект на запрещённый адрес")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("192.168.1.1")), qPrintable(card));
    // Второго хопа не было: приватный адрес не запрашивался.
    QCOMPARE(f.network.urls.size(), 3);
}

// Потолок тела — наш срез, а не ошибка сети: вызов остаётся успешным, но шапка
// говорит, что страница не вся.
void TestChatController::webFetchCapsBody()
{
    ChatFixture f;
    FakeReplySpec huge{QString(WebTools::kFetchMaxBytes + 4096, QLatin1Char('x'))};
    huge.contentType = QStringLiteral("text/plain");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/huge")}})}),
        huge, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    // Обрыв по нашему потолку — не ошибка сети (см. handleWebReply).
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("тело обрезано")), qPrintable(card));

    // Второй потолок (12 КБ) виден в том, что ушло модели: в ленте карточка режется
    // раньше (kToolFeedLimit), и пометка о срезе до неё не доходит.
    const QJsonObject message =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_fetch"));
    const QString sent = message.value(QStringLiteral("content")).toString();
    QVERIFY2(sent.contains(QStringLiteral("ответ обрезан")), qPrintable(sent.left(200)));
    QVERIFY(sent.size() < WebTools::kFetchTextLimit + 1024);
}

// Ошибка сети без ответа сервера: модели уходит причина, карточка — красная.
void TestChatController::webFetchReportsNetworkError()
{
    ChatFixture f;
    FakeReplySpec broken;
    broken.status = 0; // HTTP-ответа не было вовсе
    broken.error = QNetworkReply::HostNotFoundError;
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://none.example/x")}})}),
        broken, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("ошибка сети")), qPrintable(card));
    // Кода ответа не было — значит, в выводе только причина, без «HTTP 0 ·».
    QVERIFY(!card.contains(QStringLiteral("HTTP")));
}

// Instant Answer, который не разобрался в JSON: честная ошибка, а не пустой
// «мгновенный ответ». Заодно видно, что вопрос ушёл параметром q.
void TestChatController::webAnswerReportsBrokenJson()
{
    ChatFixture f;
    FakeReplySpec broken{QStringLiteral("<html><body>не json</body></html>")};
    broken.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_web"), QStringLiteral("web_answer"),
                            QJsonObject{{QStringLiteral("query"), QStringLiteral("qt creator")}})}),
        broken, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что такое Qt?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    QVERIFY2(f.role(row, ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("Instant Answer не разобрался")),
             qPrintable(f.role(row, ChatController::TextRole).toString()));

    const QUrl asked = f.network.urls.at(1);
    QCOMPARE(asked.host(), QStringLiteral("api.duckduckgo.com"));
    QVERIFY(asked.query().contains(QStringLiteral("q=qt creator")));
    QVERIFY(asked.query().contains(QStringLiteral("no_html=1")));
}

// Сеть — исходящий трафик, и «Спрашивать» её не разрешает: отказ приходит и в
// карточку, и модели, а запрос наружу не уходит.
void TestChatController::webNeedsFullAccess()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("ask"));
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/a")}})}),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    QVERIFY2(
        f.role(row, ChatController::TextRole).toString().contains(QStringLiteral("сеть запрещена")),
        qPrintable(f.role(row, ChatController::TextRole).toString()));
    // Наружу ушли только запросы к модели (шаг и его продолжение) — GET не было.
    QCOMPARE(f.network.urls.size(), 2);
}

// Доступ «Спрашивать по одному вызову» (TASKS.md, P2.6): инструменты правки
// объявлены, но каждый такой вызов сначала спрашивает человека. Схема у него
// та же, что при полном доступе, — иначе модель не знала бы, что правка вообще
// возможна, и подтверждать было бы нечего.
void TestChatController::confirmModeAsksBeforeWrite()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("confirm"));
    const QString path = f.project.filePath(QStringLiteral("n.txt"));
    QVERIFY(!QFile::exists(path));

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_write"), QStringLiteral("write_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("n.txt")},
                                        {QStringLiteral("content"), QStringLiteral("привет\n")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("создай файл")}});

    // Пауза: карточка ждёт решения, а файла ещё нет.
    QTRY_VERIFY(f.chat->promptPending());
    QVERIFY(!f.chat->busy());
    QVERIFY(!QFile::exists(path));
    QCOMPARE(f.network.requests.size(), 1);

    QStringList schemaNames;
    for (const QJsonValue &value : QJsonDocument::fromJson(f.network.requests.first())
                                       .object()
                                       .value(QStringLiteral("tools"))
                                       .toArray())
        schemaNames.append(value.toObject()
                               .value(QStringLiteral("function"))
                               .toObject()
                               .value(QStringLiteral("name"))
                               .toString());
    QVERIFY(schemaNames.contains(QStringLiteral("write_file")));
    QVERIFY(schemaNames.contains(QStringLiteral("run_command")));

    const int row = f.promptRow();
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::PromptApprovalRole).toBool(), true);
    // Форма та же, что у ask_user: варианты кнопками. Ответов три — только
    // этот вызов, в этой сессии, всегда — и четвёртая кнопка «Отклонить».
    QCOMPARE(f.role(row, ChatController::PromptOptionsRole).toStringList(),
             (QStringList{QStringLiteral("Разрешить"), QStringLiteral("В этой сессии"),
                          QStringLiteral("Всегда"), QStringLiteral("Отклонить")}));
    // В шапке видно, что именно разрешают: инструмент и путь.
    const QString question = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(question.contains(QStringLiteral("write_file")), qPrintable(question));
    QVERIFY2(question.contains(QStringLiteral("n.txt")), qPrintable(question));

    // Разрешение — вызов идёт ровно тем же путём, что и при полном доступе.
    f.chat->answerPrompt(row, QStringLiteral("Разрешить"));
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(readFileText(path), QStringLiteral("привет\n"));
    const int toolRow = lastToolRow(*f.chat);
    QVERIFY(toolRow >= 0);
    QCOMPARE(f.role(toolRow, ChatController::ToolNameRole).toString(),
             QStringLiteral("write_file"));
    QCOMPARE(f.role(toolRow, ChatController::ToolOkRole).toBool(), true);
    // Карточка закрыта ответом, а шаг продолжился: модель получила вывод вызова.
    QCOMPARE(f.role(f.promptRow(), ChatController::PromptAnsweredRole).toBool(), true);
    QCOMPARE(f.role(f.promptRow(), ChatController::PromptAnswerRole).toString(),
             QStringLiteral("Разрешить"));
    QCOMPARE(f.network.requests.size(), 2);
}

// Чтение, поиск и диагностика ничего не меняют: в режиме подтверждения они идут
// без карточек. Иначе ход в двадцать чтений дал бы двадцать вопросов подряд, и
// подтверждение перестало бы быть контролем.
void TestChatController::confirmModeSkipsReadOnlyCalls()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("confirm"));
    const QString path = f.project.filePath(QStringLiteral("r.txt"));
    QVERIFY(writeFile(f.project, QStringLiteral("r.txt"), QByteArrayLiteral("строка\n")) == path);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_read"), QStringLiteral("read_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("r.txt")}})}),
        chatReply(QStringLiteral("прочитал"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри файл")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    QVERIFY(!f.chat->promptPending());
    QCOMPARE(f.promptRow(), -1);
    const int toolRow = lastToolRow(*f.chat);
    QVERIFY(toolRow >= 0);
    QCOMPARE(f.role(toolRow, ChatController::ToolNameRole).toString(), QStringLiteral("read_file"));
    QCOMPARE(f.role(toolRow, ChatController::ToolOkRole).toBool(), true);
    QCOMPARE(f.network.requests.size(), 2);
}

// Отказ — это решение человека, а не ошибка инструмента: модели уходит текст
// «человек отклонил» с пояснением (если его написали), карточка в ленте не
// красная, а вызов не выполняется. Ход при этом продолжается.
void TestChatController::confirmModeRefusalGoesBackToModel()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("confirm"));
    const QString path = f.project.filePath(QStringLiteral("n.txt"));

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_write"), QStringLiteral("write_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("n.txt")},
                                        {QStringLiteral("content"), QStringLiteral("привет\n")}})}),
        chatReply(QStringLiteral("ладно, объясню текстом"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("создай файл")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    QVERIFY(row >= 0);

    // Свой ответ вместо кнопки: пояснение к отказу не теряется.
    f.chat->answerPrompt(row, QStringLiteral("не надо, объясни"));
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    QVERIFY(!QFile::exists(path));
    const int toolRow = lastToolRow(*f.chat);
    QVERIFY(toolRow >= 0);
    // ok = true: отказ — не сбой инструмента.
    QCOMPARE(f.role(toolRow, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(toolRow, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("отклонён")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("объясни")), qPrintable(card));
    // Шаг продолжился с отказом в истории вызовов.
    QCOMPARE(f.network.requests.size(), 2);
    const QJsonObject tool =
        findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_write"));
    QVERIFY2(tool.value(QStringLiteral("content")).toString().contains(QStringLiteral("отклонён")),
             qPrintable(tool.value(QStringLiteral("content")).toString()));
}

// Молчание не бывает согласием: по таймауту подтверждение закрывается отказом,
// файл не пишется, а ход идёт дальше (см. startApproval).
void TestChatController::confirmModeTimeoutDeniesCall()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("confirm"));
    const QString path = f.project.filePath(QStringLiteral("n.txt"));

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_write"), QStringLiteral("write_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("n.txt")},
                                        {QStringLiteral("content"), QStringLiteral("привет\n")}})}),
        chatReply(QStringLiteral("не буду"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("создай файл")}});
    QTRY_VERIFY(f.chat->promptPending());
    QVERIFY(f.chat->debugFirePromptTimeout(false));
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    QVERIFY(!QFile::exists(path));
    const int toolRow = lastToolRow(*f.chat);
    QVERIFY(toolRow >= 0);
    QVERIFY2(
        f.role(toolRow, ChatController::TextRole).toString().contains(QStringLiteral("отклонён")),
        qPrintable(f.role(toolRow, ChatController::TextRole).toString()));
}

// «В этой сессии»: одобренный вызов запоминается правилом на время окна и в
// том же ходе второй такой вызов идёт уже без карточки (TASKS.md, P6).
void TestChatController::confirmSessionApprovalSkipsNextQuestion()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("confirm"));
    const QString path = f.project.filePath(QStringLiteral("n.txt"));

    // Два вызова одного инструмента по одному пути в одном шаге: первый
    // спрашивает, второй проходит по правилу.
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_one"), QStringLiteral("write_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("n.txt")},
                                        {QStringLiteral("content"), QStringLiteral("a\n")}}),
                   toolCall(QStringLiteral("call_two"), QStringLiteral("write_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("n.txt")},
                                        {QStringLiteral("content"), QStringLiteral("b\n")},
                                        {QStringLiteral("overwrite"), true}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("запиши файл")}});

    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    QVERIFY(row >= 0);
    f.chat->answerPrompt(row, QStringLiteral("В этой сессии"));
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);

    // Вторая карточка не появилась: шаг дошёл до ответа модели двумя запросами.
    QCOMPARE(f.network.requests.size(), 2);
    QCOMPARE(readFileText(path), QStringLiteral("b\n"));
    int prompts = 0;
    for (int r = 0; r < f.chat->rowCount(); ++r) {
        if (f.role(r, ChatController::KindRole).toString() == QLatin1String("prompt"))
            ++prompts;
    }
    QCOMPARE(prompts, 1);

    // Правило одно и сессионное — на диск оно не ложится.
    const QVariantList rules = f.chat->approvalRules();
    QCOMPARE(rules.size(), 1);
    const QVariantMap rule = rules.at(0).toMap();
    QCOMPARE(rule.value(QStringLiteral("scope")).toString(), QStringLiteral("session"));
    QCOMPARE(rule.value(QStringLiteral("tool")).toString(), QStringLiteral("write_file"));
    QCOMPARE(rule.value(QStringLiteral("kind")).toString(), QStringLiteral("path"));
    QCOMPARE(rule.value(QStringLiteral("value")).toString(), QStringLiteral("n.txt"));
    QVERIFY(ApprovalRules::loadAlways().isEmpty());
}

// «Всегда»: правило ложится в ai.ini и переживает перезапуск — второй
// контроллер с тем же файлом читает его в конструкторе и не спрашивает.
void TestChatController::confirmAlwaysApprovalPersistsToDisk()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("confirm"));
    const QString path = f.project.filePath(QStringLiteral("n.txt"));

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_write"), QStringLiteral("write_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("n.txt")},
                                        {QStringLiteral("content"), QStringLiteral("привет\n")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("создай файл")}});
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    QVERIFY(row >= 0);
    f.chat->answerPrompt(row, QStringLiteral("Всегда"));
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(readFileText(path), QStringLiteral("привет\n"));

    const QVariantList rules = f.chat->approvalRules();
    QCOMPARE(rules.size(), 1);
    QCOMPARE(rules.at(0).toMap().value(QStringLiteral("scope")).toString(),
             QStringLiteral("always"));
    const QVector<ApprovalRules::Rule> saved = ApprovalRules::loadAlways();
    QCOMPARE(saved.size(), 1);
    QCOMPARE(saved.at(0).tool, QStringLiteral("write_file"));
    QCOMPARE(saved.at(0).kind, QStringLiteral("path"));
    QCOMPARE(saved.at(0).value, QStringLiteral("n.txt"));

    // Второй контроллер с тем же ai.ini (CHUI_AI_INI из ChatFixture):
    // правило читается при старте, и вызов идёт без карточки.
    FakeNetwork second;
    second.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_again"), QStringLiteral("write_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("n.txt")},
                                        {QStringLiteral("content"), QStringLiteral("ещё\n")},
                                        {QStringLiteral("overwrite"), true}})}),
        chatReply(QStringLiteral("перезаписал"))};
    ChatController fresh;
    fresh.setTransport(&second);
    fresh.applySettings(QStringLiteral("test-key"), QStringLiteral("http://127.0.0.1:9"),
                        QStringLiteral("test-model"), 0, -1);
    fresh.setMode(QStringLiteral("agent"));
    fresh.setAccess(QStringLiteral("confirm"));
    fresh.setProjectRoot(f.project.path());
    QCOMPARE(fresh.approvalRules().size(), 1);
    fresh.sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("перепиши файл")}});
    QTRY_VERIFY_WITH_TIMEOUT(!fresh.busy(), 20000);
    QVERIFY(!fresh.promptPending());
    QCOMPARE(second.requests.size(), 2);
    QCOMPARE(readFileText(path), QStringLiteral("ещё\n"));
}

// Свои правила: префикс команды пропускает подходящие вызовы без вопроса,
// не подходящие — спрашивает; снятое правило возвращает вопрос.
void TestChatController::confirmRulesAddAndRemove()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("confirm"));

    // Негодные правила не добавляются и объясняют причину.
    QVERIFY(!f.chat
                 ->addApprovalRule(QStringLiteral("session"), QStringLiteral("read_file"),
                                   QStringLiteral("exact"), QStringLiteral("x"))
                 .isEmpty());
    QVERIFY(!f.chat
                 ->addApprovalRule(QStringLiteral("session"), QStringLiteral("run_command"),
                                   QStringLiteral("regex"), QStringLiteral("["))
                 .isEmpty());
    QVERIFY(!f.chat
                 ->addApprovalRule(QStringLiteral("session"), QStringLiteral("run_command"),
                                   QStringLiteral("prefix"), QString())
                 .isEmpty());
    QVERIFY(f.chat->approvalRules().isEmpty());

    // Префикс «echo» покрывает «echo ok», но не «printf x».
    QVERIFY(f.chat
                ->addApprovalRule(QStringLiteral("session"), QStringLiteral("run_command"),
                                  QStringLiteral("prefix"), QStringLiteral("echo"))
                .isEmpty());
    const QVariantList rules = f.chat->approvalRules();
    QCOMPARE(rules.size(), 1);
    QCOMPARE(rules.at(0).toMap().value(QStringLiteral("label")).toString(),
             QStringLiteral("run_command · префикс «echo»"));

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_echo"), QStringLiteral("run_command"),
                            QJsonObject{{QStringLiteral("command"), QStringLiteral("echo ok")}})}),
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_printf"), QStringLiteral("run_command"),
                            QJsonObject{{QStringLiteral("command"), QStringLiteral("printf x")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("скажи ok")}});

    // Первый вызов прошёл без вопроса, второй — нет.
    QTRY_VERIFY(f.chat->promptPending());
    const int row = f.promptRow();
    QVERIFY(row >= 0);
    const QString question = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(question.contains(QStringLiteral("printf x")), qPrintable(question));
    f.chat->answerPrompt(row, QStringLiteral("Отклонить"));
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 20000);
    QCOMPARE(f.network.requests.size(), 3);

    // Правило снято — тот же префикс снова спрашивает.
    QVERIFY(f.chat->removeApprovalRule(QStringLiteral("session"), QStringLiteral("run_command"),
                                       QStringLiteral("prefix"), QStringLiteral("echo")));
    QVERIFY(f.chat->approvalRules().isEmpty());

    // «Всегда» — на диск, и снятие убирает его оттуда же.
    QVERIFY(f.chat
                ->addApprovalRule(QStringLiteral("always"), QStringLiteral("web_fetch"),
                                  QStringLiteral("host"), QStringLiteral("Example.COM"))
                .isEmpty());
    QCOMPARE(ApprovalRules::loadAlways().size(), 1);
    QCOMPARE(ApprovalRules::loadAlways().at(0).value, QStringLiteral("example.com"));
    QVERIFY(f.chat->removeApprovalRule(QStringLiteral("always"), QStringLiteral("web_fetch"),
                                       QStringLiteral("host"), QStringLiteral("example.com")));
    QVERIFY(ApprovalRules::loadAlways().isEmpty());
}

void TestChatController::browserRefusedWhenAsking()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("ask"));
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_browser"), QStringLiteral("browser"),
                            QJsonObject{
                                {QStringLiteral("action"), QStringLiteral("open")},
                                {QStringLiteral("url"), QStringLiteral("https://example.com/")}})}),
        chatReply(QStringLiteral("понял, не открываю"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("browser"));
    // ok = false — это отказ доступа, а не сбой инструмента (как у web_fetch).
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString summary = f.role(row, ChatController::ToolSummaryRole).toString();
    QVERIFY2(summary.contains(QStringLiteral("Спрашивать")), qPrintable(summary));
}

void TestChatController::browserWaitsForApproval()
{
    ChatFixture f;
    f.chat->setAccess(QStringLiteral("confirm"));
    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_browser"), QStringLiteral("browser"),
                            QJsonObject{{QStringLiteral("action"), QStringLiteral("open")},
                                        {QStringLiteral("url"),
                                         QStringLiteral("https://example.com/page")}})}),
        chatReply(QStringLiteral("ладно"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});

    // Пауза до запуска Chrome: подтверждение приходит раньше процесса.
    QTRY_VERIFY(f.chat->promptPending());
    QVERIFY(!f.chat->busy());
    const int row = f.promptRow();
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::PromptApprovalRole).toBool(), true);
    // В шапке — действие и адрес: «разрешить browser» без них ничего не
    // говорит о том, что именно разрешают.
    const QString question = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(question.contains(QStringLiteral("browser")), qPrintable(question));
    QVERIFY2(question.contains(QStringLiteral("example.com/page")), qPrintable(question));

    // Отказ: модели уходит решение человека, и браузер не поднимается.
    f.chat->answerPrompt(row, QStringLiteral("Отклонить"));
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);
    const int toolRow = lastToolRow(*f.chat);
    QVERIFY(toolRow >= 0);
    QCOMPARE(f.role(toolRow, ChatController::ToolOkRole).toBool(), true);
    const QString refusal = f.role(toolRow, ChatController::ToolSummaryRole).toString();
    QVERIFY2(refusal.contains(QStringLiteral("отклонён")), qPrintable(refusal));
}

// Таймаут закрывает вызов, а не шаг: ответа нет вовсе, а ход доходит до ответа
// модели. Секунда вместо двадцати — через CHUI_AI_FETCH_TIMEOUT (ChatFixture).
void TestChatController::webFetchTimesOut()
{
    ChatFixture f(QByteArray(), QByteArray(), QByteArrayLiteral("1"));
    FakeReplySpec stuck;
    stuck.hang = true; // finished не придёт вовсе
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_fetch"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/slow")}})}),
        stuck, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой страницу")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), false);
    const QString card = f.role(row, ChatController::TextRole).toString();
    QVERIFY2(card.contains(QStringLiteral("таймаут 1 с")), qPrintable(card));

    // Шаг продолжился: GET ушёл, а после таймаута модель получила вывод вызова.
    QCOMPARE(f.network.urls.size(), 3);
    QCOMPARE(f.network.urls.at(1).toString(), QStringLiteral("https://example.com/slow"));
    QVERIFY(findMessage(f.lastMessages(), QStringLiteral("tool"), QStringLiteral("call_fetch"))
                .value(QStringLiteral("content"))
                .toString()
                .contains(QStringLiteral("таймаут")));
}

// Бюджет сети на ход: вызов сверх него получает отказ, а шаг идёт дальше — у
// модели уже есть первая страница, и замирать шагу незачем.
void TestChatController::webFetchStopsAtTurnBudget()
{
    ChatFixture f(QByteArray(), QByteArray(), QByteArray(), QByteArrayLiteral("1"));
    FakeReplySpec page{QStringLiteral("<p>Первая страница</p>")};
    page.contentType = QStringLiteral("text/html");
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_one"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/one")}}),
                              toolCall(QStringLiteral("call_two"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/two")}})}),
        page, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой две")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    QVector<int> cards;
    for (int row = 0; row < f.chat->rowCount(); ++row) {
        if (f.role(row, ChatController::KindRole).toString() == QLatin1String("tool"))
            cards.append(row);
    }
    QCOMPARE(cards.size(), 2);

    // Первый вызов дошёл до страницы, второй — нет: отказ по бюджету.
    QCOMPARE(f.role(cards.at(0), ChatController::ToolOkRole).toBool(), true);
    QVERIFY2(f.role(cards.at(0), ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("Первая страница")),
             qPrintable(f.role(cards.at(0), ChatController::TextRole).toString()));
    QCOMPARE(f.role(cards.at(1), ChatController::ToolOkRole).toBool(), false);
    const QString refused = f.role(cards.at(1), ChatController::TextRole).toString();
    QVERIFY2(refused.contains(QStringLiteral("бюджет сети на ход исчерпан")), qPrintable(refused));
    QVERIFY2(refused.contains(QStringLiteral("1 вызовов из 1")), qPrintable(refused));

    // Второго GET не было: шаг, первая страница, продолжение шага.
    QCOMPARE(f.network.urls.size(), 3);
    QCOMPARE(f.network.urls.at(1).toString(), QStringLiteral("https://example.com/one"));
}

// Второй бюджет сети — по времени, а не по числу вызовов: вызовов отпущено
// восемь, но один зависший сайт съедает единственную секунду бюджета хода, и
// второй вызов получает отказ, а шаг идёт дальше. Остаток бюджета режет и
// таймаут: вызов закрылся по «таймаут 1 с», а не по двадцати.
void TestChatController::webFetchSpendsTimeBudget()
{
    ChatFixture f(QByteArray(), QByteArray(), QByteArrayLiteral("1"), QByteArrayLiteral("8"),
                  QByteArrayLiteral("1"));
    FakeReplySpec stuck;
    stuck.hang = true; // finished не придёт вовсе: время съест таймаут
    f.network.replies = {
        chatReply(QString(), {toolCall(QStringLiteral("call_one"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/slow")}}),
                              toolCall(QStringLiteral("call_two"), QStringLiteral("web_fetch"),
                                       QJsonObject{{QStringLiteral("url"),
                                                    QStringLiteral("https://example.com/two")}})}),
        stuck, chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("открой две")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    QVector<int> cards;
    for (int row = 0; row < f.chat->rowCount(); ++row) {
        if (f.role(row, ChatController::KindRole).toString() == QLatin1String("tool"))
            cards.append(row);
    }
    QCOMPARE(cards.size(), 2);

    QCOMPARE(f.role(cards.at(0), ChatController::ToolOkRole).toBool(), false);
    QVERIFY2(f.role(cards.at(0), ChatController::TextRole)
                 .toString()
                 .contains(QStringLiteral("таймаут 1 с")),
             qPrintable(f.role(cards.at(0), ChatController::TextRole).toString()));
    QCOMPARE(f.role(cards.at(1), ChatController::ToolOkRole).toBool(), false);
    const QString refused = f.role(cards.at(1), ChatController::TextRole).toString();
    QVERIFY2(refused.contains(QStringLiteral("бюджет времени сети на ход исчерпан")),
             qPrintable(refused));
    QVERIFY2(refused.contains(QStringLiteral("1 с из 1")), qPrintable(refused));

    // Второго GET не было: шаг, зависший адрес, продолжение шага.
    QCOMPARE(f.network.urls.size(), 3);
    QCOMPARE(f.network.urls.at(1).toString(), QStringLiteral("https://example.com/slow"));
}

// Автосжатие: ход ушёл за порог окна — перед следующим шагом старые сообщения
// заменяются сводкой модели. Сводка заказывается тем же /chat/completions,
// поэтому в очереди ответов выглядит как обычный ответ.
void TestChatController::autoCompactsOverBudget()
{
    // Окно маленькое (CHUI_AI_CONTEXT_TOKENS): порог 75% от 4000 токенов
    // наступает уже после одного read_file, и сжатие видно по запросам.
    // Было 3000, но схема инструментов агента сама стоит ≈2.4 тыс. токенов:
    // в таком окне проверка «сжатие вернуло запрос в окно» стала бы
    // проверять цену схемы, а не сжатие.
    ChatFixture f(QByteArray(), QByteArrayLiteral("4000"));

    // 100 строк: read_file без диапазона читает файл целиком только до
    // kReadWholeFileLimit (120 строк), а вывода в ≈6 КБ хватает, чтобы шаг
    // перевалил порог сжатия на таком окне.
    QFile big(f.project.filePath(QStringLiteral("big.txt")));
    QVERIFY(big.open(QIODevice::WriteOnly));
    for (int line = 0; line < 100; ++line)
        big.write(QByteArray(60, 'x') + '\n');
    big.close();

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_read"), QStringLiteral("read_file"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("big.txt")}})}),
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_list"), QStringLiteral("list_dir"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral(".")}})}),
        chatReply(QStringLiteral("Сводка: прочитан big.txt, в проекте один файл")),
        chatReply(QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри проект")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 15000);

    QCOMPARE(f.network.requests.size(), 4);

    // Третий запрос — сводка: своя инструкция, а не шаг агента, и в дампе —
    // именно вывод инструмента.
    const QString compactBody = QString::fromUtf8(f.network.requests.at(2));
    const QJsonObject compact = QJsonDocument::fromJson(f.network.requests.at(2)).object();
    QVERIFY(compact.value(QStringLiteral("messages"))
                .toArray()
                .first()
                .toObject()
                .value(QStringLiteral("content"))
                .toString()
                .contains(QStringLiteral("сжимаешь историю")));
    QVERIFY(compactBody.contains(QStringLiteral("Вывод инструмента")));

    // Финальный запрос: история заменена сводкой, большой вывод выпал,
    // а последняя группа (вызов + ответ) осталась — без неё шаг не продолжить.
    const QJsonArray messages = f.lastMessages();
    bool hasSummary = false;
    int toolResults = 0;
    for (const QJsonValue &value : messages) {
        const QJsonObject message = value.toObject();
        const QString role = message.value(QStringLiteral("role")).toString();
        const QString content = message.value(QStringLiteral("content")).toString();
        if (role == QLatin1String("system") &&
            content.contains(QStringLiteral("Сводка предыдущей работы")))
            hasSummary = true;
        if (role == QLatin1String("tool")) {
            ++toolResults;
            // Это уже list_dir, а не прочитанные 150 строк.
            QVERIFY(content.size() < 1000);
        }
    }
    QVERIFY(hasSummary);
    QCOMPARE(toolResults, 1);
    // Запрос снова влезает в окно. Требовать меньше 75% нельзя: одна схема
    // инструментов в агентском режиме стоит ≈2.4 тыс. токенов (описания с
    // правилами), и на игрушечном окне она сама — львиная доля.
    QVERIFY2(f.chat->contextTokens() < 4000, qPrintable(f.chat->contextText()));
}

// Кнопка «Сжать контекст»: сводка заказывается без ожидания порога, а лента
// остаётся целиком — из запроса уходит, а не с экрана.
void TestChatController::compactNowSummarizesHistory()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("первый ответ")),
                         chatReply(QStringLiteral("второй ответ"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос один")}});
    QTRY_VERIFY(!f.chat->busy());
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос два")}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(f.network.requests.size(), 2);
    QVERIFY(f.chat->canCompact());

    f.network.replies = {chatReply(QStringLiteral("Сводка: обсуждали два вопроса"))};
    f.chat->compactNow();
    QTRY_COMPARE(f.network.requests.size(), 3);
    // Сводка применена и видна строкой в ленте; сама лента не тронута.
    QTRY_COMPARE(f.chat->rowCount(), 5);
    QCOMPARE(f.role(4, ChatController::KindRole).toString(), QStringLiteral("notice"));
    QCOMPARE(f.role(0, ChatController::KindRole).toString(), QStringLiteral("user"));
    QCOMPARE(f.role(0, ChatController::TextRole).toString(), QStringLiteral("вопрос один"));

    // Следующий запрос везёт сводку вместо выпавшей части переписки.
    f.network.replies = {chatReply(QStringLiteral("третий ответ"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("вопрос три")}});
    QTRY_VERIFY(!f.chat->busy());

    bool hasSummary = false;
    bool hasFirstQuestion = false;
    for (const QJsonValue &value : f.lastMessages()) {
        const QString content = value.toObject().value(QStringLiteral("content")).toString();
        if (content.contains(QStringLiteral("Сводка предыдущей работы")))
            hasSummary = true;
        if (content.contains(QStringLiteral("вопрос один")))
            hasFirstQuestion = true;
    }
    QVERIFY(hasSummary);
    QVERIFY(!hasFirstQuestion);
}

// Правила работы с инструментами едут в system, а не повторяются в описаниях
// схемы: именно это сократило её цену (см. TestToolSchema). Проверка здесь —
// потому что собирает запрос ChatController, а не ToolSchema.
void TestChatController::toolRulesTravelInSystem()
{
    ChatFixture f;
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("посмотри проект")}});
    QTRY_VERIFY(!f.chat->busy());

    const QJsonArray messages = f.lastMessages();
    QVERIFY(!messages.isEmpty());
    const QJsonObject system = messages.first().toObject();
    QCOMPARE(system.value(QStringLiteral("role")).toString(), QStringLiteral("system"));
    const QString systemText = system.value(QStringLiteral("content")).toString();
    QVERIFY(systemText.contains(QStringLiteral("Как работать инструментами")));
    // Полный доступ — значит и правила правки на месте.
    QVERIFY(systemText.contains(QStringLiteral("base_sha1")));

    // Схема в запросе есть, а правил в ней нет: только назначение одной строкой.
    const QJsonArray tools = f.lastRequest().value(QStringLiteral("tools")).toArray();
    QVERIFY(!tools.isEmpty());
    for (const QJsonValue &value : tools) {
        const QString description = value.toObject()
                                        .value(QStringLiteral("function"))
                                        .toObject()
                                        .value(QStringLiteral("description"))
                                        .toString();
        QVERIFY2(!description.contains(QStringLiteral("base_sha1")), qPrintable(description));
    }
}

// Уровень размышлений — не отдельный параметр API: он включает думающую
// модель и задаёт бюджет ответа (max_tokens). Поэтому проверяется не только
// нормализация значений, но и то, что выбор уровня действительно переключает
// модель: иначе пилюля композера обещала бы глубину, которой нет.
void TestChatController::effortSelectsReasoningModel()
{
    // Всё неизвестное — auto: пилюля не должна показывать несуществующий уровень.
    QCOMPARE(AiSettings::normalizeEffort(QStringLiteral("HIGH")), QStringLiteral("high"));
    QCOMPARE(AiSettings::normalizeEffort(QStringLiteral("  medium ")), QStringLiteral("medium"));
    QCOMPARE(AiSettings::normalizeEffort(QStringLiteral("max")), QStringLiteral("auto"));
    QCOMPARE(AiSettings::normalizeEffort(QString()), QStringLiteral("auto"));

    // Бюджеты уровней: auto — ничего не навязывать (0 — maxTokens из конфига).
    AiSettings settings;
    settings.effort = QStringLiteral("auto");
    QCOMPARE(settings.effortTokens(), 0);
    settings.effort = QStringLiteral("low");
    QCOMPARE(settings.effortTokens(), 1024);
    settings.effort = QStringLiteral("medium");
    QCOMPARE(settings.effortTokens(), 4096);
    settings.effort = QStringLiteral("high");
    QCOMPARE(settings.effortTokens(), 8192);

    // Режим размышлений кодируется именем модели: flash — быстрая, …-pro — думает.
    QVERIFY(!AiSettings::isReasoningModel(QStringLiteral("deepseek-flash")));
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("deepseek-v4-pro")));
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("o3-reasoner")));
    // o-серия думает без pro в имени — это то самое место, где шторка и пилюля
    // расходились: регулярка шторки знала ^o\d, композер — нет.
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("o1")));
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("o3-mini")));
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("deepseek-r1")));
    QVERIFY(AiSettings::isReasoningModel(QStringLiteral("DeepSeek-V4-Pro")));
    QVERIFY(!AiSettings::isReasoningModel(QString()));
    QVERIFY(!AiSettings::isReasoningModel(QStringLiteral("qwen2.5-coder:32b")));
    QVERIFY(
        AiSettings::supportsReasoning({QStringLiteral("llama3"), QStringLiteral("qwen-reason")}));
    QVERIFY(!AiSettings::supportsReasoning({QStringLiteral("llama3")}));

    ChatFixture f;
    f.chat->setModelName(QStringLiteral("deepseek-flash"));
    QVERIFY(!f.chat->reasoning());
    // Запасной список (пока /models не спросили) знает pro — значит переключать есть на что.
    QVERIFY(f.chat->reasoningAvailable());
    QCOMPARE(f.chat->reasoningModel(), QStringLiteral("deepseek-v4-pro"));
    // QML (шторка и значки композера) спрашивает признак у ChatController,
    // поэтому прокси обязан отвечать тем же, что правило в AiSettings.
    QVERIFY(f.chat->isReasoningModel(QStringLiteral("o3-mini")));
    QVERIFY(!f.chat->isReasoningModel(QStringLiteral("deepseek-flash")));

    // «Высокая» на быстрой модели включает думающую: бюджет без размышлений — обман.
    f.chat->setEffort(QStringLiteral("high"));
    QCOMPARE(f.chat->effort(), QStringLiteral("high"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-v4-pro"));
    QVERIFY(f.chat->reasoning());

    // Бюджет доезжает до запроса: высокий уровень — это max_tokens 8192.
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(f.lastRequest().value(QStringLiteral("max_tokens")).toInt(), 8192);
    // У размышляющей модели temperature не шлётся: API её игнорирует.
    QVERIFY(!f.lastRequest().contains(QStringLiteral("temperature")));

    // «Авто» — «не навязывать»: модель не откатывается, решает человек.
    f.chat->setEffort(QStringLiteral("auto"));
    QCOMPARE(f.chat->effort(), QStringLiteral("auto"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-v4-pro"));

    // Вернули быструю модель руками — уровень гаснет вместе с моделью:
    // бюджет без размышлений обещал бы глубину, которой нет.
    f.chat->setEffort(QStringLiteral("medium"));
    QCOMPARE(f.chat->effort(), QStringLiteral("medium"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-v4-pro"));
    f.chat->setModelName(QStringLiteral("deepseek-flash"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-flash"));
    QCOMPARE(f.chat->effort(), QStringLiteral("auto"));

    // Уровень в терминах сервера: живой DeepSeek объявляет low/high/max и
    // валидирует параметр строго, поэтому шлём только из его же списка.
    const QStringList deepseek{QStringLiteral("low"), QStringLiteral("high"),
                               QStringLiteral("max")};
    QCOMPARE(AiSettings::effortParam(QStringLiteral("low"), deepseek), QStringLiteral("low"));
    QCOMPARE(AiSettings::effortParam(QStringLiteral("high"), deepseek), QStringLiteral("high"));
    // medium в списке нет — из двух равных расстояний берём более глубокий.
    QCOMPARE(AiSettings::effortParam(QStringLiteral("medium"), deepseek), QStringLiteral("high"));
    QCOMPARE(AiSettings::effortParam(QStringLiteral("high"), QStringList{QStringLiteral("max")}),
             QStringLiteral("max"));
    QCOMPARE(AiSettings::effortParam(QStringLiteral("low"), QStringList{QStringLiteral("minimal")}),
             QStringLiteral("minimal"));
    // auto и молчание сервера — параметра нет вовсе.
    QVERIFY(AiSettings::effortParam(QStringLiteral("auto"), deepseek).isEmpty());
    QVERIFY(AiSettings::effortParam(QStringLiteral("high"), QStringList()).isEmpty());
    // Чужое слово в списке сервера не повод слать его как есть.
    QVERIFY(AiSettings::effortParam(QStringLiteral("low"), QStringList{QStringLiteral("banana")})
                .isEmpty());
}

// Глубина размышлений едет параметром reasoning_effort, когда сервер сам объявил
// уровни (живой DeepSeek: effort.supported_levels в /models). До этого уровня
// подменялся одним max_tokens — глубину он не задаёт, только режет цепочку.
void TestChatController::reasoningEffortGoesToRequest()
{
    ChatFixture f;
    const QJsonObject root = QJsonDocument::fromJson(R"({
        "object": "list",
        "data": [
            { "id": "deepseek-flash", "context_window": 1048576,
              "effort": { "supported_levels": ["low", "high", "max"] } },
            { "id": "silent-model" }
        ]
    })")
                                 .object();
    f.network.replies = {QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact))};
    f.chat->testConnection();
    QTRY_COMPARE(f.chat->availableModels().size(), 2);

    // Окно — из ответа сервера, а не из таблицы провайдеров: у deepseek
    // в таблице 128000, живой сервер называет 1048576.
    f.chat->setModelName(QStringLiteral("deepseek-flash"));
    QCOMPARE(f.chat->contextWindow(), 1048576);
    // «Думает» — из объявленных уровней: по имени deepseek-flash «быстрая»,
    // и уровень у неё гас бы в auto.
    QVERIFY(f.chat->reasoning());

    f.chat->setEffort(QStringLiteral("high"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("deepseek-flash"));
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(f.lastRequest().value(QStringLiteral("reasoning_effort")).toString(),
             QStringLiteral("high"));

    // Уровень, которого сервер не объявлял, становится ближайшим.
    f.chat->setEffort(QStringLiteral("medium"));
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё")}});
    QTRY_VERIFY(!f.chat->busy());
    QCOMPARE(f.lastRequest().value(QStringLiteral("reasoning_effort")).toString(),
             QStringLiteral("high"));

    // «Auto» — не навязывать: параметра в теле нет (потолок остаётся).
    f.chat->setEffort(QStringLiteral("auto"));
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё")}});
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(!f.lastRequest().contains(QStringLiteral("reasoning_effort")));

    // Модель без объявленных уровней: параметр не шлём — сервер про глубину
    // молчал, и неизвестное поле ему ни к чему. Уровень у неё гаснет в auto:
    // раз сервер глубину не объявил, обещать нечего.
    f.chat->setModelName(QStringLiteral("silent-model"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("silent-model"));
    QCOMPARE(f.chat->effort(), QStringLiteral("auto"));
    f.network.replies = {chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё")}});
    QTRY_VERIFY(!f.chat->busy());
    QVERIFY(!f.lastRequest().contains(QStringLiteral("reasoning_effort")));
}

// «Снял размышления» ведёт туда, откуда пришёл: прежняя модель живёт в ai.ini
// (prevModel), а не берётся первым не-reasoning id из списка — так с
// qwen2.5-coder:32b человек оказывался на deepseek-flash.
void TestChatController::reasoningRemembersPreviousModel()
{
    QTemporaryDir config;
    const QByteArray savedIni = qgetenv("CHUI_AI_INI");
    qputenv("CHUI_AI_INI", QFile::encodeName(config.filePath(QStringLiteral("ai.ini"))));

    const QStringList known{QStringLiteral("deepseek-flash"), QStringLiteral("qwen2.5-coder:32b"),
                            QStringLiteral("deepseek-v4-pro")};
    AiSettings settings;
    settings.model = QStringLiteral("qwen2.5-coder:32b");
    QVERIFY(settings.setReasoning(true, known));
    QCOMPARE(settings.model, QStringLiteral("deepseek-v4-pro"));
    QCOMPARE(settings.prevModel, QStringLiteral("qwen2.5-coder:32b"));

    // Выключили — вернулись на свою модель, а не на первый не-reasoning id
    // списка (им был бы deepseek-flash).
    QVERIFY(settings.setReasoning(false, known));
    QCOMPARE(settings.model, QStringLiteral("qwen2.5-coder:32b"));

    // prevModel переживает перезапуск: он в ai.ini, а не только в памяти.
    QVERIFY(settings.setReasoning(true, known));
    settings.save();
    AiSettings reloaded = AiSettings::load();
    QCOMPARE(reloaded.prevModel, QStringLiteral("qwen2.5-coder:32b"));
    QVERIFY(reloaded.reasoning());
    QVERIFY(reloaded.setReasoning(false, known));
    QCOMPARE(reloaded.model, QStringLiteral("qwen2.5-coder:32b"));

    // Модели, которой у провайдера больше нет, в кандидаты не берём: иначе
    // получили бы 400 от сервера вместо ответа.
    AiSettings gone;
    gone.model = QStringLiteral("deepseek-v4-pro");
    gone.prevModel = QStringLiteral("qwen2.5-coder:32b");
    QVERIFY(gone.setReasoning(false, {QStringLiteral("deepseek-flash")}));
    QCOMPARE(gone.model, QStringLiteral("deepseek-flash"));

    if (savedIni.isEmpty())
        qunsetenv("CHUI_AI_INI");
    else
        qputenv("CHUI_AI_INI", savedIni);
}

// Признак «думает» — из ответа /models, а не из имени: выбор модели и пилюля
// уровня идут по тому же ответу, что и список моделей.
// Размышления шага — своя строка ленты (kind "thinking"): они приходят раньше
// ответа, встают ступенью лестницы шага (ChatFeedModel группирует их с
// вызовами) и остаются в ленте. Раньше мысли лежали в строке ответа и уходили
// вместе с её пустой заглушкой, если шаг отдал одни вызовы без преамбулы.
void TestChatController::thinkingStaysInTheLadder()
{
    ChatFixture f;
    f.network.replies = {
        chatReplyThinking(QStringLiteral("Сначала спрошу, какой файл править."), QString(),
                          {askUserCall(QStringLiteral("Какой файл править?"),
                                       {QStringLiteral("a.cpp")})}),
        chatReplyThinking(QStringLiteral("Ответ готов."), QStringLiteral("готово"))};

    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY(f.chat->promptPending());
    f.chat->answerPrompt(f.promptRow(), QStringLiteral("a.cpp"));
    QTRY_VERIFY(!f.chat->busy());
    QTRY_VERIFY(f.role(f.chat->rowCount() - 1, ChatController::TextRole)
                    .toString() == QStringLiteral("готово"));

    int thinkingRows = 0;
    for (int row = 0; row < f.chat->rowCount(); ++row) {
        if (f.role(row, ChatController::KindRole).toString() != QLatin1String("thinking"))
            continue;
        ++thinkingRows;
        QVERIFY2(!f.role(row, ChatController::ThinkingRole).toString().isEmpty(),
                 qPrintable(QStringLiteral("пустая строка мыслей: %1").arg(row)));
        // Мысли стоят выше ответа того же шага, а не под ним.
        QVERIFY(row + 1 < f.chat->rowCount());
    }
    QCOMPARE(thinkingRows, 2);
}

void TestChatController::thinkingCapabilityComesFromServer()
{
    ChatFixture f;
    const QJsonObject root = QJsonDocument::fromJson(R"({
        "data": [
            { "id": "qwen3:8b", "capabilities": ["completion", "thinking"] },
            { "id": "llama3:8b", "capabilities": ["completion"] },
            { "id": "vendor-x-pro", "capabilities": ["completion"] }
        ]
    })")
                                 .object();
    f.network.replies = {QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact))};
    f.chat->testConnection();
    QTRY_COMPARE(f.chat->availableModels().size(), 3);

    // Думает без «reason» в имени; «-pro» у чужого провайдера — обычная модель.
    QVERIFY(f.chat->isReasoningModel(QStringLiteral("qwen3:8b")));
    QVERIFY(!f.chat->isReasoningModel(QStringLiteral("vendor-x-pro")));
    // Про эту модель сервер молчал — имя остаётся запасным путём.
    QVERIFY(f.chat->isReasoningModel(QStringLiteral("deepseek-v4-pro")));
    QVERIFY(f.chat->reasoningAvailable());

    // «Низкая» включает именно ту модель, про которую сервер сказал «думает».
    f.chat->setModelName(QStringLiteral("vendor-x-pro"));
    QVERIFY(!f.chat->reasoning());
    f.chat->setEffort(QStringLiteral("low"));
    QCOMPARE(f.chat->modelName(), QStringLiteral("qwen3:8b"));
    QVERIFY(f.chat->reasoning());

    // Снятие уровня ведёт назад, на модель, с которой включали.
    f.chat->setEffort(QStringLiteral("auto"));
    f.chat->setReasoning(false);
    QCOMPARE(f.chat->modelName(), QStringLiteral("vendor-x-pro"));
}

// Бюджет уровня не спорит с окном модели: «Высокая» на модели с окном в 4К
// раньше слала max_tokens=8192 и получала отказ сервера — шаг падал молча.
// Цифры подсказки пилюли считаются той же функцией, что и запрос.
void TestChatController::effortBudgetClampsToWindow()
{
    // «Авто» — не навязывать ничего, окно неизвестно — не урезать, а остаток
    // окна — это и есть потолок ответа.
    QCOMPARE(ContextBudget::fitAnswerTokens(0, 4096, 1000), 0);
    QCOMPARE(ContextBudget::fitAnswerTokens(8192, 0, 0), 8192);
    QCOMPARE(ContextBudget::fitAnswerTokens(1024, 8192, 1000), 1024);
    QCOMPARE(ContextBudget::fitAnswerTokens(8192, 8192, 1000), 7192);
    QCOMPARE(ContextBudget::fitAnswerTokens(8192, 4096, 1000), 3096);
    // Вопрос уже не влезает — минимум, а не отрицательный потолок.
    QCOMPARE(ContextBudget::fitAnswerTokens(8192, 4096, 5000), ContextBudget::kMinAnswer);

    // Большое окно — цифры подсказки те же, что в таблице уровней.
    ChatFixture wide;
    QCOMPARE(wide.chat->effortBudgetText(), QStringLiteral("1024 / 4096 / 8192 ток."));

    // Окно в 4К: те же уровни, но потолок урезан окном — и в подсказке, и в запросе.
    ChatFixture narrow(QByteArray(), QByteArrayLiteral("4096"));
    const QString hint = narrow.chat->effortBudgetText();
    QVERIFY2(!hint.contains(QStringLiteral("8192")), qPrintable(hint));
    QVERIFY2(hint.endsWith(QStringLiteral(" ток.")), qPrintable(hint));

    narrow.chat->setModelName(QStringLiteral("deepseek-flash"));
    narrow.chat->setEffort(QStringLiteral("high"));
    QCOMPARE(narrow.chat->modelName(), QStringLiteral("deepseek-v4-pro"));
    narrow.network.replies = {chatReply(QStringLiteral("готово"))};
    narrow.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY_WITH_TIMEOUT(!narrow.chat->busy(), 15000);

    const int sent = narrow.lastRequest().value(QStringLiteral("max_tokens")).toInt();
    QVERIFY2(sent < 8192, qPrintable(QString::number(sent)));
    QVERIFY2(sent >= ContextBudget::kMinAnswer, qPrintable(QString::number(sent)));
    // Об урезании сказано человеку: молча «Высокая» отвечала бы бюджетом 256.
    QVERIFY2(narrow.chat->settingsNote().contains(QStringLiteral("бюджет ответа урезан")),
             qPrintable(narrow.chat->settingsNote()));
}

// Заметка об урезанном окном бюджете — один раз за ход, но в новом ходу снова:
// иначе после первого же вопроса «Высокая» навсегда теряла бы объяснение
// (флаг m_budgetNoteShown сбрасывается в beginTurn, а не живёт у сессии).
void TestChatController::clampedBudgetNoteRepeatsEachTurn()
{
    ChatFixture narrow(QByteArray(), QByteArrayLiteral("4096"));
    narrow.chat->setModelName(QStringLiteral("deepseek-flash"));
    narrow.chat->setEffort(QStringLiteral("high"));

    narrow.network.replies = {chatReply(QStringLiteral("готово"))};
    narrow.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY_WITH_TIMEOUT(!narrow.chat->busy(), 15000);
    const QString first = narrow.chat->settingsNote();
    QVERIFY2(first.contains(QStringLiteral("бюджет ответа урезан")), qPrintable(first));
    // В заметке — цифры: сколько попросили и сколько осталось.
    QVERIFY2(first.contains(QStringLiteral("вместо 8192 ток.")), qPrintable(first));

    // Второй ход: заметку убираем руками — новый ход обязан сказать снова.
    narrow.chat->setSettingsNote(QString());
    narrow.network.replies = {chatReply(QStringLiteral("и снова готово"))};
    narrow.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("ещё раз")}});
    QTRY_VERIFY_WITH_TIMEOUT(!narrow.chat->busy(), 15000);
    QVERIFY2(narrow.chat->settingsNote().contains(QStringLiteral("бюджет ответа урезан")),
             qPrintable(narrow.chat->settingsNote()));

    // Широкое окно и бюджет в пределах него: заметки нет вовсе.
    ChatFixture wide;
    wide.chat->setModelName(QStringLiteral("deepseek-flash"));
    wide.chat->setEffort(QStringLiteral("high"));
    wide.network.replies = {chatReply(QStringLiteral("готово"))};
    wide.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("привет")}});
    QTRY_VERIFY_WITH_TIMEOUT(!wide.chat->busy(), 15000);
    QVERIFY2(!wide.chat->settingsNote().contains(QStringLiteral("бюджет ответа урезан")),
             qPrintable(wide.chat->settingsNote()));
}

// Сброс уровня не молчит: при загрузке (CHUI_AI_EFFORT=high и быстрая модель)
// и при сохранении настроек с быстрой моделью человек видит причину в
// settingsNote — иначе он ищет настройку, которой уже нет.
void TestChatController::levelResetSpeaksWords()
{
    QTemporaryDir config;
    const QByteArray savedIni = qgetenv("CHUI_AI_INI");
    const QByteArray savedModel = qgetenv("CHUI_AI_MODEL");
    const QByteArray savedEffort = qgetenv("CHUI_AI_EFFORT");
    qputenv("CHUI_AI_INI", QFile::encodeName(config.filePath(QStringLiteral("ai.ini"))));
    qputenv("CHUI_AI_MODEL", QByteArrayLiteral("deepseek-flash"));
    qputenv("CHUI_AI_EFFORT", QByteArrayLiteral("high"));
    {
        ChatController chat;
        QCOMPARE(chat.effort(), QStringLiteral("auto"));
        QVERIFY2(chat.settingsNote().contains(QStringLiteral("уровень размышлений сброшен")),
                 qPrintable(chat.settingsNote()));
    }

    // Тот же сброс при сохранении настроек: шторка выбрала быструю модель —
    // уровень гаснет, и об этом сказано.
    {
        ChatFixture f;
        f.chat->setEffort(QStringLiteral("high"));
        QCOMPARE(f.chat->effort(), QStringLiteral("high"));
        f.chat->applySettings(QStringLiteral("test-key"), QStringLiteral("http://127.0.0.1:9"),
                              QStringLiteral("deepseek-flash"), 0, -1);
        QCOMPARE(f.chat->effort(), QStringLiteral("auto"));
        QVERIFY2(f.chat->settingsNote().contains(QStringLiteral("уровень размышлений сброшен")),
                 qPrintable(f.chat->settingsNote()));
    }

    if (savedIni.isEmpty())
        qunsetenv("CHUI_AI_INI");
    else
        qputenv("CHUI_AI_INI", savedIni);
    if (savedModel.isEmpty())
        qunsetenv("CHUI_AI_MODEL");
    else
        qputenv("CHUI_AI_MODEL", savedModel);
    if (savedEffort.isEmpty())
        qunsetenv("CHUI_AI_EFFORT");
    else
        qputenv("CHUI_AI_EFFORT", savedEffort);
}

// Живой прогон правила «после правки .cpp/.qml — diagnostics, потом
// test_command, и «готово»» (TASKS.md, P2). Проверяется не код, а модель:
// правило едет в system на каждом шаге, а зовёт ли она инструменты сама —
// было неясно. Задача нарочно не упоминает ни диагностику, ни тесты,
// иначе проверялось бы послушание подсказке, а не правило.
void TestChatController::liveEditThenDiagnosticsAndTests()
{
    const QString skip = liveAiSkipReason();
    if (!skip.isEmpty())
        QSKIP(qPrintable(skip));

    const AiSettings settings = liveAiSettings();
    QVERIFY2(!settings.apiKey.isEmpty(), "ключ не найден ни в окружении, ни в ai.ini");

    // Настоящий проект с тестами: корень — первый предок каталога сборки с
    // CMakeLists.txt (бинарь лежит в build/tests, а не в build/). Временного
    // каталога мало: test_command ищет CTest/pytest/npm в корне, и без них шаг
    // правила теряет смысл.
    QString root = QCoreApplication::applicationDirPath();
    while (!root.isEmpty() && !QFile::exists(root + QStringLiteral("/CMakeLists.txt"))) {
        const QString parent = QFileInfo(root).dir().absolutePath();
        if (parent == root)
            break;
        root = parent;
    }
    const QString command = FileTools::testCommand(root);
    QVERIFY2(!command.isEmpty(),
             qPrintable(QStringLiteral("в %1 нет тестов: нужен проект с тестами").arg(root)));

    // Правка — в build/ (он в .gitignore): правило проверяется на настоящем
    // .cpp, а дерево git остаётся чистым, даже если прогон упадёт.
    const QString file = QDir(root).filePath(QStringLiteral("build/live-rule-edit.cpp"));
    {
        QFile write(file);
        QVERIFY(write.open(QIODevice::WriteOnly | QIODevice::Truncate));
        write.write("// Живой прогон правила: правка .cpp открывает диагностику и тесты.\n"
                    "int liveRuleValue()\n"
                    "{\n"
                    "    return 1;\n"
                    "}\n");
    }
    // Мусор за собой убираем при любом исходе — включая падение проверок.
    struct Cleanup
    {
        QString path;
        ~Cleanup() { QFile::remove(path); }
    } cleanup{file};

    // Рекурсия: test_command этого проекта — ctest, а в дочернем процессе
    // CHUI_AI_LIVE снова включил бы этот же слот. Ему там делать нечего.
    qunsetenv("CHUI_AI_LIVE");

    DiagnosticsModel model;
    model.setRootPath(root);
    ChatController chat;
    chat.setDiagnostics(&model);
    chat.setProjectRoot(root);
    chat.setMode(QStringLiteral("agent"));
    chat.setAccess(QStringLiteral("full"));
    chat.applySettings(settings.apiKey, settings.baseUrl, settings.model, settings.maxTokens,
                       settings.temperature);

    chat.sendRequest(QVariantMap{
        {QStringLiteral("text"),
         QStringLiteral("В файле build/live-rule-edit.cpp функция liveRuleValue возвращает "
                        "1 — пусть возвращает 2. Больше в проекте ничего не меняй. "
                        // Правило «после правки .cpp — diagnostics, потом
                        // test_command» уже в system (ToolSchema::rules), но
                        // живая модель один раз закончила ход чтением файла
                        // обратно (2026-12-10) — а проверка тут про конвейер
                        // «правка → диагностика → тесты», а не про её память.
                        "После правки вызови diagnostics и test_command.")}});
    QTRY_VERIFY_WITH_TIMEOUT(chat.busy(), 15000);

    // Ход живой: чтение файла, правка, диагностика и тесты. Дедлайн щедрый,
    // но конечный — зациклившуюся модель прогон ждать не должен.
    constexpr int kDeadlineMs = 300000;
    QElapsedTimer clock;
    clock.start();
    while (chat.busy() && clock.elapsed() < kDeadlineMs) {
        QTest::qWait(200);
        if (chat.promptPending())
            chat.answerPrompt(promptRowOf(chat), QStringLiteral("да, так и делай"));
    }
    if (chat.busy())
        chat.cancel();
    QVERIFY2(!chat.busy(), "ход не уложился в 300 с");

    QStringList tools;
    for (int row = 0; row < chat.rowCount(); ++row) {
        if (chat.data(chat.index(row), ChatController::KindRole).toString() ==
            QLatin1String("tool"))
            tools.append(chat.data(chat.index(row), ChatController::ToolNameRole).toString());
    }
    const QString trace = tools.join(QStringLiteral(" → "));
    qInfo().noquote() << "живой ход:" << trace;

    // Калибровка оценки токенов: за этот же ход контроллер копит est≈ и живой
    // prompt (лог CALIB), а cum — их отношение. Замер 2026-12-10 — два живых
    // хода, десять шагов: cum 98%, разброс пар 94..110%; по десяти файлам
    // проекта (80 тыс. символов) оценка текста разошлась с живой на +1%.
    // Поэтому веса ChatUsage::estimateTokens по этим числам не правились:
    // правка внутри шума сделала бы бюджет хуже, а не лучше. Порог держит
    // попадание оценки в живой счёт, а не подгонку: до сверки обвязки
    // (ContextBudget::kRequestOverhead) отношение было 70–80%.
    const int calib = chat.calibrationPercent();
    qInfo().noquote() << "калибровка оценки:" << calib << "%";
    QVERIFY2(calib >= 85 && calib <= 120,
             qPrintable(QStringLiteral("оценка токенов разошлась с живым prompt: %1%").arg(calib)));

    int written = tools.indexOf(QStringLiteral("edit_file"));
    const int wrote = tools.indexOf(QStringLiteral("write_file"));
    if (written < 0 || (wrote >= 0 && wrote < written))
        written = wrote;
    QVERIFY2(written >= 0, qPrintable(QStringLiteral("правки не было: %1").arg(trace)));

    const int diag = tools.indexOf(QStringLiteral("diagnostics"), written + 1);
    QVERIFY2(diag > written,
             qPrintable(QStringLiteral("diagnostics не позван после правки: %1").arg(trace)));

    const int tests = tools.indexOf(QStringLiteral("test_command"), diag + 1);
    QVERIFY2(tests > diag, qPrintable(QStringLiteral("test_command не позван после "
                                                     "diagnostics: %1")
                                          .arg(trace)));

    // Файл правда поправлен: иначе проверка была бы про ленту, а не про работу.
    QFile edited(file);
    QVERIFY(edited.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(edited.readAll());
    QVERIFY2(text.contains(QStringLiteral("return 2")), qPrintable(text));
}

// Живой pull-сервер на языке из реестра (TASKS.md, P3). До этой записи json
// жил только в тесте клиента (`liveJsonPullDiagnostics`): ветка была снята,
// а шаг агента — только заглушкой. Теперь json в реестре редактора, и сервер
// поднимается тем же путём, что clangd/qmlls, только программа называется
// окружением: во временном проекте node_modules нет (как CHUI_LSP_CPP="clangd").
// Предмет проверки — карточка шага: json push не шлёт вовсе, значит ошибка
// в ней могла появиться только из ответа на textDocument/diagnostic.
void TestChatController::liveDiagnosticsPullFromServer()
{
    const QString skip = liveJsonSkipReason();
    if (!skip.isEmpty())
        QSKIP(qPrintable(skip));

    ChatFixture f;
    // Висячая запятая: ошибка самого json, без схем и настроек.
    const QString a = writeFile(f.project, QStringLiteral("a.json"),
                                QByteArrayLiteral("{\n  \"a\": 1,\n  \"b\": 2,\n}\n"));
    QVERIFY(!a.isEmpty());

    QTemporaryDir lspDir;
    QVERIFY(lspDir.isValid());
    useTempLspSettings(lspDir);
    // Заглушку соседних тестов не тащим: она подменяет программу сервера.
    qunsetenv("CHUI_LSP_STUB");
    qunsetenv("CHUI_LSP_PULL");
    qputenv("CHUI_LSP_JSON", (jsonLiveProgram() + QStringLiteral(" --stdio")).toUtf8());

    DiagnosticsModel model;
    model.setRootPath(f.project.path());
    LspManager manager;
    manager.setProjectRoot(f.project.path());
    // Модель панели в приложении обновляет ApplicationController; в тесте его
    // нет, поэтому сигнал менеджера ведём в модель сами — так же, как в бою.
    QObject::connect(&manager, &LspManager::diagnostics, &model,
                     [&model](const QString &path, const QVariantList &items) {
                         model.setFileDiagnostics(path, items);
                     });
    f.chat->setLsp(&manager);
    f.chat->setDiagnostics(&model);

    // Язык — из реестра: расширение .json получает сервер, а не пустую строку.
    QCOMPARE(manager.languageForPath(a), QStringLiteral("json"));
    QVERIFY(manager.prepareDocument(a));
    QTRY_VERIFY_WITH_TIMEOUT(manager.supportsPullDiagnostics(a), 60000);

    f.network.replies = {
        chatReply(QString(),
                  {toolCall(QStringLiteral("call_pull"), QStringLiteral("diagnostics"),
                            QJsonObject{{QStringLiteral("path"), QStringLiteral("a.json")}})}),
        chatReply(QStringLiteral("готово"))};
    f.chat->sendRequest(QVariantMap{{QStringLiteral("text"), QStringLiteral("что с ошибками?")}});
    QTRY_VERIFY_WITH_TIMEOUT(!f.chat->busy(), 60000);

    const int row = lastToolRow(*f.chat);
    QVERIFY(row >= 0);
    QCOMPARE(f.role(row, ChatController::ToolNameRole).toString(), QStringLiteral("diagnostics"));
    QCOMPARE(f.role(row, ChatController::ToolOkRole).toBool(), true);
    const QString card = f.role(row, ChatController::TextRole).toString();
    qInfo("[INFO] TOOL live=json diagnostics: %s", qPrintable(card));
    // Запятая в третьей строке, с единицы — как видит человек.
    QVERIFY2(card.contains(QStringLiteral("a.json:3: ошибка")), qPrintable(card));
    QVERIFY2(card.contains(QStringLiteral("ошибок 1")), qPrintable(card));

    manager.stopAll();
    f.chat->setLsp(nullptr);
    f.chat->setDiagnostics(nullptr);
    qunsetenv("CHUI_LSP_JSON");
    qunsetenv("CHUI_LSP_INI");
}

// Живой прогон сетевых инструментов моделью (TASKS.md, P2). До ключа сеть
// проверялась только нами: `TestWebTools::livePages` снимал страницы сам, а
// зовёт ли модель `web_fetch` и что она делает с 12 КБ текста и шапкой — не
// видел никто. Задача называет адрес и просит цифры из шапки: без вызова
// инструмента ответить нечем, поэтому «позвала» — факт, а не догадка.
void TestChatController::liveModelFetchesPage()
{
    const QString skip = liveAiSkipReason();
    if (!skip.isEmpty())
        QSKIP(qPrintable(skip));

    const AiSettings settings = liveAiSettings();
    QVERIFY2(!settings.apiKey.isEmpty(), "ключ не найден ни в окружении, ни в ai.ini");

    // Транспорт настоящий: подмена проверена в webFetch* выше, а здесь предмет —
    // живая сеть и живая модель. Каталог проекта нужен не сети, а схеме: без
    // существующего корня toolsEnabled() false, и модель инструментов не видит
    // вовсе (первый прогон так и ответил — по памяти, без вызова). Каталог
    // пустой: файловым инструментам в нём делать нечего.
    QTemporaryDir project;
    QVERIFY(project.isValid());
    ChatController chat;
    chat.setProjectRoot(project.path());
    chat.setMode(QStringLiteral("agent"));
    chat.setAccess(QStringLiteral("full"));
    chat.applySettings(settings.apiKey, settings.baseUrl, settings.model, settings.maxTokens,
                       settings.temperature);

    struct Turn
    {
        qint64 ms = -1; // -1 — не уложились в дедлайн
        QStringList tools;
        QString output; // вывод последнего вызова: он же — сообщение модели
        QString answer; // последний непустой ответ ассистента
        int toolMs = 0;
        bool ok = false;
    };

    // Ход целиком: пока модель шагает, вопрос (если переспросит) закрывает
    // прогон, а не человек. Дедлайн щедрый и конечный: зациклившуюся модель
    // ждать не надо.
    const auto runTurn = [&chat](const QString &text) {
        Turn turn;
        const int first = chat.rowCount();
        QElapsedTimer clock;
        clock.start();
        chat.sendRequest(QVariantMap{{QStringLiteral("text"), text}});
        constexpr int kDeadlineMs = 180000;
        while (chat.busy() && clock.elapsed() < kDeadlineMs) {
            QTest::qWait(100);
            if (chat.promptPending())
                chat.answerPrompt(promptRowOf(chat), QStringLiteral("да, так и делай"));
        }
        if (chat.busy()) {
            chat.cancel();
            return turn;
        }
        turn.ms = clock.elapsed();
        for (int row = first; row < chat.rowCount(); ++row) {
            const QString kind = chat.data(chat.index(row), ChatController::KindRole).toString();
            if (kind == QLatin1String("tool")) {
                turn.tools.append(
                    chat.data(chat.index(row), ChatController::ToolNameRole).toString());
                turn.output = chat.data(chat.index(row), ChatController::TextRole).toString();
                turn.toolMs = chat.data(chat.index(row), ChatController::ToolMsRole).toInt();
                turn.ok = chat.data(chat.index(row), ChatController::ToolOkRole).toBool();
            } else if (kind == QLatin1String("assistant")) {
                const QString answer =
                    chat.data(chat.index(row), ChatController::TextRole).toString();
                if (!answer.trimmed().isEmpty())
                    turn.answer = answer;
            }
        }
        return turn;
    };

    // 1. Маленькая страница: про код ответа и текст можно узнать только вызовом —
    // обе цифры есть в шапке, которую собирает WebTools::formatPage.
    const Turn page = runTurn(QStringLiteral(
        "Через web_fetch открой https://example.com/ и ответь одним сообщением: какой http-код "
        "в шапке ответа и что написано в тексте страницы. Адрес ничем не заменяй."));
    const QString trace = page.tools.isEmpty() ? QStringLiteral("(вызовов не было)")
                                               : page.tools.join(QStringLiteral(" → "));
    qInfo().noquote() << "живой ход 1:" << trace << "·" << page.ms << "мс";
    QVERIFY2(page.ms >= 0, "ход 1 не уложился в 180 с");
    QVERIFY2(page.tools.contains(QStringLiteral("web_fetch")),
             qPrintable(QStringLiteral("модель не позвала web_fetch: %1").arg(trace)));
    QVERIFY2(page.ok, qPrintable(page.output.left(300)));
    // Шапка в карточке — та же строка, что ушла модели (completeCallAsync получает
    // ровно этот output): видно и адрес, и код.
    QVERIFY2(page.output.contains(QStringLiteral("url: https://example.com/")),
             qPrintable(page.output.left(300)));
    QVERIFY2(page.output.contains(QStringLiteral("http: 200")), qPrintable(page.output.left(300)));
    // Текст страницы дошёл, а не одна шапка. Замен-заменителей быть не должно:
    // их даёт неверная кодировка, а не сеть.
    QVERIFY(page.output.size() > 100);
    QVERIFY(!page.output.contains(QChar(0xFFFD)));
    // Модель прочитала шапку: код назван в ответе.
    QVERIFY2(page.answer.contains(QStringLiteral("200")), qPrintable(page.answer));
    qInfo().noquote() << "ответ 1:" << page.answer.left(300);

    // 2. Статья, которая в 12 КБ не влезает: потолок вывода проверяется только на
    // тексте длиннее него. react.dev для этого не годится — 252 КБ вёрстки дают
    // 8149 символов текста (это и записано живьём в livePages), а вот статья
    // Википедии даёт десятки килобайт, и «… ответ обрезан» в выводе — это
    // clipToBytes, а не сеть. Модель о пометке спрашивают прямо: видно, доходит
    // ли до неё факт обрезки вместе с текстом.
    const Turn heavy = runTurn(QStringLiteral(
        "Через web_fetch открой https://ru.wikipedia.org/wiki/Qt и ответь одним сообщением: "
        "сколько примерно символов текста ты получил, было ли в конце пометка об обрезке и о чём "
        "эта страница. Оценивай по полученному тексту, а не по памяти."));
    const QString heavyTrace = heavy.tools.isEmpty() ? QStringLiteral("(вызовов не было)")
                                                     : heavy.tools.join(QStringLiteral(" → "));
    qInfo().noquote() << "живой ход 2:" << heavyTrace << "·" << heavy.ms << "мс";
    QVERIFY2(heavy.ms >= 0, "ход 2 не уложился в 180 с");
    QVERIFY2(heavy.tools.contains(QStringLiteral("web_fetch")),
             qPrintable(QStringLiteral("модель не позвала web_fetch: %1").arg(heavyTrace)));
    QVERIFY2(heavy.ok, qPrintable(heavy.output.left(300)));
    QVERIFY2(heavy.output.contains(QStringLiteral("http: 200")),
             qPrintable(heavy.output.left(300)));
    QVERIFY2(heavy.output.contains(QStringLiteral("url: https://ru.wikipedia.org/wiki/Qt")),
             qPrintable(heavy.output.left(300)));
    // Потолок 12 КБ вместе с шапкой — на этой же странице своим запросом:
    // карточка о размере ушедшего модели молчит (в ней только начало вывода,
    // kToolFeedLines), а formatPage — та же функция, которой контроллер
    // собирает вывод.
    const QString article = QStringLiteral("https://ru.wikipedia.org/wiki/Qt");
    const LivePage wiki = fetchLive(article);
    QVERIFY2(wiki.error.isEmpty(), qPrintable(wiki.error));
    const QString wikiText = WebTools::pageText(wiki.body, wiki.contentType);
    const QString wikiOut = WebTools::formatPage(QUrl(article), wiki.status, wiki.contentType,
                                                 wiki.body.size(), false, wikiText);
    const int split = wikiOut.indexOf(QStringLiteral("\n---\n"));
    QVERIFY(split > 0);
    // Потолок считается в байтах UTF-8 (kFetchTextLimit), а QString::size() —
    // единицы UTF-16: 12 000 символов кириллицы проходили бы как 24 КБ. Поэтому
    // и здесь байты, а не length().
    const int outBytes = int(wikiOut.toUtf8().size());
    const int headBytes = int(wikiOut.left(split).toUtf8().size());
    const int textBytes = outBytes - headBytes - 5; // минус "\n---\n"
    qInfo("[INFO] WEB live=12КБ html=%d текст=%d симв. вывод=%d Б (шапка %d Б, текст %d Б), "
          "лента=%d симв.",
          int(wiki.body.size()), int(wikiText.size()), outBytes, headBytes, textBytes,
          int(heavy.output.size()));
    // Карточка короче вывода: в ленте видно начало, а модели ушёл потолок. Если
    // это перестанет быть так, сравнение поймает.
    QVERIFY2(heavy.output.size() < wikiOut.size(),
             qPrintable(QStringLiteral("в карточке не меньше, чем в выводе: %1 против %2")
                            .arg(heavy.output.size())
                            .arg(wikiOut.size())));
    // Страница правда длиннее потолка — иначе обрезать было бы нечего, и
    // проверка говорила бы о маленькой странице.
    QVERIFY2(wikiOut.contains(QStringLiteral("… ответ обрезан")),
             qPrintable(QStringLiteral("обрезки нет, текст %1 симв.").arg(wikiText.size())));
    QVERIFY2(outBytes <= WebTools::kFetchTextLimit + headBytes + 20,
             qPrintable(QStringLiteral("вывод больше потолка: %1 Б").arg(outBytes)));
    // Шапка не съедает потолок: текста в выводе почти столько, сколько обещано.
    QVERIFY2(textBytes > WebTools::kFetchTextLimit - 300,
             qPrintable(QStringLiteral("текста меньше потолка: %1 Б").arg(textBytes)));

    // Ответ — про эту страницу, а не про сеть вообще: имя из текста названо.
    QVERIFY2(heavy.answer.contains(QStringLiteral("Qt")), qPrintable(heavy.answer));
    // Обрезку модель назвала сама — значит, пометка доехала до неё вместе с
    // текстом, а не осталась в нашем коде.
    const bool noticed = heavy.answer.contains(QStringLiteral("обрезан"));
    qInfo().noquote() << "ответ 2:" << heavy.answer.left(400) << "· обрезку назвал:" << noticed;
    QVERIFY2(noticed, qPrintable(heavy.answer));

    // Бюджет времени сети: цифры, а не ощущение. Вызов живёт в потолке 20 с,
    // ход — в бюджете 45 с на сеть; здесь один вызов на ход, поэтому видно,
    // сколько именно секунд отпущено модели, а сколько съела наша сеть.
    QVERIFY2(page.toolMs < WebTools::kFetchTimeoutMs,
             qPrintable(QStringLiteral("вызов дольше потолка: %1 мс").arg(page.toolMs)));
    QVERIFY2(heavy.toolMs < WebTools::kFetchTimeoutMs,
             qPrintable(QStringLiteral("вызов дольше потолка: %1 мс").arg(heavy.toolMs)));
    qInfo("[INFO] WEB live моделью: пример=%dмс/%lldмс ход, статья=%dмс/%lldмс ход, "
          "шапка=%d Б (потолок вызова %d мс, бюджет хода %d с)",
          page.toolMs, page.ms, heavy.toolMs, heavy.ms, headBytes, WebTools::kFetchTimeoutMs,
          WebTools::kWebSecondsPerTurn);
}


// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestChatController(int argc, char **argv)
{
    TestChatController test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "ChatAgentTests.moc"
