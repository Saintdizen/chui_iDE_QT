// Драйвер окна: JSON-команды действий и осмотра над настоящим (offscreen)
// окном — тем же путём, каким их посылает клиент tools/drive-client.py.
// Смоук-бинарник здесь не нужен: команды идут в WindowDriver::execute, а один
// заход — через настоящий локальный сокет.
//
// Проверяется то, что иначе видно только человеку за окном: клик и двойной
// клик дошли до MouseArea, ввод текста и Ctrl+A дошли до поля, перетаскивание
// двигает элемент, колесо листает Flickable, expect/dump/find/overlaps/fits
// читают настоящее дерево, set открывает попап, shot отдаёт PNG.

#include "TestCommon.h"
#include "app/UiProbe.h"
#include "app/WindowDriver.h"

#include <QLocalSocket>

namespace {

// Окно с одной из каждой породы элементов: кнопка со счётчиками кликов, поле
// ввода, тянущийся прямоугольник, список для колеса, пара наехавших друг на
// друга прямоугольников, текст шире своей ширины и попап.
const char kSceneQml[] = R"QML(
import QtQuick
import QtQuick.Controls
Item {
    id: root
    width: 500
    height: 400
    property int clicks: 0
    property int doubleClicks: 0
    property int rightClicks: 0
    property int lastRow: 0
    property string lastQuery: ""

    Rectangle {
        objectName: "panel"
        x: 10; y: 10; width: 220; height: 70
        color: "#333333"
        Text {
            objectName: "label"
            anchors.centerIn: parent
            text: "привет, драйвер"
            color: "#ffffff"
        }
    }

    Rectangle {
        objectName: "button"
        x: 10; y: 90; width: 100; height: 30
        color: "#444444"
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onClicked: (mouse) => {
                if (mouse.button === Qt.RightButton)
                    root.rightClicks += 1;
                else
                    root.clicks += 1;
            }
            onDoubleClicked: root.doubleClicks += 1
        }
    }

    Rectangle {
        objectName: "knob"
        x: 10; y: 130; width: 40; height: 30
        color: "#555555"
        MouseArea {
            anchors.fill: parent
            drag.target: parent
        }
    }

    TextInput {
        objectName: "field"
        x: 10; y: 170; width: 280; height: 26
        text: ""
    }

    Flickable {
        objectName: "list"
        x: 300; y: 10; width: 150; height: 150
        contentWidth: width
        contentHeight: 1000
        clip: true
        Rectangle { width: 150; height: 1000; color: "#222222" }
    }

    Rectangle {
        objectName: "overlapA"
        x: 300; y: 180; width: 60; height: 60
        color: "#666666"
    }

    Rectangle {
        objectName: "overlapB"
        x: 320; y: 200; width: 60; height: 60
        color: "#777777"
    }

    Text {
        objectName: "overflow"
        x: 10; y: 220; width: 40
        text: "длинный текст не влезает в ширину"
        // Явно: проверка ждёт «без elide и переноса», а не поведение по умолчанию.
        elide: Text.ElideNone
        wrapMode: Text.NoWrap
    }

    // Наведение: MouseArea с hoverEnabled — entered приходит от движения
    // мыши без кнопок, а не от клика.
    Rectangle {
        objectName: "hoverBox"
        x: 60; y: 225; width: 40; height: 30
        color: "#224466"
        property int enters: 0
        MouseArea {
            objectName: "hoverArea"
            anchors.fill: parent
            hoverEnabled: true
            onEntered: parent.enters += 1
        }
    }

    // Композер чата: поле chatInput и хозяин с submit() — тем же
    // путём команда chat отправляет вопрос, что и человек (см. CHUI_DEBUG_CHAT).
    Rectangle {
        objectName: "composer"
        x: 10; y: 300; width: 220; height: 36
        color: "#2a2a2a"
        property int submitted: 0
        function submit() { submitted += 1 }
        TextInput {
            objectName: "chatInput"
            anchors.fill: parent
            text: ""
        }
    }

    // Два элемента с одним именем: первый спрятан, как старый делегат
    // ListView (reuseItems) рядом с нынешним — драйвер обязан бить в видимый.
    Rectangle { objectName: "dup"; x: 420; y: 300; width: 20; height: 20; visible: false; color: "#111111" }
    Rectangle { objectName: "dup"; x: 450; y: 300; width: 20; height: 20; color: "#888888" }

    // Подписи строк — то же, что заголовки в списке: одно имя, разные тексты.
    // expect с index спрашивает про конкретную строку, а не про первую в обходе.
    Repeater {
        model: ["первая", "вторая", "третья"]
        delegate: Text {
            objectName: "rowLabel"
            required property string modelData
            required property int index
            x: 560; y: 340 + index * 18; width: 80
            text: modelData
        }
    }

    // Строки списка: одно имя на всех, различает их только место на экране —
    // ровно так выглядят делегаты ListView. Клик с index выбирает нужную.
    Repeater {
        model: 3
        delegate: Rectangle {
            objectName: "row"
            required property int index
            x: 300; y: 340 + index * 18; width: 120; height: 16
            color: "#3a3a3a"
            MouseArea {
                anchors.fill: parent
                onClicked: root.lastRow = parent.index + 1
            }
        }
    }

    Popup {
        id: sheet
        objectName: "sheet"
        x: 150; y: 250
        width: 120; height: 60
        modal: false
        contentItem: Rectangle {
            objectName: "sheetBody"
            width: 120; height: 60
            color: "#222222"
        }
    }

    // Хуки корня — тот же вид, что у Main.qml: без аргументов и с одним.
    function openSheet() {
        sheet.open()
    }

    function openSheetWith(query) {
        root.lastQuery = String(query)
        sheet.open()
    }
}
)QML";

struct DriverWindow
{
    QQmlEngine engine;
    // Окно раньше корня — чтобы корень удалился до окна: корень теперь
    // QObject-ребёнок окна, и иначе окно удалило бы его первым.
    std::unique_ptr<QQuickWindow> window;
    std::unique_ptr<QObject> root;
    std::unique_ptr<WindowDriver> driver;

