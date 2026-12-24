// Пачки вызовов и правка вопроса: одновременные read-only вызовы одного шага
// (порядок карточек и ответов), обрыв пачки на записи, откат ленты до строки
// вопроса и «ещё раз» без второй пары в истории. Вынесено из ChatAgentTests.cpp
// вместе с общей обвязкой (AgentFixtures.h), чтобы проверки агента делились по
// темам.

#include "AgentFixtures.h"

class TestChatBatch : public QObject
{
    Q_OBJECT

private slots:
    // Пачка read-only вызовов одного шага: карточки и ответы инструментов — в
    // порядке вызовов, а шаг всё равно один.
    void parallelReadCallsKeepOrder();
    // Пачка берёт только чтение: правка того же шага ждёт ответов чтения.
    void parallelBatchStopsAtWrite();
    // «Вернуть весь ход», когда один файл правили дважды: слои стека снимаются
    // в обратном порядке, поэтому возвращаются обе правки.
    void revertTurnUndoesSameFileTwice();
    // Правка своего вопроса откатывает ленту до его строки и запускает ход
    // заново — без второй пары «вопрос-ответ».
    void editQuestionRewindsTurn();
    // «Ещё раз»: тот же вопрос остаётся одной строкой, ответ перезаписывается.
    void retryQuestionKeepsOneRow();
};

// Пачка read-only вызовов одного шага считается одновременно, но в ленту и в
// рабочий диалог попадает в порядке вызовов: ответы инструментов обязаны идти
// в том же порядке, в каком объявлены tool_calls, иначе сервер отверг бы шаг.
void TestChatBatch::parallelReadCallsKeepOrder()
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
void TestChatBatch::parallelBatchStopsAtWrite()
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
void TestChatBatch::revertTurnUndoesSameFileTwice()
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
void TestChatBatch::editQuestionRewindsTurn()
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
void TestChatBatch::retryQuestionKeepsOneRow()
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

// Запуск проверок этого файла: по функции на класс, чтобы порядок прогонов
// в main остался прежним. Класс объявлен в этом файле, поэтому moc видит его
// целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestChatBatch(int argc, char **argv)
{
    TestChatBatch test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "ChatAgentBatchTests.moc"
