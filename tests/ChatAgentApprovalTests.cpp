// Подтверждения агента: доступ «Спрашивать по одному вызову» (карточка перед
// правкой), правила «в этой сессии» и «всегда», их добавление и снятие, а также
// браузер в этом режиме. Вынесено из ChatAgentTests.cpp вместе с общей
// обвязкой (AgentFixtures.h), чтобы проверки агента делились по темам.

#include "AgentFixtures.h"

class TestChatApproval : public QObject
{
    Q_OBJECT

private slots:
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
};

// Доступ «Спрашивать по одному вызову» (TASKS.md, P2.6): инструменты правки
// объявлены, но каждый такой вызов сначала спрашивает человека. Схема у него
// та же, что при полном доступе, — иначе модель не знала бы, что правка вообще
// возможна, и подтверждать было бы нечего.
void TestChatApproval::confirmModeAsksBeforeWrite()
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
void TestChatApproval::confirmModeSkipsReadOnlyCalls()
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
void TestChatApproval::confirmModeRefusalGoesBackToModel()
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
void TestChatApproval::confirmModeTimeoutDeniesCall()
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
void TestChatApproval::confirmSessionApprovalSkipsNextQuestion()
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
void TestChatApproval::confirmAlwaysApprovalPersistsToDisk()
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
void TestChatApproval::confirmRulesAddAndRemove()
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

void TestChatApproval::browserRefusedWhenAsking()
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

void TestChatApproval::browserWaitsForApproval()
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

namespace test_support {

int runTestChatApproval(int argc, char **argv)
{
    TestChatApproval test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "ChatAgentApprovalTests.moc"