    bool open()
    {
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral(kSceneQml), QUrl());
        root.reset(component.create());
        if (!root) {
            qWarning("DriverTests: %s", qUtf8Printable(component.errorString()));
            return false;
        }
        auto *item = qobject_cast<QQuickItem *>(root.get());
        if (!item)
            return false;
        window = std::make_unique<QQuickWindow>();
        window->resize(500, 400);
        // QObject-родитель — окно, как у корня Main.qml (там корень сам окно):
        // так попап и именованные объекты видны window->findChild, а не только
        // обходом дерева элементов.
        root->setParent(window.get());
        item->setParentItem(window->contentItem());
        window->show();
        QTest::qWait(60);
        driver = std::make_unique<WindowDriver>(window.get());
        return true;
    }

    QJsonObject run(const QJsonObject &request) { return driver->execute(request); }

    QQuickItem *item(const char *name) const
    {
        return UiProbe::itemByName(window.get(), QString::fromLatin1(name));
    }

    int intProp(const char *name) const { return root->property(name).toInt(); }
};

QJsonObject clickRequest(const char *cmd, const char *name)
{
    return QJsonObject{{QStringLiteral("cmd"), QString::fromLatin1(cmd)},
                       {QStringLiteral("name"), QString::fromLatin1(name)}};
}

} // namespace

// Модель чата для драйвера — заглушка с теми же Q_INVOKABLE-входами, что у
// ChatController: проверяется, что команды seed/chat доносят параметры и
// подменяют ответ модели, а не только что JSON разобран.
class StubChat : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool configured READ configured WRITE setConfigured)
    Q_PROPERTY(QString access READ access WRITE setAccess)
    Q_PROPERTY(QString mode READ mode WRITE setMode)

public:
    QString feedMode;
    QString threadId;
    QString threadTitle;
    int threadRows = 0;
    QString ruleScope;
    QString ruleTool;
    QString ruleKind;
    QString ruleValue;
    QString messageKind;
    QString messageText;
    QString toolName;
    QString toolOutput;
    int toolMs = -1;
    bool toolOk = false;
    QStringList scripted;
    bool scriptedCalled = false;
    QString appliedKey;
    QString profileName;
    QString sentText;

    bool configured() const { return m_configured; }
    void setConfigured(bool on) { m_configured = on; }
    QString access() const { return m_access; }
    void setAccess(const QString &value) { m_access = value; }
    QString mode() const { return m_mode; }
    void setMode(const QString &value) { m_mode = value; }

    Q_INVOKABLE void debugSeedFeed(const QString &mode) { feedMode = mode; }
    Q_INVOKABLE bool debugSeedThread(const QString &id, const QJsonObject &meta,
                                     const QJsonArray &feed)
    {
        threadId = id;
        threadTitle = meta.value(QStringLiteral("title")).toString();
        threadRows = feed.size();
        return true;
    }
    Q_INVOKABLE QString addApprovalRule(const QString &scope, const QString &tool,
                                        const QString &kind, const QString &value)
    {
        ruleScope = scope;
        ruleTool = tool;
        ruleKind = kind;
        ruleValue = value;
        return QString();
    }
    Q_INVOKABLE int debugAppend(const QString &kind, const QString &text)
    {
        messageKind = kind;
        messageText = text;
        return 7;
    }
    Q_INVOKABLE int debugToolResult(const QString &name, const QString &output, int elapsedMs,
                                    bool ok)
    {
        toolName = name;
        toolOutput = output;
        toolMs = elapsedMs;
        toolOk = ok;
        return 8;
    }
    Q_INVOKABLE void debugScriptReplies(const QStringList &bodies)
    {
        scriptedCalled = true;
        scripted = bodies;
    }
    Q_INVOKABLE void applySettings(const QString &apiKey, const QString &baseUrl,
                                   const QString &model, int maxTokens, double temperature)
    {
        Q_UNUSED(baseUrl);
        Q_UNUSED(model);
        Q_UNUSED(maxTokens);
        Q_UNUSED(temperature);
        appliedKey = apiKey;
        m_configured = true;
    }
    Q_INVOKABLE void saveProfile(const QString &name) { profileName = name; }
    Q_INVOKABLE void send(const QString &text, const QString &contextName,
                          const QString &contextText)
    {
        Q_UNUSED(contextName);
        Q_UNUSED(contextText);
        sentText = text;
    }

private:
    bool m_configured = true;
    QString m_access = QStringLiteral("full");
    QString m_mode = QStringLiteral("agent");
};

class TestWindowDriver : public QObject
{
    Q_OBJECT

private slots:
    void clicksAndWheelGoToItems();
    void keysAndTypingReachTheField();
    void dragMovesTheKnob();
    void dumpExpectFindOverlapsAndFits();
    void setOpensPopupAndWaitForSeesIt();
    void hoverReachesMouseArea();
    void shotWritesPng();
    void inspectSkipsInputFieldsThatScrollText();
    void socketRoundTripAndQuit();
    void openInvokesRootHooks();
    void seedAndChatReachTheChatObject();
    void seedAndFakeChatWithRealController();
};

void TestWindowDriver::clicksAndWheelGoToItems()
{
    DriverWindow w;
    QVERIFY(w.open());

    // Клик по objectName бьёт в центр элемента: MouseArea под ним получает
    // событие так же, как от настоящей мыши.
    QJsonObject reply = w.run(clickRequest("click", "button"));
    QVERIFY2(reply.value("ok").toBool(), qPrintable(QString(reply.value("error").toString())));
    QCOMPARE(w.intProp("clicks"), 1);
    QCOMPARE(reply.value("value").toObject().value("x").toInt(), 60);
    QCOMPARE(reply.value("value").toObject().value("y").toInt(), 105);

    // Координатами — без имени: тот же центр кнопки.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("click")},
                              {QStringLiteral("x"), 60},
                              {QStringLiteral("y"), 105}});
    QVERIFY(reply.value("ok").toBool());
    QCOMPARE(w.intProp("clicks"), 2);

    // Правый клик приходит другой кнопкой, двойной — своим сигналом.
    QVERIFY(w.run(clickRequest("rightclick", "button")).value("ok").toBool());
    QCOMPARE(w.intProp("rightClicks"), 1);
    QVERIFY(w.run(clickRequest("doubleclick", "button")).value("ok").toBool());
    QCOMPARE(w.intProp("doubleClicks"), 1);

    // Клик по имени, которого нет, и по невидимому — ошибка словами, а не
    // молчаливый клик в пустоту.
    reply = w.run(clickRequest("click", "нет-такого"));
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("не найден")));
    reply = w.run(clickRequest("click", "sheet"));
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("не виден")));

    // Три строки списка зовутся одним именем: index выбирает нужную — ту, что
    // на экране третья, а не первую попавшуюся в обходе дерева.
    const auto rowClick = [](int index) {
        return QJsonObject{{QStringLiteral("cmd"), QStringLiteral("click")},
                           {QStringLiteral("name"), QStringLiteral("row")},
                           {QStringLiteral("index"), index}};
    };
    reply = w.run(rowClick(2));
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(w.intProp("lastRow"), 3);
    QVERIFY(w.run(rowClick(0)).value("ok").toBool());
    QCOMPARE(w.intProp("lastRow"), 1);
    // Строки, которой нет, — ошибка словами, а не клик в первую.
    reply = w.run(rowClick(5));
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("строки 5 нет")));

    // Колесо над списком листает Flickable.
    QCOMPARE(w.item("list")->property("contentY").toReal(), 0.0);
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("wheel")},
                              {QStringLiteral("name"), QStringLiteral("list")},
                              {QStringLiteral("dy"), -120},
                              {QStringLiteral("steps"), 2}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QTest::qWait(50);
    QVERIFY2(w.item("list")->property("contentY").toReal() > 0.0,
             qPrintable(QString::number(w.item("list")->property("contentY").toReal())));
}

