#include "app/WindowDriver.h"

#include "app/UiProbe.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QKeySequence>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMetaMethod>
#include <QMetaObject>
#include <QPointF>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QTimer>
#include <QVariant>
#include <QWheelEvent>
#include <QtTest/QTest>

#include <algorithm>

namespace {

// Ответы: одна форма на все команды — {ok, value} или {ok, error}. Клиент
// читает ok и либо печатает value, либо валит сценарий с текстом ошибки.
struct Reply
{
    bool ok = true;
    QJsonValue value;
    QString error;
};

Reply okReply(const QJsonValue &value = QJsonValue())
{
    return Reply{true, value, QString()};
}

Reply failReply(const QString &error)
{
    return Reply{false, QJsonValue(), error};
}

// Цель команды: объект, у которого читается/пишется свойство (у попапа это сам
// QQuickPopup — objectName стоит на нём), и элемент для координат (у попапа —
// его contentItem, потому что видимая часть — она).
struct Target
{
    QObject *object = nullptr;
    QQuickItem *item = nullptr;
};

void walkItems(QQuickItem *root, QList<QQuickItem *> *out)
{
    if (!root)
        return;
    for (QQuickItem *child : root->childItems()) {
        out->append(child);
        walkItems(child, out);
    }
}

QList<QQuickItem *> allItems(QQuickWindow *window)
{
    QList<QQuickItem *> items;
    if (window)
        walkItems(window->contentItem(), &items);
    return items;
}

Target resolveTarget(QQuickWindow *window, const QString &name)
{
    Target target;
    if (!window || name.isEmpty())
        return target;
    // @root — само окно: на корне QML (ApplicationWindow) живут свойства
    // состояния вроде projectSearchVisible, которых нет у элементов.
    if (name == QLatin1String("@root") || name == QLatin1String("@window")) {
        target.object = window;
        target.item = window->contentItem();
        return target;
    }
    QObject *direct = window->findChild<QObject *>(name);
    if (direct)
        target.object = direct;
    QQuickItem *item = qobject_cast<QQuickItem *>(direct);
    if (!item)
        item = UiProbe::itemByName(window, name);
    // Одно имя в дереве может встретиться несколько раз: ListView держит
    // старые делегаты (reuseItems), и promptHeader прошлой карточки невидим,
    // пока нынешний виден. Целимся в видимый — тот, что видит человек;
    // невидимых не нашлось — остаётся первый (ошибка скажет «не виден»).
    if (item && !item->isVisible()) {
        for (QQuickItem *candidate : allItems(window)) {
            if (candidate->objectName() == name && candidate->isVisible()) {
                item = candidate;
                target.object = candidate;
                break;
            }
        }
    }
    target.item = item;
    if (!target.object)
        target.object = item;
    return target;
}

bool isAncestorOf(const QQuickItem *candidate, const QQuickItem *item)
{
    for (const QQuickItem *parent = item; parent; parent = parent->parentItem()) {
        if (parent == candidate)
            return true;
    }
    return false;
}

QString clipped(const QString &text, int limit = 80)
{
    const QString line = text.simplified();
    return line.size() > limit ? line.left(limit - 1) + QChar(0x2026) : line;
}

// Описание элемента для dump/find: прямоугольник — в координатах сцены (как у
// UiProbe::inspect), видимость — настоящая (с учётом родителей).
QJsonObject itemInfo(const QQuickItem *item)
{
    const QRectF rect = UiProbe::sceneRect(item);
    QJsonObject info{
        {QStringLiteral("name"), item->objectName()},
        {QStringLiteral("type"), QString::fromLatin1(item->metaObject()->className())},
        {QStringLiteral("x"), rect.x()},
        {QStringLiteral("y"), rect.y()},
        {QStringLiteral("w"), rect.width()},
        {QStringLiteral("h"), rect.height()},
        {QStringLiteral("visible"), item->isVisible()},
        {QStringLiteral("z"), item->z()},
    };
    const QVariant text = item->property("text");
    if (text.isValid())
        info.insert(QStringLiteral("text"), text.toString());
    return info;
}

QStringList namesFrom(const QJsonObject &request)
{
    QStringList names;
    for (const QJsonValue &value : request.value(QStringLiteral("names")).toArray())
        names.append(value.toString());
    return names;
}

Qt::KeyboardModifiers parseModifiers(const QString &text)
{
    Qt::KeyboardModifiers mods;
    for (const QString &part : text.split(QLatin1Char('+'), Qt::SkipEmptyParts)) {
        const QString name = part.trimmed().toLower();
        if (name == QLatin1String("ctrl") || name == QLatin1String("control"))
            mods |= Qt::ControlModifier;
        else if (name == QLatin1String("shift"))
            mods |= Qt::ShiftModifier;
        else if (name == QLatin1String("alt"))
            mods |= Qt::AltModifier;
        else if (name == QLatin1String("meta") || name == QLatin1String("super"))
            mods |= Qt::MetaModifier;
    }
    return mods;
}

Qt::Key keyFromName(const QString &raw)
{
    const QString name = raw.trimmed();
    const QString lower = name.toLower();
    static const QHash<QString, Qt::Key> keys{
        {QStringLiteral("enter"), Qt::Key_Return},
        {QStringLiteral("return"), Qt::Key_Return},
        {QStringLiteral("esc"), Qt::Key_Escape},
        {QStringLiteral("escape"), Qt::Key_Escape},
        {QStringLiteral("tab"), Qt::Key_Tab},
        {QStringLiteral("space"), Qt::Key_Space},
        {QStringLiteral("backspace"), Qt::Key_Backspace},
        {QStringLiteral("delete"), Qt::Key_Delete},
        {QStringLiteral("del"), Qt::Key_Delete},
        {QStringLiteral("insert"), Qt::Key_Insert},
        {QStringLiteral("home"), Qt::Key_Home},
        {QStringLiteral("end"), Qt::Key_End},
        {QStringLiteral("pageup"), Qt::Key_PageUp},
        {QStringLiteral("pgup"), Qt::Key_PageUp},
        {QStringLiteral("pagedown"), Qt::Key_PageDown},
        {QStringLiteral("pgdown"), Qt::Key_PageDown},
        {QStringLiteral("up"), Qt::Key_Up},
        {QStringLiteral("down"), Qt::Key_Down},
        {QStringLiteral("left"), Qt::Key_Left},
        {QStringLiteral("right"), Qt::Key_Right},
        {QStringLiteral("plus"), Qt::Key_Plus},
        {QStringLiteral("minus"), Qt::Key_Minus},
        {QStringLiteral("comma"), Qt::Key_Comma},
        {QStringLiteral("period"), Qt::Key_Period},
        {QStringLiteral("slash"), Qt::Key_Slash},
        {QStringLiteral("backslash"), Qt::Key_Backslash},
        {QStringLiteral("grave"), Qt::Key_QuoteLeft},
        {QStringLiteral("f1"), Qt::Key_F1},
        {QStringLiteral("f2"), Qt::Key_F2},
        {QStringLiteral("f3"), Qt::Key_F3},
        {QStringLiteral("f4"), Qt::Key_F4},
        {QStringLiteral("f5"), Qt::Key_F5},
        {QStringLiteral("f6"), Qt::Key_F6},
        {QStringLiteral("f7"), Qt::Key_F7},
        {QStringLiteral("f8"), Qt::Key_F8},
        {QStringLiteral("f9"), Qt::Key_F9},
        {QStringLiteral("f10"), Qt::Key_F10},
        {QStringLiteral("f11"), Qt::Key_F11},
        {QStringLiteral("f12"), Qt::Key_F12},
    };
    const auto it = keys.constFind(lower);
    if (it != keys.constEnd())
        return it.value();
    if (name.size() == 1) {
        const QChar upper = name.at(0).toUpper();
        return upper.unicode() < 128 ? Qt::Key(upper.unicode()) : Qt::Key_unknown;
    }
    // Остальные имена («PgUp», «Backtab» и прочие) понимает и QKeySequence.
    const QKeySequence sequence = QKeySequence::fromString(name, QKeySequence::PortableText);
    if (sequence.count() == 1)
        return Qt::Key(sequence[0].key());
    return Qt::Key_unknown;
}

Qt::MouseButton buttonFromName(const QString &raw)
{
    const QString name = raw.trimmed().toLower();
    if (name == QLatin1String("right"))
        return Qt::RightButton;
    if (name == QLatin1String("middle"))
        return Qt::MiddleButton;
    return Qt::LeftButton;
}

// Видимые элементы с одним именем — сверху вниз, как их видит человек.
// У списка строки-делегаты зовутся одинаково, и «строка 2» — это вторая
// видимая, а не первая попавшаяся (порядок обхода дерева у ListView свой).
QList<QQuickItem *> visibleItemsByName(QQuickWindow *window, const QString &name)
{
    QList<QQuickItem *> found;
    for (QQuickItem *item : allItems(window)) {
        if (item->objectName() == name && item->isVisible())
            found.append(item);
    }
    std::sort(found.begin(), found.end(), [](QQuickItem *left, QQuickItem *right) {
        const QRectF a = UiProbe::sceneRect(left);
        const QRectF b = UiProbe::sceneRect(right);
        if (qAbs(a.y() - b.y()) > 0.5)
            return a.y() < b.y();
        return a.x() < b.x();
    });
    return found;
}

// Точка действия: по objectName (центр элемента в координатах сцены),
// объектом {x, y} или парой [x, y]. Один разбор на click, drag и wheel.
// index — какая по счёту из одноимённых видимых: так сценарий нажимает
// конкретную строку списка, а не «какую-нибудь».
bool readPoint(QQuickWindow *window, const QJsonValue &value, QPoint *point, QString *targetName,
               QString *error)
{
    // Пара [x, y] — короткая запись для drag: "to": [130, 195].
    if (value.isArray()) {
        const QJsonArray pair = value.toArray();
        if (pair.size() < 2) {
            *error = QStringLiteral("нужна пара [x, y]");
            return false;
        }
        *point = QPoint(qRound(pair.at(0).toDouble()), qRound(pair.at(1).toDouble()));
        return true;
    }
    if (!value.isObject()) {
        *error = QStringLiteral("нужен name или пара x/y");
        return false;
    }
    const QJsonObject request = value.toObject();
    const QString name = request.value(QStringLiteral("name")).toString();
    if (!name.isEmpty()) {
        QQuickItem *item = nullptr;
        if (request.contains(QStringLiteral("index"))) {
            const int index = request.value(QStringLiteral("index")).toInt(-1);
            const QList<QQuickItem *> rows = visibleItemsByName(window, name);
            if (index < 0 || index >= rows.size()) {
                *error = QStringLiteral("«%1»: строки %2 нет (видимых строк %3)")
                             .arg(name)
                             .arg(index)
                             .arg(rows.size());
                return false;
            }
            item = rows.at(index);
        } else {
            item = resolveTarget(window, name).item;
        }
        if (!item) {
            *error = QStringLiteral("«%1» не найден в сцене").arg(name);
            return false;
        }
        if (!item->isVisible()) {
            *error = QStringLiteral("«%1» не виден").arg(name);
            return false;
        }
        const QRectF rect = UiProbe::sceneRect(item);
        if (rect.width() < 1.0 || rect.height() < 1.0) {
            *error = QStringLiteral("«%1» нулевого размера").arg(name);
            return false;
        }
        const QPointF center = rect.center();
        *point = QPoint(qRound(center.x()), qRound(center.y()));
        if (targetName)
            *targetName = name;
        return true;
    }
    if (request.contains(QStringLiteral("x")) && request.contains(QStringLiteral("y"))) {
        *point = QPoint(qRound(request.value(QStringLiteral("x")).toDouble()),
                        qRound(request.value(QStringLiteral("y")).toDouble()));
        return true;
    }
    *error = QStringLiteral("нужен name или пара x/y");
    return false;
}

// Условие expect/waitFor: свойство со значением (равенство или подстрока) либо
// только видимость/наличие. Один разбор на обе команды — чтобы «дождались»
// и «проверяем» не разошлись в том, что считается совпадением.
struct Condition
{
    QString prop;
    QJsonValue value;
    bool hasValue = false;
    bool contains = false;
    // min/max у числового свойства: «поле не сжалось», «высота не больше
    // строки» — точное число тут зависело бы от шрифта и ширины окна.
    bool hasMin = false;
    double min = 0.0;
    bool hasMax = false;
    double max = 0.0;
    bool hasVisible = false;
    bool visible = true;
    // index — какая по счёту из одноимённых видимых: у строк списка имена
    // одинаковые (делегаты ListView), и «первая строка» — это та, что сверху.
    int index = -1;
};

bool conditionFrom(const QJsonObject &request, Condition *condition, QString *error)
{
    condition->prop = request.value(QStringLiteral("prop")).toString();
    condition->contains = request.value(QStringLiteral("contains")).toBool(false);
    condition->index = request.contains(QStringLiteral("index"))
                           ? request.value(QStringLiteral("index")).toInt(-1)
                           : -1;
    if (!condition->prop.isEmpty()) {
        const bool hasRange =
            request.contains(QStringLiteral("min")) || request.contains(QStringLiteral("max"));
        condition->hasMin = request.contains(QStringLiteral("min"));
        condition->hasMax = request.contains(QStringLiteral("max"));
        if (condition->hasMin)
            condition->min = request.value(QStringLiteral("min")).toDouble();
        if (condition->hasMax)
            condition->max = request.value(QStringLiteral("max")).toDouble();
        condition->hasValue = request.contains(QStringLiteral("value"));
        // Диапазон вместо точного числа: value тогда не нужен.
        if (!condition->hasValue && hasRange)
            return true;
        if (!condition->hasValue) {
            *error =
                QStringLiteral("для свойства «%1» нужен value (или min/max)").arg(condition->prop);
            return false;
        }
        condition->value = request.value(QStringLiteral("value"));
        return true;
    }
    if (request.contains(QStringLiteral("visible"))) {
        condition->hasVisible = true;
        condition->visible = request.value(QStringLiteral("visible")).toBool(true);
    }
    return true;
}

bool evaluate(QQuickWindow *window, const QString &name, const Condition &condition,
              QString *actual, QString *why)
{
    Target target;
    if (condition.index >= 0) {
        // Одноимённых видимых элементов несколько: берём тот, что человек видит
        // N-м сверху — так же, как click с index. Скрытая строка списка (за
        // краем вьюпорта) не считается: её на экране нет.
        const QList<QQuickItem *> rows = visibleItemsByName(window, name);
        if (condition.index >= rows.size()) {
            *why = QStringLiteral("«%1»: строки %2 нет (видимых строк %3)")
                       .arg(name)
                       .arg(condition.index)
                       .arg(rows.size());
            return false;
        }
        target.item = rows.at(condition.index);
        target.object = target.item;
    } else {
        target = resolveTarget(window, name);
    }
    if (!target.object) {
        *why = QStringLiteral("«%1» не найден в сцене").arg(name);
        return false;
    }
    if (condition.hasVisible) {
        const bool visible =
            target.item ? target.item->isVisible() : target.object->property("visible").toBool();
        *actual = visible ? QStringLiteral("true") : QStringLiteral("false");
        if (visible != condition.visible) {
            *why = QStringLiteral("видимость %1, ждали %2")
                       .arg(*actual,
                            condition.visible ? QStringLiteral("true") : QStringLiteral("false"));
            return false;
        }
        return true;
    }
    if (condition.prop.isEmpty())
        return true;
    const QVariant got = target.object->property(condition.prop.toUtf8().constData());
    if (!got.isValid()) {
        *why = QStringLiteral("свойства «%1» нет").arg(condition.prop);
        return false;
    }
    *actual = got.toString();
    if (condition.hasMin || condition.hasMax) {
        const double number = got.toDouble();
        *actual = QString::number(number);
        if (condition.hasMin && number < condition.min) {
            *why =
                QStringLiteral("значение %1, ждали не меньше %2").arg(*actual).arg(condition.min);
            return false;
        }
        if (condition.hasMax && number > condition.max) {
            *why =
                QStringLiteral("значение %1, ждали не больше %2").arg(*actual).arg(condition.max);
            return false;
        }
        if (!condition.hasValue)
            return true;
    }
    if (condition.contains) {
        if (!got.toString().contains(condition.value.toString())) {
            *why = QStringLiteral("«%1» не содержит «%2»")
                       .arg(clipped(got.toString()), condition.value.toString());
            return false;
        }
        return true;
    }
    const QJsonValue::Type type = condition.value.type();
    if (type == QJsonValue::Bool) {
        if (got.toBool() != condition.value.toBool()) {
            *why = QStringLiteral("значение %1, ждали %2")
                       .arg(*actual, condition.value.toBool() ? QStringLiteral("true")
                                                              : QStringLiteral("false"));
            return false;
        }
        return true;
    }
    if (type == QJsonValue::Double) {
        const double wanted = condition.value.toDouble();
        if (!qFuzzyCompare(got.toDouble() + 1.0, wanted + 1.0)) {
            *why = QStringLiteral("значение %1, ждали %2").arg(*actual).arg(wanted);
            return false;
        }
        return true;
    }
    if (got.toString() != condition.value.toString()) {
        *why = QStringLiteral("«%1», ждали «%2»")
                   .arg(clipped(got.toString()), clipped(condition.value.toString()));
        return false;
    }
    return true;
}

// QML-хук корня (Main.qml): в приложении корень — само окно (ApplicationWindow),
// в тестах — элемент-ребёнок окна. Ищем по имени и числу аргументов: у функций
// QML без объявленных типов сигнатура — «имя(QVariant, …)», и сверять её
// строкой незачем.
QObject *rootWithHook(QQuickWindow *window, const QByteArray &name, int argCount,
                      QMetaMethod *method)
{
    if (!window)
        return nullptr;
    QList<QObject *> candidates{window};
    candidates += window->children();
    for (QObject *candidate : candidates) {
        const QMetaObject *meta = candidate->metaObject();
        for (int i = 0; i < meta->methodCount(); ++i) {
            const QMetaMethod candidateMethod = meta->method(i);
            if (candidateMethod.name() == name && candidateMethod.parameterCount() == argCount) {
                if (method)
                    *method = candidateMethod;
                return candidate;
            }
        }
    }
    return nullptr;
}

// Модель чата: QML-синглтон ChuiIde/ChatController у движка окна. В тестах
// движка у окна нет — объект ставится setChatObject.
QObject *chatOf(QQuickWindow *window, QObject *override)
{
    if (override)
        return override;
    if (QQmlEngine *engine = qmlEngine(window))
        return engine->singletonInstance<QObject *>(QStringLiteral("ChuiIde"),
                                                    QStringLiteral("ChatController"));
    return nullptr;
}

// Ответ /chat/completions одной строкой: так его отдаёт подмена транспорта
// (debugScriptReplies) — тот же JSON, что у настоящего сервера, только без сети.
QString completionBody(const QString &content, const QJsonArray &calls = QJsonArray())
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

// Вызов инструмента от имени модели — в том виде, в каком его присылает
// сервер: имя и аргументы строкой JSON.
QJsonObject callObject(const QString &id, const QString &name, const QJsonObject &arguments)
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"),
         QJsonObject{{QStringLiteral("name"), name},
                     {QStringLiteral("arguments"),
                      QString::fromUtf8(QJsonDocument(arguments).toJson(QJsonDocument::Compact))}}}};
}

} // namespace

