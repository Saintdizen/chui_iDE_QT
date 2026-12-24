// Правки файлов и откаты: форматирование и диагностика после edit_file,
// «вернуть как было» на карточке, стек снимков, точка стопа, ревизия правок
// хода и дифф у самой карточки шага. Вынесено из ChatAgentTests.cpp вместе с
// общей обвязкой (AgentFixtures.h), чтобы проверки агента делились по темам.

#include "AgentFixtures.h"

class TestChatEdits : public QObject
{
    Q_OBJECT

private slots:
    // Точка стопа: «стоп» посреди хода запоминает правки, сделанные до него,
    // и откат возвращает файлы именно к ней.
    void stopMarkRevertsToPointOfStop();
    void editFileFormatsThroughServer();
    // Автопроверка правки: ошибки файла — в том же ответе, а не отдельным
    // шагом `diagnostics`.
    void editReportsNewDiagnostics();
    void editUndoRestoresPreviousText();
    // Стек снимков в ленте: «вернуть как было» на карточке повторяется — две
    // правки одного файла откатываются на шаг глубже по одному нажатию.
    void toolUndoStepsBackTwice();
    // Ревизия правок хода: список файлов, дифф против снимка и «вернуть весь ход».
    void turnWritesListAndRevert();
    // Дифф у самой карточки шага и «оставить как есть».
    void toolDiffOpensAndAccepts();
};

// Точка стопа (TASKS.md, волна 3): «стоп» посреди хода не отменяет уже
// сделанного, но запоминает правки, сделанные до него. Откат возвращает
// файлы именно к этой точке — даже после того, как человек задал новый
// вопрос (у «вернуть весь ход» старые правки к тому моменту уже не видны).
void TestChatEdits::stopMarkRevertsToPointOfStop()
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

// Форматирование после правки: edit_file пишет файл, а выровнять тронутые
// строки агент просит у сервера — сразу, своим запросом rangeFormatting.
// Заглушка вставляет отступ в начало файла, тест проверяет, что правка
// форматирования легла на диск и что вызов завершился как успешный.
void TestChatEdits::editFileFormatsThroughServer()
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
void TestChatEdits::editReportsNewDiagnostics()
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
void TestChatEdits::editUndoRestoresPreviousText()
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
void TestChatEdits::toolUndoStepsBackTwice()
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

// Ревизия правок хода: список того, что тронул ход, дифф «на диске» против
// снимка и откат всего хода. Честная граница проверяется отдельно: снимок один
// на файл, поэтому после отката список пуст.
void TestChatEdits::turnWritesListAndRevert()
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
void TestChatEdits::toolDiffOpensAndAccepts()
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

// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestChatEdits(int argc, char **argv)
{
    TestChatEdits test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "ChatAgentEditTests.moc"