void TestWindowDriver::keysAndTypingReachTheField()
{
    DriverWindow w;
    QVERIFY(w.open());
    QQuickItem *field = w.item("field");
    QVERIFY(field);

    // Клик по полю даёт фокус, type набирает строку — в том числе кириллицу:
    // раскладки у драйвера нет, символ идёт текстом клавиатурного события.
    QVERIFY(w.run(clickRequest("click", "field")).value("ok").toBool());
    QJsonObject reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("type")},
                                          {QStringLiteral("text"), QStringLiteral("привет, мир")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(field->property("text").toString(), QStringLiteral("привет, мир"));

    // Клавиши: Ctrl+A выделяет всё, следующая буква заменяет выделение.
    QVERIFY(w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("key")},
                              {QStringLiteral("key"), QStringLiteral("Ctrl+A")}})
                .value("ok")
                .toBool());
    QVERIFY(w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("type")},
                              {QStringLiteral("text"), QStringLiteral("x")}})
                .value("ok")
                .toBool());
    QCOMPARE(field->property("text").toString(), QStringLiteral("x"));

    // Enter — тоже клавиша, а не текст.
    QVERIFY(w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("key")},
                              {QStringLiteral("key"), QStringLiteral("End")}})
                .value("ok")
                .toBool());
    QVERIFY(w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("type")},
                              {QStringLiteral("text"), QStringLiteral("y")}})
                .value("ok")
                .toBool());
    QCOMPARE(field->property("text").toString(), QStringLiteral("xy"));

    // Неизвестная клавиша — ошибка, а не пустое нажатие.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("key")},
                              {QStringLiteral("key"), QStringLiteral("Клав-Клав")}});
    QVERIFY(!reply.value("ok").toBool());
}

void TestWindowDriver::dragMovesTheKnob()
{
    DriverWindow w;
    QVERIFY(w.open());
    QQuickItem *knob = w.item("knob");
    QVERIFY(knob);
    const qreal startX = knob->x();
    const qreal startY = knob->y();

    // press → move×N → release: середина кружка в (30, 145), цель — (130, 195).
    const QJsonObject reply = w.run(QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("drag")},
        {QStringLiteral("from"), QJsonObject{{QStringLiteral("name"), QStringLiteral("knob")}}},
        {QStringLiteral("to"), QJsonArray{130, 195}},
        {QStringLiteral("steps"), 8}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QTest::qWait(60);
    // Порог начала перетаскивания (startDragDistance) съедает первый шаг: до
    // него MouseArea мышь видит, а цель не двигает, — сдвиг чуть меньше пути.
    const qreal movedX = knob->x() - startX;
    const qreal movedY = knob->y() - startY;
    QVERIFY2(movedX > 70.0 && movedX <= 100.0,
             qPrintable(QStringLiteral("x сдвинулся на %1").arg(movedX)));
    QVERIFY2(movedY > 30.0 && movedY <= 50.0,
             qPrintable(QStringLiteral("y сдвинулся на %1").arg(movedY)));

    // Бросок в несуществующий элемент — ошибка с именем стороны.
    const QJsonObject bad = w.run(QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("drag")},
        {QStringLiteral("from"), QJsonObject{{QStringLiteral("name"), QStringLiteral("нет")}}},
        {QStringLiteral("to"), QJsonArray{1, 1}}});
    QVERIFY(!bad.value("ok").toBool());
    QVERIFY(bad.value("error").toString().startsWith(QStringLiteral("from:")));
}