WindowDriver::WindowDriver(QQuickWindow *window, QObject *parent)
    : QObject(parent)
    , m_window(window)
{
}

WindowDriver::~WindowDriver()
{
    if (m_server) {
        m_server->close();
        QLocalServer::removeServer(m_socketPath);
    }
}

bool WindowDriver::listen(const QString &socketPath)
{
    if (socketPath.isEmpty()) {
        m_error = QStringLiteral("пустой путь сокета");
        return false;
    }
    if (m_server) {
        m_server->close();
        QLocalServer::removeServer(m_socketPath);
        delete m_server;
        m_server = nullptr;
    }
    QDir().mkpath(QFileInfo(socketPath).absolutePath());
    // Сокет от убитого прошлого прогона: listen() на занятое имя не встанет.
    QLocalServer::removeServer(socketPath);
    m_server = new QLocalServer(this);
    // Только свой пользователь: сокет повелевает окном.
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!m_server->listen(socketPath)) {
        m_error = m_server->errorString();
        delete m_server;
        m_server = nullptr;
        return false;
    }
    m_socketPath = socketPath;
    connect(m_server, &QLocalServer::newConnection, this, &WindowDriver::onNewConnection);
    return true;
}

void WindowDriver::onNewConnection()
{
    while (QLocalSocket *socket = m_server->nextPendingConnection()) {
        connect(socket, &QLocalSocket::readyRead, this, [this, socket]() { readLines(socket); });
        connect(socket, &QLocalSocket::disconnected, this, [this, socket]() {
            m_buffers.remove(socket);
            socket->deleteLater();
        });
        readLines(socket);
    }
}