void TestWindowDriver::dumpExpectFindOverlapsAndFits()
{
    DriverWindow w;
    QVERIFY(w.open());

    // dump: именованные элементы дерева плюс попап (его имя стоит на
    // QQuickPopup вне дерева элементов). Прямоугольники — координаты сцены.
    const QJsonObject dump = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("dump")}});
    QVERIFY(dump.value("ok").toBool());
    const QJsonArray items = dump.value("value").toArray();
    QJsonObject button;
    QJsonObject sheet;
    for (const QJsonValue &value : items) {
        const QJsonObject info = value.toObject();
        if (info.value("name").toString() == QLatin1String("button"))
            button = info;
        if (info.value("name").toString() == QLatin1String("sheet"))
            sheet = info;
    }
    QVERIFY2(!button.isEmpty(), "в dump нет кнопки");
    QCOMPARE(button.value("x").toInt(), 10);
    QCOMPARE(button.value("y").toInt(), 90);
    QCOMPARE(button.value("w").toInt(), 100);
    QCOMPARE(button.value("h").toInt(), 30);
    QCOMPARE(button.value("z").toInt(), 0);
    QVERIFY(button.value("visible").toBool());
    QVERIFY(button.value("type").toString().contains(QStringLiteral("Rectangle")));
    QVERIFY2(!sheet.isEmpty(), "в dump нет попапа");
    QVERIFY(!sheet.value("visible").toBool());

    // expect: текст равенством и подстрокой, видимость, ошибка — словами с
    // фактическим значением.
    QJsonObject reply =
        w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                          {QStringLiteral("name"), QStringLiteral("label")},
                          {QStringLiteral("prop"), QStringLiteral("text")},
                          {QStringLiteral("value"), QStringLiteral("привет, драйвер")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(reply.value("value").toObject().value("actual").toString(),
             QStringLiteral("привет, драйвер"));
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                              {QStringLiteral("name"), QStringLiteral("label")},
                              {QStringLiteral("prop"), QStringLiteral("text")},
                              {QStringLiteral("value"), QStringLiteral("драйвер")},
                              {QStringLiteral("contains"), true}});
    QVERIFY(reply.value("ok").toBool());
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                              {QStringLiteral("name"), QStringLiteral("button")},
                              {QStringLiteral("visible"), true}});
    QVERIFY(reply.value("ok").toBool());
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                              {QStringLiteral("name"), QStringLiteral("label")},
                              {QStringLiteral("prop"), QStringLiteral("text")},
                              {QStringLiteral("value"), QStringLiteral("пока")}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY2(reply.value("error").toString().contains(QStringLiteral("привет, драйвер")),
             qPrintable(reply.value("error").toString()));

    // min/max у числового свойства: размер словами («поле не сжалось»,
    // «кнопка не выше строки») — точное число зависело бы от шрифта.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                              {QStringLiteral("name"), QStringLiteral("button")},
                              {QStringLiteral("prop"), QStringLiteral("width")},
                              {QStringLiteral("min"), 100}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(reply.value("value").toObject().value("actual").toString(), QStringLiteral("100"));
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                              {QStringLiteral("name"), QStringLiteral("button")},
                              {QStringLiteral("prop"), QStringLiteral("width")},
                              {QStringLiteral("min"), 101}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY2(reply.value("error").toString().contains(QStringLiteral("не меньше 101")),
             qPrintable(reply.value("error").toString()));
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                              {QStringLiteral("name"), QStringLiteral("button")},
                              {QStringLiteral("prop"), QStringLiteral("height")},
                              {QStringLiteral("min"), 20},
                              {QStringLiteral("max"), 40}});
    QVERIFY(reply.value("ok").toBool());
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                              {QStringLiteral("name"), QStringLiteral("button")},
                              {QStringLiteral("prop"), QStringLiteral("height")},
                              {QStringLiteral("max"), 29}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY2(reply.value("error").toString().contains(QStringLiteral("не больше 29")),
             qPrintable(reply.value("error").toString()));

    // index у expect: у строк списка имя одно, и спрашивают про конкретную —
    // ту, что человек видит N-й сверху (а не первую в обходе дерева).
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                              {QStringLiteral("name"), QStringLiteral("rowLabel")},
                              {QStringLiteral("index"), 1},
                              {QStringLiteral("prop"), QStringLiteral("text")},
                              {QStringLiteral("value"), QStringLiteral("вторая")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                              {QStringLiteral("name"), QStringLiteral("rowLabel")},
                              {QStringLiteral("index"), 2},
                              {QStringLiteral("prop"), QStringLiteral("text")},
                              {QStringLiteral("value"), QStringLiteral("вторая")}});
    QVERIFY(!reply.value("ok").toBool());
    // Строки, которой нет, — отказ словами, а не молчаливая сверка с первой.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                              {QStringLiteral("name"), QStringLiteral("rowLabel")},
                              {QStringLiteral("index"), 7},
                              {QStringLiteral("prop"), QStringLiteral("text")},
                              {QStringLiteral("value"), QStringLiteral("первая")}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY2(reply.value("error").toString().contains(QStringLiteral("строки 7 нет")),
             qPrintable(reply.value("error").toString()));

    // find: подстрока текста, регистр не важен.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("find")},
                              {QStringLiteral("text"), QStringLiteral("ДРАЙВЕР")}});
    QVERIFY(reply.value("ok").toBool());
    const QJsonArray found = reply.value("value").toArray();
    QVERIFY(!found.isEmpty());
    QCOMPARE(found.at(0).toObject().value("name").toString(), QStringLiteral("label"));
    QVERIFY(w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("find")},
                              {QStringLiteral("text"), QStringLiteral("нет-такого-слова")}})
                .value("value")
                .toArray()
                .isEmpty());
    // min — «нашлось не меньше»: в сценарии так утверждается «заголовок на
    // экране», а не просто «поиск отработал».
    QVERIFY(w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("find")},
                              {QStringLiteral("text"), QStringLiteral("драйвер")},
                              {QStringLiteral("min"), 1}})
                .value("ok")
                .toBool());
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("find")},
                              {QStringLiteral("text"), QStringLiteral("нет-такого-слова")},
                              {QStringLiteral("min"), 1}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("нашлось 0")));

    // max у find — «этой надписи в сцене нет»: та же самая, но с допуском 0
    // даёт ошибку, а ненайденная — зелёная.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("find")},
                              {QStringLiteral("text"), QStringLiteral("нет-такого-слова")},
                              {QStringLiteral("max"), 0}});
    QVERIFY(reply.value("ok").toBool());
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("find")},
                              {QStringLiteral("text"), QStringLiteral("привет, драйвер")},
                              {QStringLiteral("max"), 0}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY2(reply.value("error").toString().contains(QStringLiteral("допустимо 0")),
             qPrintable(reply.value("error").toString()));

    // overlaps: пара нарочно наехавших прямоугольников находится, соседние —
    // нет; предок и потомок (panel и label) наездом не считаются.
    reply = w.run(QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("overlaps")},
        {QStringLiteral("names"), QJsonArray{QStringLiteral("overlapA"), QStringLiteral("overlapB"),
                                             QStringLiteral("panel"), QStringLiteral("label")}}});
    QVERIFY(reply.value("ok").toBool());
    const QJsonArray overlaps = reply.value("value").toArray();
    QCOMPARE(overlaps.size(), 1);
    const QJsonObject pair = overlaps.at(0).toObject();
    QCOMPARE(pair.value("a").toString(), QStringLiteral("overlapA"));
    QCOMPARE(pair.value("b").toString(), QStringLiteral("overlapB"));
    QCOMPARE(pair.value("w").toInt(), 40);
    QCOMPARE(pair.value("h").toInt(), 40);

    // fits: текст шире своей ширины с пометкой, сколько нужно и сколько есть;
    // подпись, которая влезает, в список не попадает.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("fits")},
                              {QStringLiteral("names"),
                               QJsonArray{QStringLiteral("overflow"), QStringLiteral("label")}}});
    QVERIFY(reply.value("ok").toBool());
    const QJsonArray overflowed = reply.value("value").toArray();
    QCOMPARE(overflowed.size(), 1);
    QCOMPARE(overflowed.at(0).toObject().value("name").toString(), QStringLiteral("overflow"));
    QVERIFY(overflowed.at(0).toObject().value("need").toDouble() > 40.0);
    QCOMPARE(overflowed.at(0).toObject().value("have").toDouble(), 40.0);
    QVERIFY(!overflowed.at(0).toObject().value("elided").toBool());
    QVERIFY(!overflowed.at(0).toObject().value("wrapped").toBool());

    // max: с ним шаг сам говорит «наезда нет» / «текст влез» и падает на
    // дефекте — сценарий не оставляет вывод человеку. Допуск 1 — то же, что
    // нашлось, значит шаг зелёный.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("overlaps")},
                              {QStringLiteral("names"),
                               QJsonArray{QStringLiteral("overlapA"), QStringLiteral("overlapB")}},
                              {QStringLiteral("max"), 0}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("пересечений 1")));
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("overlapA × overlapB")));
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("overlaps")},
                              {QStringLiteral("names"),
                               QJsonArray{QStringLiteral("overlapA"), QStringLiteral("overlapB")}},
                              {QStringLiteral("max"), 1}});
    QVERIFY(reply.value("ok").toBool());
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("fits")},
                              {QStringLiteral("names"), QJsonArray{QStringLiteral("overflow")}},
                              {QStringLiteral("max"), 0}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("не влезло 1")));
    // Влезающая подпись при max:0 — зелёная: в список она не попадает вовсе.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("fits")},
                              {QStringLiteral("names"), QJsonArray{QStringLiteral("label")}},
                              {QStringLiteral("max"), 0}});
    QVERIFY(reply.value("ok").toBool());
}

void TestWindowDriver::setOpensPopupAndWaitForSeesIt()
{
    DriverWindow w;
    QVERIFY(w.open());

    // set пишет свойство по имени: попап открывается, как от клика по кнопке.
    QJsonObject reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("set")},
                                          {QStringLiteral("name"), QStringLiteral("sheet")},
                                          {QStringLiteral("prop"), QStringLiteral("visible")},
                                          {QStringLiteral("value"), true}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QVERIFY(reply.value("value").toObject().value("actual").toBool());

    // waitFor: свойство видимости у попапа (его видимая часть — contentItem).
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("waitFor")},
                              {QStringLiteral("name"), QStringLiteral("sheet")},
                              {QStringLiteral("prop"), QStringLiteral("visible")},
                              {QStringLiteral("value"), true},
                              {QStringLiteral("timeout"), 1000}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    // Внутренний элемент попапа теперь виден и находится по имени.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                              {QStringLiteral("name"), QStringLiteral("sheetBody")},
                              {QStringLiteral("visible"), true}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));

    // Свойство, которого нет, и не дождались — ошибки, а не тишина.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("set")},
                              {QStringLiteral("name"), QStringLiteral("sheet")},
                              {QStringLiteral("prop"), QStringLiteral("нет-такого")},
                              {QStringLiteral("value"), 1}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("нет свойства")));
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("waitFor")},
                              {QStringLiteral("name"), QStringLiteral("sheet")},
                              {QStringLiteral("prop"), QStringLiteral("visible")},
                              {QStringLiteral("value"), false},
                              {QStringLiteral("timeout"), 150}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("не дождались")));

    // Закрыть попап тем же set — видимость возвращается.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("set")},
                              {QStringLiteral("name"), QStringLiteral("sheet")},
                              {QStringLiteral("prop"), QStringLiteral("visible")},
                              {QStringLiteral("value"), false}});
    QVERIFY(reply.value("ok").toBool());
    QTest::qWait(80);
    QVERIFY(!w.item("sheetBody") || !w.item("sheetBody")->isVisible());
}

void TestWindowDriver::shotWritesPng()
{
    DriverWindow w;
    QVERIFY(w.open());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("shot.png"));
    const QJsonObject reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("shot")},
                                                {QStringLiteral("path"), path}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QVERIFY(QFileInfo::exists(path));
    const QImage image(path);
    QVERIFY(!image.isNull());
    QCOMPARE(image.width(), 500);
    QCOMPARE(image.height(), 400);

    // inspect — тот же UiProbe, что у смоука: ответ — число дефектов, а не
    // только строки в логе.
    const QJsonObject inspected =
        w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("inspect")},
                          {QStringLiteral("names"), QJsonArray{QStringLiteral("label")}}});
    QVERIFY(inspected.value("ok").toBool());
    QCOMPARE(inspected.value("value").toObject().value("defects").toInt(), 0);

    // shot без пути — ошибка.
    QVERIFY(
        !w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("shot")}}).value("ok").toBool());

    // shot по name — кадр одного элемента: Canvas-текст из дерева не читается,
    // а OCR'у нужен он один, без соседей. panel — 220×70 в точке 10,10.
    const QString cropPath = dir.filePath(QStringLiteral("crop.png"));
    const QJsonObject cropped =
        w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("shot")},
                          {QStringLiteral("path"), cropPath},
                          {QStringLiteral("name"), QStringLiteral("panel")}});
    QVERIFY2(cropped.value("ok").toBool(), qPrintable(cropped.value("error").toString()));
    const QJsonObject cropValue = cropped.value("value").toObject();
    QCOMPARE(cropValue.value("width").toInt(), 220);
    QCOMPARE(cropValue.value("height").toInt(), 70);
    QCOMPARE(cropValue.value("x").toInt(), 10);
    QCOMPARE(cropValue.value("y").toInt(), 10);
    const QImage croppedImage(cropPath);
    QCOMPARE(croppedImage.width(), 220);
    QCOMPARE(croppedImage.height(), 70);
    // Тот же угол, что у всего кадра: кроп не сдвинут и не пересчитан.
    QCOMPARE(croppedImage.pixelColor(5, 5), image.pixelColor(15, 15));

    // pad — запас вокруг элемента (подсказка вылезает за его рамку).
    const QJsonObject padded =
        w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("shot")},
                          {QStringLiteral("path"), dir.filePath(QStringLiteral("pad.png"))},
                          {QStringLiteral("name"), QStringLiteral("panel")},
                          {QStringLiteral("pad"), 4}});
    QVERIFY2(padded.value("ok").toBool(), qPrintable(padded.value("error").toString()));
    QCOMPARE(padded.value("value").toObject().value("width").toInt(), 228);

    // Имя не из сцены и невидимый элемент — ошибки словами, а не пустой PNG.
    const QJsonObject unknown =
        w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("shot")},
                          {QStringLiteral("path"), dir.filePath(QStringLiteral("no.png"))},
                          {QStringLiteral("name"), QStringLiteral("нет-такого")}});
    QVERIFY(!unknown.value("ok").toBool());
    QVERIFY(unknown.value("error").toString().contains(QStringLiteral("не найден")));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("no.png"))));
    const QJsonObject hidden =
        w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("shot")},
                          {QStringLiteral("path"), dir.filePath(QStringLiteral("hidden.png"))},
                          {QStringLiteral("name"), QStringLiteral("sheetBody")}});
    QVERIFY(!hidden.value("ok").toBool());
    QVERIFY(hidden.value("error").toString().contains(QStringLiteral("не виден")));
}