void WindowDriver::readLines(QLocalSocket *socket)
{
    QByteArray &buffer = m_buffers[socket];
    buffer.append(socket->readAll());
    int newline = -1;
    while ((newline = buffer.indexOf('\n')) >= 0) {
        const QByteArray line = buffer.left(newline).trimmed();
        buffer.remove(0, newline + 1);
        if (!line.isEmpty())
            handleLine(socket, line);
    }
}

void WindowDriver::handleLine(QLocalSocket *socket, const QByteArray &line)
{
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &parseError);
    QJsonObject answer;
    if (!doc.isObject()) {
        answer = QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("строка не JSON-объект: %1").arg(parseError.errorString())},
        };
    } else {
        answer = execute(doc.object());
    }
    socket->write(QJsonDocument(answer).toJson(QJsonDocument::Compact) + '\n');
    socket->flush();
}

void WindowDriver::render()
{
    if (m_window)
        m_window->grabWindow();
}

QJsonObject WindowDriver::execute(const QJsonObject &request)
{
    QJsonObject answer = dispatch(request);
    // id запроса возвращается как есть: клиенту с параллельными запросами
    // (и логу сценария) не нужно сопоставлять ответы по порядку.
    if (request.contains(QStringLiteral("id")))
        answer.insert(QStringLiteral("id"), request.value(QStringLiteral("id")));
    return answer;
}