// Длинный текст в поле ввода — не дефект вёрстки: поле прокручивает его
// по горизонтали само (курсор, выделение). Иначе любая длинная ссылка или
// JSON в initializationOptions считались бы дефектом inspect'а, и проверка
// «вёрстка чистая» на странице настроек становилась бы бессмысленной.
void TestWindowDriver::inspectSkipsInputFieldsThatScrollText()
{
    DriverWindow w;
    QVERIFY(w.open());
    const QJsonObject typed = w.run(QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("type")},
        {QStringLiteral("text"),
         QStringLiteral("{\"preferences\":{\"includeInlayParameterNameHints\":\"all\"}}")}});
    // Поле «field» в тестовом окне шириной 280 px, а этот JSON вчетверо шире.
    QVERIFY2(typed.value("ok").toBool(), qPrintable(typed.value("error").toString()));
    const QJsonObject reply =
        w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("inspect")},
                          {QStringLiteral("names"), QJsonArray{QStringLiteral("field")}},
                          {QStringLiteral("max"), 0}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(reply.value("value").toObject().value(QStringLiteral("defects")).toInt(), 0);

    // А подпись с тем же длинным текстом и без обрезки — по-прежнему дефект:
    // заворачивать всё подряд было нельзя.
    QQuickItem *over = w.item("overflow");
    QVERIFY(over);
    const QJsonObject still =
        w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("inspect")},
                          {QStringLiteral("names"), QStringLiteral("overflow")},
                          {QStringLiteral("max"), 0}});
    QVERIFY(!still.value("ok").toBool());
    QVERIFY(still.value("error").toString().contains(QStringLiteral("дефектов")));
}

void TestWindowDriver::hoverReachesMouseArea()
{
    DriverWindow w;
    QVERIFY(w.open());

    // Наведение без кнопок: entered у MouseArea с hoverEnabled — то, что нужно
    // подсказкам и подсветке под курсором.
    const QJsonObject entered =
        w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("hover")},
                          {QStringLiteral("name"), QStringLiteral("hoverArea")}});
    QVERIFY2(entered.value("ok").toBool(), qPrintable(entered.value("error").toString()));
    QCOMPARE(entered.value("value").toObject().value("target").toString(),
             QStringLiteral("hoverArea"));
    QTest::qWait(60);
    QVERIFY(w.item("hoverBox") && w.item("hoverBox")->property("enters").toInt() >= 1);
    QVERIFY2(w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                               {QStringLiteral("name"), QStringLiteral("hoverArea")},
                               {QStringLiteral("prop"), QStringLiteral("containsMouse")},
                               {QStringLiteral("value"), true}})
                 .value("ok")
                 .toBool(),
             "hoverArea не считает курсор внутри себя");
    QCOMPARE(w.intProp("clicks"), 0); // наведение — не клик

    // Ушёл на другой элемент — наведение снялось: подсказка не висит.
    QVERIFY(w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("hover")},
                              {QStringLiteral("x"), 60},
                              {QStringLiteral("y"), 105}})
                .value("ok")
                .toBool());
    QTest::qWait(60);
    const QJsonObject still =
        w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                          {QStringLiteral("name"), QStringLiteral("hoverArea")},
                          {QStringLiteral("prop"), QStringLiteral("containsMouse")},
                          {QStringLiteral("value"), true}});
    QVERIFY(!still.value("ok").toBool());

    // Без точки и без name — ошибка разбора, а не молчаливый no-op.
    QVERIFY(
        !w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("hover")}}).value("ok").toBool());
}

void TestWindowDriver::socketRoundTripAndQuit()
{
    DriverWindow w;
    QVERIFY(w.open());
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Путь сокета на Unix ограничен длиной (~100 байт), поэтому короткий
    // временный: /tmp/chuidrv-XXXXXX/d.sock.
    const QString socketPath = dir.filePath(QStringLiteral("d.sock"));
    QVERIFY2(w.driver->listen(socketPath), qPrintable(w.driver->errorString()));

    QLocalSocket socket;
    socket.connectToServer(socketPath);
    QTRY_COMPARE(socket.state(), QLocalSocket::ConnectedState);

    // Команда — одна строка JSON, ответ — одна строка JSON.
    socket.write("{\"cmd\":\"expect\",\"name\":\"label\",\"prop\":\"text\","
                 "\"value\":\"привет, драйвер\",\"id\":7}\n");
    QTRY_VERIFY(socket.canReadLine());
    QJsonObject answer = QJsonDocument::fromJson(socket.readLine()).object();
    QVERIFY(answer.value("ok").toBool());
    QCOMPARE(answer.value("id").toInt(), 7);

    // Не JSON — ошибка с текстом разбора, соединение живо.
    socket.write("это не json\n");
    QTRY_VERIFY(socket.canReadLine());
    answer = QJsonDocument::fromJson(socket.readLine()).object();
    QVERIFY(!answer.value("ok").toBool());
    QVERIFY(answer.value("error").toString().contains(QStringLiteral("JSON")));

    // Неизвестная команда — тоже ошибка, а не молчание.
    socket.write("{\"cmd\":\"полетели\"}\n");
    QTRY_VERIFY(socket.canReadLine());
    answer = QJsonDocument::fromJson(socket.readLine()).object();
    QVERIFY(!answer.value("ok").toBool());
    QVERIFY(answer.value("error").toString().contains(QStringLiteral("неизвестная")));

    // quit: ответ уходит, сигнал выхода поднят (приложение гасит main, тест
    // остаётся жив).
    QSignalSpy quitSpy(w.driver.get(), &WindowDriver::quitRequested);
    socket.write("{\"cmd\":\"quit\"}\n");
    QTRY_VERIFY(socket.canReadLine());
    answer = QJsonDocument::fromJson(socket.readLine()).object();
    QVERIFY(answer.value("ok").toBool());
    QCOMPARE(quitSpy.count(), 1);
}

void TestWindowDriver::openInvokesRootHooks()
{
    DriverWindow w;
    QVERIFY(w.open());

    // Хук без аргументов — тот же путь, что у пункта меню: попап открыт.
    QJsonObject reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("open")},
                                          {QStringLiteral("hook"), QStringLiteral("openSheet")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(reply.value("value").toObject().value("hook").toString(), QStringLiteral("openSheet"));
    QTest::qWait(60);
    QVERIFY(w.item("sheetBody") && w.item("sheetBody")->isVisible());

    // С аргументом: значение доходит до QML-функции (её параметр — QVariant).
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("open")},
                              {QStringLiteral("hook"), QStringLiteral("openSheetWith")},
                              {QStringLiteral("args"), QJsonArray{QStringLiteral("поиск: чай")}}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(w.root->property("lastQuery").toString(), QStringLiteral("поиск: чай"));

    QVERIFY(w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("set")},
                              {QStringLiteral("name"), QStringLiteral("sheet")},
                              {QStringLiteral("prop"), QStringLiteral("visible")},
                              {QStringLiteral("value"), false}})
                .value("ok")
                .toBool());

    // Одно имя на два элемента (старый делегат и новый): expect, waitFor и
    // click бьют в видимый, а не в первый попавшийся.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("expect")},
                              {QStringLiteral("name"), QStringLiteral("dup")},
                              {QStringLiteral("visible"), true}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("click")},
                              {QStringLiteral("name"), QStringLiteral("dup")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(reply.value("value").toObject().value("x").toInt(), 460);
    QCOMPARE(reply.value("value").toObject().value("y").toInt(), 310);

    // Имя хука не то либо аргументов не столько — ошибка словами, а не тишина.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("open")},
                              {QStringLiteral("hook"), QStringLiteral("openSheetWith")}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("не найден")));
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("open")}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("нужен hook")));
}

void TestWindowDriver::seedAndChatReachTheChatObject()
{
    DriverWindow w;
    QVERIFY(w.open());
    StubChat chat;
    w.driver->setChatObject(&chat);

    // Лента без окружения: режим — параметром, а не CHUI_DEBUG_AI_FEED до запуска.
    QJsonObject reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("seed")},
                                          {QStringLiteral("what"), QStringLiteral("feed")},
                                          {QStringLiteral("mode"), QStringLiteral("prompt")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(chat.feedMode, QStringLiteral("prompt"));

    // Разговор из файла: шапка и лента дошли до контроллера как есть.
    reply = w.run(QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("seed")},
        {QStringLiteral("what"), QStringLiteral("thread")},
        {QStringLiteral("id"), QStringLiteral("driver-thread")},
        {QStringLiteral("title"), QStringLiteral("Смоук")},
        {QStringLiteral("feed"), QJsonArray{QJsonObject{{"kind", "user"}}}},
    });
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(chat.threadId, QStringLiteral("driver-thread"));
    QCOMPARE(chat.threadTitle, QStringLiteral("Смоук"));
    QCOMPARE(chat.threadRows, 1);

    // Правило подтверждений: область, инструмент, вид и значение — в addApprovalRule.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("seed")},
                              {QStringLiteral("what"), QStringLiteral("approval")},
                              {QStringLiteral("tool"), QStringLiteral("run_command")},
                              {QStringLiteral("kind"), QStringLiteral("prefix")},
                              {QStringLiteral("value"), QStringLiteral("ctest")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(chat.ruleScope, QStringLiteral("session"));
    QCOMPARE(chat.ruleTool, QStringLiteral("run_command"));
    QCOMPARE(chat.ruleKind, QStringLiteral("prefix"));
    QCOMPARE(chat.ruleValue, QStringLiteral("ctest"));

    // Профиль провайдера: applySettings (ключ, база, модель) и saveProfile
    // (имя) — тот же путь, что у кнопки «Сохранить профиль» в разделе AI.
    reply = w.run(
        QJsonObject{{QStringLiteral("cmd"), QStringLiteral("seed")},
                    {QStringLiteral("what"), QStringLiteral("profile")},
                    {QStringLiteral("name"), QStringLiteral("Рабочий сервер")},
                    {QStringLiteral("key"), QStringLiteral("sk-1")},
                    {QStringLiteral("base"), QStringLiteral("https://llama.example.internal/v1")},
                    {QStringLiteral("model"), QStringLiteral("qwen3")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(chat.appliedKey, QStringLiteral("sk-1"));
    QCOMPARE(chat.profileName, QStringLiteral("Рабочий сервер"));
    // Без имени — ошибка словами, а не профиль с пустым именем.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("seed")},
                              {QStringLiteral("what"), QStringLiteral("profile")}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("нужен name")));

    // Строки ленты: сообщение и карточка инструмента.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("seed")},
                              {QStringLiteral("what"), QStringLiteral("message")},
                              {QStringLiteral("kind"), QStringLiteral("assistant")},
                              {QStringLiteral("text"), QStringLiteral("привет")}});
    QVERIFY(reply.value("ok").toBool());
    QCOMPARE(reply.value("value").toObject().value("row").toInt(), 7);
    QCOMPARE(chat.messageKind, QStringLiteral("assistant"));
    QCOMPARE(chat.messageText, QStringLiteral("привет"));

    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("seed")},
                              {QStringLiteral("what"), QStringLiteral("tool")},
                              {QStringLiteral("name"), QStringLiteral("web_fetch")},
                              {QStringLiteral("output"), QStringLiteral("страница")},
                              {QStringLiteral("ms"), 12},
                              {QStringLiteral("ok"), true}});
    QVERIFY(reply.value("ok").toBool());
    QCOMPARE(chat.toolName, QStringLiteral("web_fetch"));
    QCOMPARE(chat.toolMs, 12);
    QVERIFY(chat.toolOk);

    // chat fake=approval: доступ становится «по одному вызову», модель отвечает
    // вызовом run_command, вопрос уходит через композер (поле + submit()).
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("chat")},
                              {QStringLiteral("text"), QStringLiteral("скажи привет")},
                              {QStringLiteral("fake"), QStringLiteral("approval")},
                              {QStringLiteral("command"), QStringLiteral("echo chui")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(reply.value("value").toObject().value("via").toString(), QStringLiteral("composer"));
    QCOMPARE(chat.access(), QStringLiteral("confirm"));
    QVERIFY(chat.scriptedCalled);
    QCOMPARE(chat.scripted.size(), 2);
    QVERIFY(chat.scripted.at(0).contains(QStringLiteral("tool_calls")));
    QVERIFY(chat.scripted.at(0).contains(QStringLiteral("run_command")));
    QVERIFY(chat.scripted.at(0).contains(QStringLiteral("echo chui")));
    QCOMPARE(w.root->findChild<QObject *>(QStringLiteral("composer"))
                 ->property("submitted")
                 .toInt(),
             1);
    QCOMPARE(w.root->findChild<QObject *>(QStringLiteral("chatInput"))
                 ->property("text")
                 .toString(),
             QStringLiteral("скажи привет"));

    // Без композера (via=send) — прямой send() модели; подмена — по заготовкам.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("chat")},
                              {QStringLiteral("text"), QStringLiteral("ещё раз")},
                              {QStringLiteral("fake"), QStringLiteral("text")},
                              {QStringLiteral("answer"), QStringLiteral("ответ")},
                              {QStringLiteral("via"), QStringLiteral("send")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(reply.value("value").toObject().value("via").toString(), QStringLiteral("send"));
    QCOMPARE(chat.sentText, QStringLiteral("ещё раз"));
    QVERIFY(chat.scripted.at(0).contains(QStringLiteral("ответ")));

    // Ошибки словами: неизвестное what, неизвестный fake, пустой text.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("seed")},
                              {QStringLiteral("what"), QStringLiteral("полетели")}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("неизвестный seed")));
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("chat")},
                              {QStringLiteral("text"), QStringLiteral("привет")},
                              {QStringLiteral("fake"), QStringLiteral("магия")}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("неизвестный fake")));
    QVERIFY(!w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("chat")}})
                 .value("ok")
                 .toBool());

    // Окно без модели чата — честная ошибка, а не молчание.
    DriverWindow lonely;
    QVERIFY(lonely.open());
    reply = lonely.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("seed")},
                                   {QStringLiteral("what"), QStringLiteral("feed")}});
    QVERIFY(!reply.value("ok").toBool());
    QVERIFY(reply.value("error").toString().contains(QStringLiteral("ChatController не найден")));
}