QJsonObject WindowDriver::dispatch(const QJsonObject &request)
{
    const QString cmd = request.value(QStringLiteral("cmd")).toString().trimmed().toLower();
    if (cmd.isEmpty())
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), QStringLiteral("нужен cmd")}};
    if (cmd == QLatin1String("ping"))
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("value"), QStringLiteral("pong")}};
    if (cmd == QLatin1String("quit")) {
        emit quitRequested();
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("value"), QJsonValue()}};
    }
    if (!m_window)
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), QStringLiteral("окна нет")}};

    const auto finish = [](const Reply &reply) {
        QJsonObject answer{{QStringLiteral("ok"), reply.ok}};
        if (reply.ok)
            answer.insert(QStringLiteral("value"), reply.value);
        else
            answer.insert(QStringLiteral("error"), reply.error);
        return answer;
    };

    // ── Действия ────────────────────────────────────────────────────────────
    if (cmd == QLatin1String("click") || cmd == QLatin1String("doubleclick")
        || cmd == QLatin1String("rightclick")) {
        QPoint point;
        QString targetName;
        QString error;
        if (!readPoint(m_window, request, &point, &targetName, &error))
            return finish(failReply(error));
        Qt::MouseButton button =
            buttonFromName(request.value(QStringLiteral("button")).toString());
        if (cmd == QLatin1String("rightclick"))
            button = Qt::RightButton;
        const Qt::KeyboardModifiers mods =
            parseModifiers(request.value(QStringLiteral("modifiers")).toString());
        if (cmd == QLatin1String("doubleclick"))
            QTest::mouseDClick(m_window, button, mods, point);
        else
            QTest::mouseClick(m_window, button, mods, point);
        QTest::qWait(30);
        return finish(okReply(QJsonObject{{QStringLiteral("x"), point.x()},
                                          {QStringLiteral("y"), point.y()},
                                          {QStringLiteral("target"), targetName}}));
    }

    // Наведение: MouseArea с hoverEnabled получает entered/exited от движения
    // мыши без кнопок — QTest::mouseMove шлёт то же событие, что платформа.
    // Нужно для подсказок и подсветки под курсором.
    if (cmd == QLatin1String("hover")) {
        QPoint point;
        QString targetName;
        QString error;
        if (!readPoint(m_window, request, &point, &targetName, &error))
            return finish(failReply(error));
        QTest::mouseMove(m_window, point);
        QTest::qWait(30);
        return finish(okReply(QJsonObject{{QStringLiteral("x"), point.x()},
                                          {QStringLiteral("y"), point.y()},
                                          {QStringLiteral("target"), targetName}}));
    }

    if (cmd == QLatin1String("key")) {
        const QString spec = request.value(QStringLiteral("key"))
                                 .toString(request.value(QStringLiteral("keys")).toString())
                                 .trimmed();
        if (spec.isEmpty())
            return finish(failReply(QStringLiteral("нужен key (например, \"Ctrl+Shift+P\")")));
        const QStringList parts = spec.split(QLatin1Char('+'), Qt::SkipEmptyParts);
        Qt::KeyboardModifiers mods = Qt::NoModifier;
        for (int i = 0; i + 1 < parts.size(); ++i) {
            const QString part = parts.at(i).trimmed().toLower();
            if (part == QLatin1String("ctrl") || part == QLatin1String("control"))
                mods |= Qt::ControlModifier;
            else if (part == QLatin1String("shift"))
                mods |= Qt::ShiftModifier;
            else if (part == QLatin1String("alt"))
                mods |= Qt::AltModifier;
            else if (part == QLatin1String("meta") || part == QLatin1String("super"))
                mods |= Qt::MetaModifier;
            else
                return finish(failReply(QStringLiteral("неизвестный модификатор: %1").arg(part)));
        }
        const Qt::Key key = keyFromName(parts.constLast());
        if (key == Qt::Key_unknown)
            return finish(failReply(QStringLiteral("неизвестная клавиша: %1").arg(parts.constLast())));
        QTest::keyClick(m_window, key, mods);
        QTest::qWait(40);
        return finish(okReply(QJsonObject{{QStringLiteral("key"), int(key)},
                                          {QStringLiteral("modifiers"), int(mods)}}));
    }

    if (cmd == QLatin1String("type")) {
        const QString text = request.value(QStringLiteral("text")).toString();
        if (text.isEmpty())
            return finish(failReply(QStringLiteral("нужен text")));
        int typed = 0;
        for (const QChar ch : text) {
            if (ch == QLatin1Char('\r'))
                continue;
            if (ch == QLatin1Char('\n')) {
                QTest::keyClick(m_window, Qt::Key_Return);
                ++typed;
                continue;
            }
            // Латиница идёт обычной клавишей, остальное (кириллица и любой
            // ввод) — событием с текстом: раскладки у драйвера нет, а поле
            // ввода читает именно text у QKeyEvent.
            Qt::Key key = Qt::Key_unknown;
            Qt::KeyboardModifiers mods = Qt::NoModifier;
            if (ch.unicode() < 128 && (ch.toUpper().isLetterOrNumber() || ch == QLatin1Char(' ')))
                key = Qt::Key(ch.toUpper().unicode());
            if (ch.isUpper())
                mods |= Qt::ShiftModifier;
            QTest::sendKeyEvent(QTest::Click, m_window, key, QString(ch), mods);
            ++typed;
            QCoreApplication::processEvents();
        }
        QTest::qWait(40);
        return finish(okReply(QJsonObject{{QStringLiteral("typed"), typed}}));
    }

    if (cmd == QLatin1String("drag")) {
        QPoint from;
        QPoint to;
        QString error;
        QString fromName;
        QString toName;
        if (!readPoint(m_window, request.value(QStringLiteral("from")), &from, &fromName,
                       &error))
            return finish(failReply(QStringLiteral("from: %1").arg(error)));
        if (!readPoint(m_window, request.value(QStringLiteral("to")), &to, &toName, &error))
            return finish(failReply(QStringLiteral("to: %1").arg(error)));
        Qt::MouseButton button = buttonFromName(request.value(QStringLiteral("button")).toString());
        const Qt::KeyboardModifiers mods =
            parseModifiers(request.value(QStringLiteral("modifiers")).toString());
        const int steps = qBound(1, request.value(QStringLiteral("steps")).toInt(10), 200);
        QTest::mousePress(m_window, button, mods, from);
        QTest::qWait(30);
        for (int i = 1; i <= steps; ++i) {
            const QPointF step = QPointF(from)
                + (QPointF(to) - QPointF(from)) * (qreal(i) / qreal(steps));
            QTest::mouseMove(m_window, step.toPoint());
            QCoreApplication::processEvents();
        }
        QTest::qWait(40);
        QTest::mouseRelease(m_window, button, mods, to);
        QTest::qWait(40);
        return finish(okReply(QJsonObject{{QStringLiteral("fromX"), from.x()},
                                          {QStringLiteral("fromY"), from.y()},
                                          {QStringLiteral("toX"), to.x()},
                                          {QStringLiteral("toY"), to.y()},
                                          {QStringLiteral("steps"), steps}}));
    }

    if (cmd == QLatin1String("wheel")) {
        QPoint point;
        QString error;
        if (request.contains(QStringLiteral("name")) || request.contains(QStringLiteral("x"))) {
            if (!readPoint(m_window, request, &point, nullptr, &error))
                return finish(failReply(error));
        } else {
            point = QPoint(m_window->width() / 2, m_window->height() / 2);
        }
        const int dx = request.value(QStringLiteral("dx")).toInt(0);
        const int dy = request.value(QStringLiteral("dy")).toInt(-120);
        const int steps = qBound(1, request.value(QStringLiteral("steps")).toInt(1), 100);
        for (int i = 0; i < steps; ++i) {
            QWheelEvent event(QPointF(point), QPointF(m_window->mapToGlobal(point)),
                              QPoint(dx, dy), QPoint(dx, dy), Qt::NoButton, Qt::NoModifier,
                              Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(m_window, &event);
            QCoreApplication::processEvents();
        }
        QTest::qWait(40);
        return finish(okReply(QJsonObject{{QStringLiteral("x"), point.x()},
                                          {QStringLiteral("y"), point.y()},
                                          {QStringLiteral("dx"), dx},
                                          {QStringLiteral("dy"), dy}}));
    }

    if (cmd == QLatin1String("wait")) {
        const int ms = qBound(0, request.value(QStringLiteral("ms")).toInt(100), 60000);
        QTest::qWait(ms);
        return finish(okReply(QJsonObject{{QStringLiteral("waited"), ms}}));
    }

    // Нажатие на элемент HTML-ленты чата по действию разметки (data-act) и
    // номеру строки контроллера. Строки ленты теперь живут в документе
    // WebEngine (ChatWebFeed), и именем QML-объекта их не найти: сценарий
    // называет действие — то же, что нажал бы человек мышью.
    if (cmd == QLatin1String("feedact")) {
        const QString act = request.value(QStringLiteral("act")).toString();
        if (act.isEmpty())
            return finish(failReply(QStringLiteral("нужен act")));
        QObject *feed =
            m_window ? m_window->findChild<QObject *>(QStringLiteral("chatLog")) : nullptr;
        if (!feed)
            return finish(failReply(QStringLiteral("лента чата (chatLog) не найдена")));
        const QVariant row = request.value(QStringLiteral("row")).toVariant();
        const QVariant value = request.value(QStringLiteral("value")).toString();
        if (!QMetaObject::invokeMethod(feed, "activate", Qt::DirectConnection, Q_ARG(QVariant, act),
                                       Q_ARG(QVariant, row), Q_ARG(QVariant, value)))
            return finish(failReply(QStringLiteral("activate ленты не вызвался")));
        // Клик уезжает в страницу, оттуда — в мост: даём кругу событий дойти.
        QTest::qWait(80);
        return finish(okReply(QJsonObject{{QStringLiteral("act"), act}}));
    }

    if (cmd == QLatin1String("waitfor")) {
        const QString name = request.value(QStringLiteral("name")).toString();
        if (name.isEmpty())
            return finish(failReply(QStringLiteral("нужен name")));
        Condition condition;
        QString error;
        if (!conditionFrom(request, &condition, &error))
            return finish(failReply(error));
        const int timeout = qBound(0, request.value(QStringLiteral("timeout")).toInt(3000), 120000);
        QElapsedTimer timer;
        timer.start();
        QString actual;
        QString why;
        bool matched = false;
        forever {
            render();
            matched = evaluate(m_window, name, condition, &actual, &why);
            if (matched || timer.elapsed() >= timeout)
                break;
            QTest::qWait(50);
        }
        if (!matched)
            return finish(failReply(QStringLiteral("waitFor: не дождались за %1 мс: %2")
                                        .arg(timer.elapsed())
                                        .arg(why)));
        return finish(okReply(QJsonObject{{QStringLiteral("name"), name},
                                          {QStringLiteral("actual"), actual},
                                          {QStringLiteral("ms"), int(timer.elapsed())}}));
    }

    if (cmd == QLatin1String("set")) {
        const QString name = request.value(QStringLiteral("name")).toString();
        const QString prop = request.value(QStringLiteral("prop")).toString();
        if (name.isEmpty() || prop.isEmpty())
            return finish(failReply(QStringLiteral("нужны name и prop")));
        const Target target = resolveTarget(m_window, name);
        if (!target.object)
            return finish(failReply(QStringLiteral("«%1» не найден в сцене").arg(name)));
        const QByteArray key = prop.toUtf8();
        if (target.object->metaObject()->indexOfProperty(key.constData()) < 0
            && !target.object->property(key.constData()).isValid())
            return finish(failReply(QStringLiteral("у «%1» нет свойства «%2»").arg(name, prop)));
        const QJsonValue wanted = request.value(QStringLiteral("value"));
        QVariant value;
        switch (wanted.type()) {
        case QJsonValue::Bool:
            value = wanted.toBool();
            break;
        case QJsonValue::Double:
            value = wanted.toDouble();
            break;
        default:
            value = wanted.toString();
            break;
        }
        if (!target.object->setProperty(key.constData(), value))
            return finish(failReply(QStringLiteral("свойство «%1» не записалось").arg(prop)));
        QTest::qWait(30);
        return finish(okReply(QJsonObject{
            {QStringLiteral("name"), name},
            {QStringLiteral("prop"), prop},
            {QStringLiteral("actual"),
             QJsonValue::fromVariant(target.object->property(key.constData()))}}));
    }

    // ── Состояние: хуки QML и данные без окружения ─────────────────────
    // Раньше то же задавалось переменными CHUI_DEBUG_* до запуска смоука:
    // человек выбирал их руками на каждый взгляд. Теперь это команды.
    if (cmd == QLatin1String("open")) {
        const QString hook = request.value(QStringLiteral("hook")).toString().trimmed();
        if (hook.isEmpty())
            return finish(failReply(
                QStringLiteral("нужен hook — функция QML корня (например, openApprovalsSheet)")));
        const QJsonArray args = request.value(QStringLiteral("args")).toArray();
        if (args.size() > 4)
            return finish(failReply(QStringLiteral("у хука не больше четырёх аргументов")));
        QMetaMethod method;
        QObject *root = rootWithHook(m_window, hook.toUtf8(), args.size(), &method);
        if (!root)
            return finish(failReply(QStringLiteral("хук %1 с %2 арг. не найден у корня QML")
                                        .arg(hook)
                                        .arg(args.size())));
        // Аргументы функций QML без объявленных типов — QVariant.
        QVariant values[4];
        for (int i = 0; i < args.size(); ++i)
            values[i] = args.at(i).toVariant();
        const QGenericArgument a0("QVariant", &values[0]);
        const QGenericArgument a1("QVariant", &values[1]);
        const QGenericArgument a2("QVariant", &values[2]);
        const QGenericArgument a3("QVariant", &values[3]);
        bool invoked = false;
        switch (args.size()) {
        case 0:
            invoked = method.invoke(root, Qt::DirectConnection);
            break;
        case 1:
            invoked = method.invoke(root, Qt::DirectConnection, a0);
            break;
        case 2:
            invoked = method.invoke(root, Qt::DirectConnection, a0, a1);
            break;
        case 3:
            invoked = method.invoke(root, Qt::DirectConnection, a0, a1, a2);
            break;
        default:
            invoked = method.invoke(root, Qt::DirectConnection, a0, a1, a2, a3);
            break;
        }
        if (!invoked)
            return finish(failReply(QStringLiteral("хук %1 не вызвался").arg(hook)));
        QTest::qWait(30);
        return finish(okReply(QJsonObject{{QStringLiteral("hook"), hook},
                                          {QStringLiteral("args"), args.size()}}));
    }

    if (cmd == QLatin1String("seed")) {
        const QString what = request.value(QStringLiteral("what")).toString().trimmed().toLower();
        if (what.isEmpty())
            return finish(failReply(QStringLiteral(
                "нужен what: feed | thread | approval | profile | message | tool | replies")));
        QObject *chat = chatOf(m_window, m_chat);
        if (!chat)
            return finish(failReply(
                QStringLiteral("ChatController не найден: нужен синглтон ChuiIde/ChatController")));
        if (what == QLatin1String("feed")) {
            const QString mode =
                request.value(QStringLiteral("mode")).toString(QStringLiteral("all"));
            if (!QMetaObject::invokeMethod(chat, "debugSeedFeed", Q_ARG(QString, mode)))
                return finish(failReply(QStringLiteral("debugSeedFeed не вызвался")));
            QTest::qWait(60);
            return finish(okReply(QJsonObject{{QStringLiteral("what"), what},
                                              {QStringLiteral("mode"), mode}}));
        }
        if (what == QLatin1String("thread")) {
            const QString id = request.value(QStringLiteral("id")).toString().trimmed();
            if (id.isEmpty())
                return finish(failReply(QStringLiteral("нужен id разговора")));
            QJsonObject meta = request.value(QStringLiteral("meta")).toObject();
            if (!request.contains(QStringLiteral("meta"))) {
                meta.insert(QStringLiteral("title"),
                            request.value(QStringLiteral("title")).toString(id));
                meta.insert(QStringLiteral("updated"),
                            QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
                meta.insert(QStringLiteral("tokens"),
                            request.value(QStringLiteral("tokens")).toInt(0));
            }
            const QJsonArray feed = request.value(QStringLiteral("feed")).toArray();
            bool seeded = false;
            if (!QMetaObject::invokeMethod(chat, "debugSeedThread", Q_RETURN_ARG(bool, seeded),
                                           Q_ARG(QString, id), Q_ARG(QJsonObject, meta),
                                           Q_ARG(QJsonArray, feed)))
                return finish(failReply(QStringLiteral("debugSeedThread не вызвался")));
            if (!seeded)
                return finish(failReply(
                    QStringLiteral("разговор «%1» не записался или не открылся").arg(id)));
            QTest::qWait(100);
            return finish(okReply(QJsonObject{{QStringLiteral("what"), what},
                                              {QStringLiteral("id"), id},
                                              {QStringLiteral("rows"), feed.size()}}));
        }
        if (what == QLatin1String("approval")) {
            const QString scope =
                request.value(QStringLiteral("scope")).toString(QStringLiteral("session"));
            const QString tool = request.value(QStringLiteral("tool")).toString();
            const QString kind =
                request.value(QStringLiteral("kind")).toString(QStringLiteral("tool"));
            const QString value = request.value(QStringLiteral("value")).toString();
            QString error;
            if (!QMetaObject::invokeMethod(chat, "addApprovalRule", Q_RETURN_ARG(QString, error),
                                           Q_ARG(QString, scope), Q_ARG(QString, tool),
                                           Q_ARG(QString, kind), Q_ARG(QString, value)))
                return finish(failReply(QStringLiteral("addApprovalRule не вызвался")));
            if (!error.isEmpty())
                return finish(failReply(error));
            QTest::qWait(30);
            return finish(okReply(QJsonObject{{QStringLiteral("what"), what},
                                              {QStringLiteral("scope"), scope},
                                              {QStringLiteral("tool"), tool}}));
        }
        // Профиль провайдера: ключ, база и модель под именем — то же, что
        // человек делает полями раздела AI и кнопкой «Сохранить профиль».
        // Без этого живой взгляд на список профилей требовал бы сети и
        // ручного набора каждого поля.
        if (what == QLatin1String("profile")) {
            const QString name = request.value(QStringLiteral("name")).toString().trimmed();
            if (name.isEmpty())
                return finish(failReply(QStringLiteral("для seed=profile нужен name")));
            const QString key =
                request.value(QStringLiteral("key")).toString(chat->property("apiKey").toString());
            const QString base = request.value(QStringLiteral("base"))
                                     .toString(chat->property("baseUrl").toString());
            const QString model = request.value(QStringLiteral("model"))
                                      .toString(chat->property("modelName").toString());
            if (!QMetaObject::invokeMethod(chat, "applySettings", Q_ARG(QString, key),
                                           Q_ARG(QString, base), Q_ARG(QString, model),
                                           Q_ARG(int, chat->property("maxTokens").toInt()),
                                           Q_ARG(double, chat->property("temperature").toDouble())))
                return finish(failReply(QStringLiteral("applySettings не вызвался")));
            if (!QMetaObject::invokeMethod(chat, "saveProfile", Q_ARG(QString, name)))
                return finish(failReply(QStringLiteral("saveProfile не вызвался")));
            QTest::qWait(30);
            return finish(okReply(QJsonObject{{QStringLiteral("what"), what},
                                              {QStringLiteral("name"), name},
                                              {QStringLiteral("base"), base}}));
        }

        if (what == QLatin1String("message")) {
            const QString kind =
                request.value(QStringLiteral("kind")).toString(QStringLiteral("assistant"));
            const QString text = request.value(QStringLiteral("text")).toString();
            int row = -1;
            if (!QMetaObject::invokeMethod(chat, "debugAppend", Q_RETURN_ARG(int, row),
                                           Q_ARG(QString, kind), Q_ARG(QString, text)))
                return finish(failReply(QStringLiteral("debugAppend не вызвался")));
            QTest::qWait(30);
            return finish(okReply(QJsonObject{{QStringLiteral("row"), row}}));
        }
        if (what == QLatin1String("tool")) {
            const QString name = request.value(QStringLiteral("name")).toString();
            if (name.isEmpty())
                return finish(failReply(QStringLiteral("нужен name инструмента")));
            int row = -1;
            if (!QMetaObject::invokeMethod(
                    chat, "debugToolResult", Q_RETURN_ARG(int, row), Q_ARG(QString, name),
                    Q_ARG(QString, request.value(QStringLiteral("output")).toString()),
                    Q_ARG(int, request.value(QStringLiteral("ms")).toInt(0)),
                    Q_ARG(bool, request.value(QStringLiteral("ok")).toBool(true))))
                return finish(failReply(QStringLiteral("debugToolResult не вызвался")));
            QTest::qWait(30);
            return finish(okReply(QJsonObject{{QStringLiteral("row"), row}}));
        }
        if (what == QLatin1String("replies")) {
            QStringList bodies;
            for (const QJsonValue &value : request.value(QStringLiteral("bodies")).toArray())
                bodies.append(value.toString());
            if (!QMetaObject::invokeMethod(chat, "debugScriptReplies", Q_ARG(QStringList, bodies)))
                return finish(failReply(QStringLiteral("debugScriptReplies не вызвался")));
            return finish(okReply(QJsonObject{{QStringLiteral("what"), what},
                                              {QStringLiteral("replies"), bodies.size()}}));
        }
        return finish(failReply(QStringLiteral("неизвестный seed what: %1").arg(what)));
    }

    if (cmd == QLatin1String("chat")) {
        const QString text = request.value(QStringLiteral("text")).toString();
        if (text.isEmpty())
            return finish(failReply(QStringLiteral("нужен text")));
        QObject *chat = chatOf(m_window, m_chat);
        if (!chat)
            return finish(failReply(
                QStringLiteral("ChatController не найден: нужен синглтон ChuiIde/ChatController")));
        const QString fake = request.value(QStringLiteral("fake")).toString().trimmed().toLower();
        QStringList replies;
        if (!fake.isEmpty() && fake != QLatin1String("none")) {
            // Подмена ответа модели: без неё шаг инструмента и карточка
            // подтверждения требуют сети, которой у смоука нет.
            if (request.contains(QStringLiteral("access")))
                chat->setProperty("access", request.value(QStringLiteral("access")).toString());
            if (request.contains(QStringLiteral("mode")))
                chat->setProperty("mode", request.value(QStringLiteral("mode")).toString());
            if (fake == QLatin1String("approval") && !request.contains(QStringLiteral("access")))
                chat->setProperty("access", QStringLiteral("confirm"));
            // Без ключа и базы вопрос не уходит вовсе (isConfigured): подмене
            // сети ключ не нужен, но проверку надо пройти.
            if (!chat->property("configured").toBool())
                QMetaObject::invokeMethod(chat, "applySettings",
                                          Q_ARG(QString, QStringLiteral("driver-key")),
                                          Q_ARG(QString, QStringLiteral("http://127.0.0.1:9")),
                                          Q_ARG(QString, QStringLiteral("driver-model")),
                                          Q_ARG(int, 0), Q_ARG(double, -1));
            const QString answer =
                request.value(QStringLiteral("answer")).toString(QStringLiteral("готово"));
            if (fake == QLatin1String("text")) {
                replies << completionBody(answer);
            } else if (fake == QLatin1String("approval") || fake == QLatin1String("tool")) {
                const QString tool = request.value(QStringLiteral("tool")).toString(
                    fake == QLatin1String("approval") ? QStringLiteral("run_command")
                                                       : QString());
                if (tool.isEmpty())
                    return finish(failReply(QStringLiteral("для fake=tool нужен tool")));
                QJsonObject arguments = request.value(QStringLiteral("arguments")).toObject();
                if (arguments.isEmpty() && tool == QLatin1String("run_command"))
                    arguments.insert(QStringLiteral("command"),
                                     request.value(QStringLiteral("command"))
                                         .toString(QStringLiteral("echo chui")));
                replies << completionBody(
                               QString(),
                               QJsonArray{callObject(QStringLiteral("call_driver"), tool, arguments)})
                        << completionBody(answer);
            } else {
                return finish(failReply(
                    QStringLiteral("неизвестный fake: %1 (text | approval | tool | none)").arg(fake)));
            }
            if (!QMetaObject::invokeMethod(chat, "debugScriptReplies", Q_ARG(QStringList, replies)))
                return finish(failReply(QStringLiteral("debugScriptReplies не вызвался")));
        }
        // Вопрос — тем же путём, что у человека: поле композера и submit()
        // панели. Панели нет (или via=send) — прямой send() модели.
        QString via = QStringLiteral("send");
        QObject *input = request.value(QStringLiteral("via")).toString() == QLatin1String("send")
                             ? nullptr
                             : m_window->findChild<QObject *>(QStringLiteral("chatInput"));
        if (input) {
            input->setProperty("text", text);
            for (QObject *object = input->parent(); object; object = object->parent()) {
                if (object->metaObject()->indexOfMethod("submit()") < 0)
                    continue;
                if (QMetaObject::invokeMethod(object, "submit"))
                    via = QStringLiteral("composer");
                break;
            }
        }
        if (via == QLatin1String("send")
            && !QMetaObject::invokeMethod(chat, "send", Q_ARG(QString, text),
                                          Q_ARG(QString, QString()), Q_ARG(QString, QString())))
            return finish(failReply(
                QStringLiteral("ни submit() композера, ни send() модели не сработали")));
        QTest::qWait(60);
        return finish(okReply(QJsonObject{{QStringLiteral("text"), text},
                                          {QStringLiteral("via"), via},
                                          {QStringLiteral("fake"), fake},
                                          {QStringLiteral("replies"), replies.size()}}));
    }

    // ── Осмотр ──────────────────────────────────────────────────────────────
    if (cmd == QLatin1String("expect")) {
        const QString name = request.value(QStringLiteral("name")).toString();
        if (name.isEmpty())
            return finish(failReply(QStringLiteral("нужен name")));
        Condition condition;
        QString error;
        if (!conditionFrom(request, &condition, &error))
            return finish(failReply(error));
        render();
        QTest::qWait(30);
        QString actual;
        QString why;
        if (!evaluate(m_window, name, condition, &actual, &why))
            return finish(failReply(QStringLiteral("expect %1: %2").arg(name, why)));
        return finish(okReply(QJsonObject{{QStringLiteral("name"), name},
                                          {QStringLiteral("actual"), actual}}));
    }

    if (cmd == QLatin1String("dump")) {
        render();
        QTest::qWait(30);
        QJsonArray items;
        for (QQuickItem *item : allItems(m_window)) {
            if (!item->objectName().isEmpty())
                items.append(itemInfo(item));
        }
        // Попапы: objectName стоит на QQuickPopup вне дерева элементов, а
        // видимая часть — его contentItem. Без этого «лист открыт» по dump не
        // прочитать: имя листа в дереве не встречается ни разу.
        for (QObject *object : m_window->findChildren<QObject *>()) {
            if (qobject_cast<QQuickItem *>(object) || object->objectName().isEmpty())
                continue;
            if (!QString::fromLatin1(object->metaObject()->className())
                     .contains(QLatin1String("Popup")))
                continue;
            auto *content =
                object->property("contentItem").value<QQuickItem *>();
            QJsonObject info{
                {QStringLiteral("name"), object->objectName()},
                {QStringLiteral("type"), QString::fromLatin1(object->metaObject()->className())},
                {QStringLiteral("visible"), object->property("visible").toBool()},
                {QStringLiteral("z"), content ? content->z() : 0.0},
            };
            if (content) {
                const QRectF rect = UiProbe::sceneRect(content);
                info.insert(QStringLiteral("x"), rect.x());
                info.insert(QStringLiteral("y"), rect.y());
                info.insert(QStringLiteral("w"), rect.width());
                info.insert(QStringLiteral("h"), rect.height());
            }
            items.append(info);
        }
        return finish(okReply(items));
    }

    if (cmd == QLatin1String("find")) {
        const QString needle = request.value(QStringLiteral("text")).toString();
        if (needle.isEmpty())
            return finish(failReply(QStringLiteral("нужен text")));
        const Qt::CaseSensitivity sensitivity = request.value(QStringLiteral("caseSensitive")).toBool()
            ? Qt::CaseSensitive
            : Qt::CaseInsensitive;
        // visible — только то, что видит человек: строка скрытая вёрсткой
        // (например, «свои настройки» в списке профилей) в дереве есть, но
        // на экране её нет, и путать одно с другим нельзя.
        const bool visibleOnly = request.contains(QStringLiteral("visible")) &&
                                 request.value(QStringLiteral("visible")).toBool(true);
        render();
        QTest::qWait(30);
        QJsonArray found;
        for (QQuickItem *item : allItems(m_window)) {
            const QVariant text = item->property("text");
            if (!text.isValid() || !text.toString().contains(needle, sensitivity))
                continue;
            if (visibleOnly && !item->isVisible())
                continue;
            QJsonObject info = itemInfo(item);
            info.insert(QStringLiteral("name"),
                        item->objectName().isEmpty()
                            ? QString::fromLatin1(item->metaObject()->className())
                            : item->objectName());
            found.append(info);
        }
        // min — сколько совпадений обязательно: в сценарии так говорится «лист
        // открылся, заголовок на экране», а не только «поиск отработал».
        const int min = request.value(QStringLiteral("min")).toInt(0);
        if (found.size() < min)
            return finish(failReply(QStringLiteral("find «%1»: нашлось %2, нужно не меньше %3")
                                        .arg(needle)
                                        .arg(found.size())
                                        .arg(min)));
        // max — сколько совпадений допустимо: так говорится «этой надписи в
        // сцене нет» (скрытая строка не рисуется) или «она одна».
        if (request.contains(QStringLiteral("max"))) {
            const int max = request.value(QStringLiteral("max")).toInt(0);
            if (found.size() > max) {
                QStringList names;
                for (const QJsonValue &value : found)
                    names << value.toObject().value(QStringLiteral("name")).toString();
                return finish(failReply(QStringLiteral("find «%1»: нашлось %2, допустимо %3: %4")
                                            .arg(needle)
                                            .arg(found.size())
                                            .arg(max)
                                            .arg(names.join(QStringLiteral(", ")))));
            }
        }
        return finish(okReply(found));
    }

    if (cmd == QLatin1String("overlaps")) {
        render();
        QTest::qWait(30);
        QList<QQuickItem *> items;
        const QStringList names = namesFrom(request);
        if (names.isEmpty()) {
            for (QQuickItem *item : allItems(m_window)) {
                if (!item->objectName().isEmpty() && item->isVisible())
                    items.append(item);
            }
        } else {
            for (const QString &name : names) {
                const Target target = resolveTarget(m_window, name);
                if (target.item)
                    items.append(target.item);
            }
        }
        QJsonArray overlaps;
        for (int i = 0; i < items.size(); ++i) {
            for (int j = i + 1; j < items.size(); ++j) {
                QQuickItem *a = items.at(i);
                QQuickItem *b = items.at(j);
                if (a == b || !a->isVisible() || !b->isVisible())
                    continue;
                if (a->width() < 1.0 || b->width() < 1.0)
                    continue;
                if (isAncestorOf(a, b) || isAncestorOf(b, a))
                    continue;
                const QRectF overlap =
                    UiProbe::sceneRect(a).intersected(UiProbe::sceneRect(b));
                if (overlap.width() <= 1.0 || overlap.height() <= 1.0)
                    continue;
                overlaps.append(QJsonObject{
                    {QStringLiteral("a"), a->objectName()},
                    {QStringLiteral("b"), b->objectName()},
                    {QStringLiteral("x"), overlap.x()},
                    {QStringLiteral("y"), overlap.y()},
                    {QStringLiteral("w"), overlap.width()},
                    {QStringLiteral("h"), overlap.height()}});
            }
        }
        // max — сколько пересечений допустимо. Сценарий так говорит «эти
        // элементы не наезжают», и шаг падает сам, а не оставляет вывод
        // человеку: иначе проверка вида не отличает норму от дефекта.
        if (request.contains(QStringLiteral("max"))) {
            const int max = request.value(QStringLiteral("max")).toInt(0);
            if (overlaps.size() > max) {
                QStringList pairs;
                for (const QJsonValue &value : overlaps) {
                    const QJsonObject pair = value.toObject();
                    pairs << QStringLiteral("%1 × %2").arg(
                        pair.value(QStringLiteral("a")).toString(),
                        pair.value(QStringLiteral("b")).toString());
                }
                return finish(failReply(QStringLiteral("пересечений %1, допустимо %2: %3")
                                            .arg(overlaps.size())
                                            .arg(max)
                                            .arg(pairs.join(QStringLiteral(", ")))));
            }
        }
        return finish(okReply(overlaps));
    }

    if (cmd == QLatin1String("fits")) {
        render();
        QTest::qWait(30);
        QList<QQuickItem *> items;
        const QStringList names = namesFrom(request);
        if (names.isEmpty()) {
            items = allItems(m_window);
        } else {
            for (const QString &name : names) {
                const Target target = resolveTarget(m_window, name);
                if (target.item)
                    items.append(target.item);
            }
        }
        QJsonArray overflowed;
        for (QQuickItem *item : items) {
            const QVariant text = item->property("text");
            if (!text.isValid() || text.toString().isEmpty())
                continue;
            const qreal need = item->implicitWidth();
            const qreal have = item->width();
            if (need <= have + 1.0)
                continue;
            // Обрезка и перенос — намеренное поведение, а не дефект вёрстки:
            // отдаём флагами, чтобы клиент сам решал, считать ли это бедой.
            const bool elided = UiProbe::textElided(item);
            const bool wrapped =
                item->property("wrapMode").isValid() && item->property("wrapMode").toInt() != 0;
            overflowed.append(QJsonObject{
                {QStringLiteral("name"), item->objectName().isEmpty()
                                             ? QString::fromLatin1(item->metaObject()->className())
                                             : item->objectName()},
                {QStringLiteral("type"), QString::fromLatin1(item->metaObject()->className())},
                {QStringLiteral("text"), text.toString()},
                {QStringLiteral("need"), need},
                {QStringLiteral("have"), have},
                {QStringLiteral("elided"), elided},
                {QStringLiteral("wrapped"), wrapped}});
        }
        // max — сколько текстов шире своей ширины допустимо считать бедой:
        // обрезанный (elide) и перенесённый (wrap) — намеренное поведение,
        // беда — текст, который просто не влез. Как и у overlaps, с max шаг
        // падает сам.
        if (request.contains(QStringLiteral("max"))) {
            const int max = request.value(QStringLiteral("max")).toInt(0);
            QStringList bad;
            for (const QJsonValue &value : overflowed) {
                const QJsonObject item = value.toObject();
                if (item.value(QStringLiteral("elided")).toBool() ||
                    item.value(QStringLiteral("wrapped")).toBool())
                    continue;
                bad << QStringLiteral("%1: «%2» нужно %3, есть %4")
                           .arg(item.value(QStringLiteral("name")).toString(),
                                item.value(QStringLiteral("text")).toString())
                           .arg(item.value(QStringLiteral("need")).toDouble())
                           .arg(item.value(QStringLiteral("have")).toDouble());
            }
            if (bad.size() > max)
                return finish(failReply(QStringLiteral("не влезло %1, допустимо %2: %3")
                                            .arg(bad.size())
                                            .arg(max)
                                            .arg(bad.join(QStringLiteral("; ")))));
        }
        return finish(okReply(overflowed));
    }

    if (cmd == QLatin1String("inspect")) {
        render();
        QTest::qWait(60);
        const int defects = UiProbe::inspect(m_window, namesFrom(request), "DRIVER");
        // max — допустимое число дефектов вёрстки; без него inspect только
        // рассказывает, с ним — шаг сценария падает на первом же дефекте.
        if (request.contains(QStringLiteral("max"))) {
            const int max = request.value(QStringLiteral("max")).toInt(0);
            if (defects > max)
                return finish(failReply(
                    QStringLiteral("дефектов вёрстки %1, допустимо %2").arg(defects).arg(max)));
        }
        return finish(okReply(QJsonObject{{QStringLiteral("defects"), defects}}));
    }

    if (cmd == QLatin1String("shot")) {
        const QString path = request.value(QStringLiteral("path")).toString();
        if (path.isEmpty())
            return finish(failReply(QStringLiteral("нужен path")));
        QDir().mkpath(QFileInfo(path).absolutePath());
        QImage image = m_window->grabWindow();
        if (image.isNull())
            return finish(failReply(QStringLiteral("окно не отдало кадр")));
        int x = 0;
        int y = 0;
        // name — снимок одного элемента: Canvas-текст (значок, пилюля) из
        // дерева не читается, а OCR'у нужен он один, без соседей.
        const QString name = request.value(QStringLiteral("name")).toString();
        if (!name.isEmpty()) {
            const Target target = resolveTarget(m_window, name);
            if (!target.item)
                return finish(failReply(QStringLiteral("«%1» не найден в сцене").arg(name)));
            if (!target.item->isVisible())
                return finish(failReply(QStringLiteral("«%1» не виден").arg(name)));
            const QRectF rect = UiProbe::sceneRect(target.item);
            // Прямоугольник элемента — в координатах окна, а кадр может быть
            // в другом масштабе (devicePixelRatio): режем по пикселям кадра.
            const qreal scaleX =
                m_window->width() > 0 ? qreal(image.width()) / m_window->width() : 1.0;
            const qreal scaleY =
                m_window->height() > 0 ? qreal(image.height()) / m_window->height() : 1.0;
            const int pad = qMax(0, request.value(QStringLiteral("pad")).toInt(0));
            const QRect crop(qRound(rect.x() * scaleX) - pad, qRound(rect.y() * scaleY) - pad,
                             qRound(rect.width() * scaleX) + 2 * pad,
                             qRound(rect.height() * scaleY) + 2 * pad);
            const QRect inside = crop.intersected(image.rect());
            if (inside.width() < 1 || inside.height() < 1)
                return finish(failReply(QStringLiteral("«%1» вне кадра").arg(name)));
            x = inside.x();
            y = inside.y();
            image = image.copy(inside);
        }
        if (!image.save(path))
            return finish(failReply(QStringLiteral("PNG не записался: %1").arg(path)));
        return finish(okReply(QJsonObject{{QStringLiteral("path"), path},
                                          {QStringLiteral("width"), image.width()},
                                          {QStringLiteral("height"), image.height()},
                                          {QStringLiteral("x"), x},
                                          {QStringLiteral("y"), y}}));
    }

    return finish(failReply(QStringLiteral("неизвестная команда: %1").arg(cmd)));
}