void TestWindowDriver::seedAndFakeChatWithRealController()
{
    DriverWindow w;
    QVERIFY(w.open());

    // Свой ai.ini и своя история: боевые файлы драйвер трогать не должен, а
    // чужие ключи из окружения не должны мешать. После теста — как было.
    QTemporaryDir config;
    QVERIFY(config.isValid());
    const QByteArray oldIni = qgetenv("CHUI_AI_INI");
    const QByteArray oldHistory = qgetenv("CHUI_HISTORY_DIR");
    const QByteArray oldKey = qgetenv("DEEPSEEK_API_KEY");
    qputenv("CHUI_AI_INI", QFile::encodeName(config.filePath(QStringLiteral("ai.ini"))));
    qputenv("CHUI_HISTORY_DIR",
            QFile::encodeName(config.filePath(QStringLiteral("history"))));
    qunsetenv("DEEPSEEK_API_KEY");
    const auto restore = [&]() {
        if (oldIni.isNull())
            qunsetenv("CHUI_AI_INI");
        else
            qputenv("CHUI_AI_INI", oldIni);
        if (oldHistory.isNull())
            qunsetenv("CHUI_HISTORY_DIR");
        else
            qputenv("CHUI_HISTORY_DIR", oldHistory);
        if (!oldKey.isNull())
            qputenv("DEEPSEEK_API_KEY", oldKey);
    };

    ChatController chat;
    chat.setProjectRoot(config.path());
    w.driver->setChatObject(&chat);

    // seed feed=prompt — карточка вопроса в ленте без сети и без окружения.
    QJsonObject reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("seed")},
                                          {QStringLiteral("what"), QStringLiteral("feed")},
                                          {QStringLiteral("mode"), QStringLiteral("prompt")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QVERIFY(chat.rowCount() >= 2);
    QCOMPARE(chat.data(chat.index(chat.rowCount() - 1), ChatController::KindRole).toString(),
             QStringLiteral("prompt"));

    // seed thread — разговор из файла: карточка подтверждения вызова.
    reply = w.run(QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("seed")},
        {QStringLiteral("what"), QStringLiteral("thread")},
        {QStringLiteral("id"), QStringLiteral("driver-approval")},
        {QStringLiteral("title"), QStringLiteral("Смоук подтверждения")},
        {QStringLiteral("feed"),
         QJsonArray{
             QJsonObject{{QStringLiteral("kind"), QStringLiteral("user")},
                         {QStringLiteral("text"), QStringLiteral("поправь шапку")}},
             QJsonObject{{QStringLiteral("kind"), QStringLiteral("prompt")},
                         {QStringLiteral("text"),
                          QStringLiteral("Разрешить вызов? run_command · echo")},
                         {QStringLiteral("promptOptions"),
                          QJsonArray{QStringLiteral("Разрешить"), QStringLiteral("Отклонить")}},
                         {QStringLiteral("promptApproval"), true}}}},
    });
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(chat.rowCount(), 2);
    QVERIFY(chat.data(chat.index(1), ChatController::PromptApprovalRole).toBool());

    const auto feedText = [&chat]() {
        QString all;
        for (int row = 0; row < chat.rowCount(); ++row)
            all += chat.data(chat.index(row), ChatController::TextRole).toString()
                + QLatin1Char('\n');
        return all;
    };

    // chat fake=text — модель отвечает заготовкой, ответ приходит в ленту.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("chat")},
                              {QStringLiteral("text"), QStringLiteral("дважды два")},
                              {QStringLiteral("fake"), QStringLiteral("text")},
                              {QStringLiteral("answer"), QStringLiteral("четыре")},
                              {QStringLiteral("via"), QStringLiteral("send")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QTRY_VERIFY_WITH_TIMEOUT(feedText().contains(QStringLiteral("четыре")), 3000);

    // chat fake=approval — вызов инструмента от «модели» доходит до карточки
    // подтверждения: доступ «по одному вызову», команда — из запроса.
    reply = w.run(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("chat")},
                              {QStringLiteral("text"), QStringLiteral("скажи привет")},
                              {QStringLiteral("fake"), QStringLiteral("approval")},
                              {QStringLiteral("command"), QStringLiteral("echo драйвер")},
                              {QStringLiteral("via"), QStringLiteral("send")}});
    QVERIFY2(reply.value("ok").toBool(), qPrintable(reply.value("error").toString()));
    QCOMPARE(chat.access(), QStringLiteral("confirm"));
    QTRY_VERIFY_WITH_TIMEOUT(feedText().contains(QStringLiteral("echo драйвер")), 3000);

    restore();
}

namespace test_support {

int runTestWindowDriver(int argc, char **argv)
{
    TestWindowDriver test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "DriverTests.moc"
