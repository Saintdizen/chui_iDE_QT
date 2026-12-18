// Лента чата снизу вверх: перевёрнутая модель контроллера (ChatFeedModel).
// Проверяется без QML: строки, роли, вставка/удаление в хвост и в середину,
// точечное dataChanged и настоящий номер записи ролью sourceRow.

#include "TestCommon.h"
#include "TestSupport.h"

#include "ai/ChatFeedModel.h"

using namespace test_support;

namespace {

// Минимальная модель-источник: три роли и никакой вёрстки. Вставка и удаление
// дёргаются руками, чтобы проверить переупаковку сигналов в прокси.
class MiniFeedModel : public QAbstractListModel
{
public:
    enum { KindRole = Qt::UserRole + 1, TextRole, PendingRole };

    explicit MiniFeedModel(QObject *parent = nullptr)
        : QAbstractListModel(parent)
    {
    }

    struct Entry {
        QString kind;
        QString text;
        bool pending = false;
    };

    int rowCount(const QModelIndex &parent = QModelIndex()) const override
    {
        return parent.isValid() ? 0 : m_rows.size();
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size())
            return {};
        const Entry &entry = m_rows[index.row()];
        switch (role) {
        case KindRole:
            return entry.kind;
        case TextRole:
            return entry.text;
        case PendingRole:
            return entry.pending;
        default:
            return {};
        }
    }

    QHash<int, QByteArray> roleNames() const override
    {
        return {
            {KindRole, QByteArrayLiteral("kind")},
            {TextRole, QByteArrayLiteral("text")},
            {PendingRole, QByteArrayLiteral("pending")},
        };
    }

    void append(const QString &kind, const QString &text)
    {
        beginInsertRows({}, m_rows.size(), m_rows.size());
        m_rows.append({kind, text, false});
        endInsertRows();
    }

    void insertAt(int row, const QString &kind, const QString &text)
    {
        beginInsertRows({}, row, row);
        m_rows.insert(row, {kind, text, false});
        endInsertRows();
    }

    void removeAt(int row)
    {
        beginRemoveRows({}, row, row);
        m_rows.removeAt(row);
        endRemoveRows();
    }

    void setText(int row, const QString &text)
    {
        m_rows[row].text = text;
        const QModelIndex index_ = index(row, 0);
        emit dataChanged(index_, index_, {TextRole});
    }

    void clear()
    {
        beginResetModel();
        m_rows.clear();
        endResetModel();
    }

private:
    QList<Entry> m_rows;
};

} // namespace

class TestChatFeedModel : public QObject
{
    Q_OBJECT

private slots:
    void reversesRowsAndKeepsSourceRow();
    void appendLandsAtTheBeginning();
    void insertInMiddleMapsBackwards();
    void removeMapsBackwards();
    void dataChangedIsCountedFromTheEnd();
    void resetFollowsSource();
    void toolRunBecomesOneStep();
    void stepGrowsInPlace();
    void textRowBreaksToolRun();
    void removingCallShrinksStep();
    void insertInsideToolRunSplitsStep();
    void dataChangedReachesTheStep();
};

void TestChatFeedModel::reversesRowsAndKeepsSourceRow()
{
    MiniFeedModel source;
    source.append(QStringLiteral("user"), QStringLiteral("первый"));
    source.append(QStringLiteral("assistant"), QStringLiteral("второй"));
    source.append(QStringLiteral("tool"), QStringLiteral("третий"));

    ChatFeedModel feed;
    feed.setSource(&source);

    QCOMPARE(feed.rowCount(), 3);
    // Строка 0 ленты — последняя запись контроллера.
    QCOMPARE(feed.data(feed.index(0, 0), MiniFeedModel::TextRole).toString(),
             QStringLiteral("третий"));
    QCOMPARE(feed.data(feed.index(2, 0), MiniFeedModel::TextRole).toString(),
             QStringLiteral("первый"));
    // Роль sourceRow — настоящий номер записи у контроллера.
    QCOMPARE(feed.data(feed.index(0, 0), ChatFeedModel::SourceRowRole).toInt(), 2);
    QCOMPARE(feed.data(feed.index(2, 0), ChatFeedModel::SourceRowRole).toInt(), 0);
    // Роли источника прокси отдаёт как есть.
    const QHash<int, QByteArray> roles = feed.roleNames();
    QVERIFY(roles.values().contains(QByteArrayLiteral("text")));
    QVERIFY(roles.values().contains(QByteArrayLiteral("kind")));
    QVERIFY(roles.values().contains(QByteArrayLiteral("sourceRow")));
}

void TestChatFeedModel::appendLandsAtTheBeginning()
{
    MiniFeedModel source;
    source.append(QStringLiteral("user"), QStringLiteral("первый"));
    source.append(QStringLiteral("assistant"), QStringLiteral("второй"));

    ChatFeedModel feed;
    feed.setSource(&source);

    // Сигнал вставки приходит на начало ленты, а не в хвост: так ListView с
    // BottomToTop видит новую запись у нижней кромки.
    QSignalSpy aboutToInsert(&feed, &QAbstractItemModel::rowsAboutToBeInserted);
    source.append(QStringLiteral("user"), QStringLiteral("третий"));

    QCOMPARE(aboutToInsert.count(), 1);
    QCOMPARE(aboutToInsert.first().at(1).toInt(), 0);
    QCOMPARE(aboutToInsert.first().at(2).toInt(), 0);
    QCOMPARE(feed.rowCount(), 3);
    QCOMPARE(feed.data(feed.index(0, 0), ChatFeedModel::SourceRowRole).toInt(), 2);
    QCOMPARE(feed.data(feed.index(1, 0), ChatFeedModel::SourceRowRole).toInt(), 1);
}

void TestChatFeedModel::insertInMiddleMapsBackwards()
{
    MiniFeedModel source;
    source.append(QStringLiteral("user"), QStringLiteral("первый"));
    source.append(QStringLiteral("assistant"), QStringLiteral("второй"));

    ChatFeedModel feed;
    feed.setSource(&source);

    QSignalSpy aboutToInsert(&feed, &QAbstractItemModel::rowsAboutToBeInserted);
    source.insertAt(1, QStringLiteral("notice"), QStringLiteral("вставка"));

    // Вставка в середину источника — строка 1 из трёх (после вставки) в ленте:
    // 3 - 1 - 1 = 1.
    QCOMPARE(aboutToInsert.count(), 1);
    QCOMPARE(aboutToInsert.first().at(1).toInt(), 1);
    QCOMPARE(aboutToInsert.first().at(2).toInt(), 1);
    QCOMPARE(feed.data(feed.index(1, 0), ChatFeedModel::SourceRowRole).toInt(), 1);
    QCOMPARE(feed.data(feed.index(1, 0), MiniFeedModel::TextRole).toString(),
             QStringLiteral("вставка"));
    // Соседи не потерялись.
    QCOMPARE(feed.data(feed.index(0, 0), ChatFeedModel::SourceRowRole).toInt(), 2);
    QCOMPARE(feed.data(feed.index(2, 0), ChatFeedModel::SourceRowRole).toInt(), 0);
}

void TestChatFeedModel::removeMapsBackwards()
{
    MiniFeedModel source;
    source.append(QStringLiteral("user"), QStringLiteral("первый"));
    source.append(QStringLiteral("assistant"), QStringLiteral("второй"));
    source.append(QStringLiteral("tool"), QStringLiteral("третий"));

    ChatFeedModel feed;
    feed.setSource(&source);

    QSignalSpy aboutToRemove(&feed, &QAbstractItemModel::rowsAboutToBeRemoved);
    source.removeAt(2); // последняя запись контроллера

    // В ленте она же — нулевая строка.
    QCOMPARE(aboutToRemove.count(), 1);
    QCOMPARE(aboutToRemove.first().at(1).toInt(), 0);
    QCOMPARE(aboutToRemove.first().at(2).toInt(), 0);
    QCOMPARE(feed.rowCount(), 2);
    QCOMPARE(feed.data(feed.index(0, 0), ChatFeedModel::SourceRowRole).toInt(), 1);
}

void TestChatFeedModel::dataChangedIsCountedFromTheEnd()
{
    MiniFeedModel source;
    source.append(QStringLiteral("user"), QStringLiteral("первый"));
    source.append(QStringLiteral("assistant"), QStringLiteral("второй"));
    source.append(QStringLiteral("assistant"), QStringLiteral("третий"));

    ChatFeedModel feed;
    feed.setSource(&source);

    QSignalSpy changed(&feed, &QAbstractItemModel::dataChanged);
    source.setText(2, QStringLiteral("стрим"));

    QCOMPARE(changed.count(), 1);
    const QModelIndex top = changed.first().at(0).value<QModelIndex>();
    const QModelIndex bottom = changed.first().at(1).value<QModelIndex>();
    QCOMPARE(top.row(), 0);
    QCOMPARE(bottom.row(), 0);
    QCOMPARE(feed.data(feed.index(0, 0), MiniFeedModel::TextRole).toString(),
             QStringLiteral("стрим"));
}

void TestChatFeedModel::resetFollowsSource()
{
    MiniFeedModel source;
    source.append(QStringLiteral("user"), QStringLiteral("первый"));

    ChatFeedModel feed;
    feed.setSource(&source);

    QSignalSpy aboutToReset(&feed, &QAbstractItemModel::modelAboutToBeReset);
    source.clear();

    QCOMPARE(aboutToReset.count(), 1);
    QCOMPARE(feed.rowCount(), 0);
}

// Вызовы инструмента подряд — один шаг ленты: одной строкой в ListView
// (иначе лестница состояла бы из отдельных карточек), а сами вызовы — в его
// модели (роль stepModel).
void TestChatFeedModel::toolRunBecomesOneStep()
{
    MiniFeedModel source;
    source.append(QStringLiteral("user"), QStringLiteral("прочитай"));
    source.append(QStringLiteral("tool"), QStringLiteral("a.txt"));
    source.append(QStringLiteral("tool"), QStringLiteral("b.txt"));
    source.append(QStringLiteral("tool"), QStringLiteral("c.txt"));

    ChatFeedModel feed;
    feed.setSource(&source);

    QCOMPARE(feed.rowCount(), 2);
    QCOMPARE(feed.data(feed.index(0, 0), MiniFeedModel::KindRole).toString(),
             QStringLiteral("tool"));
    QCOMPARE(feed.data(feed.index(0, 0), ChatFeedModel::StepCountRole).toInt(), 3);
    // Номер строки у шага — его самая свежая запись, как у одиночной строки:
    // на sourceRow завязаны поиск и откат правок.
    QCOMPARE(feed.data(feed.index(0, 0), ChatFeedModel::SourceRowRole).toInt(), 3);
    QCOMPARE(feed.data(feed.index(0, 0), ChatFeedModel::StepRowsRole).toList(),
             QVariantList({1, 2, 3}));
    QCOMPARE(feed.data(feed.index(1, 0), ChatFeedModel::StepCountRole).toInt(), 1);

    auto *step = qobject_cast<ChatFeedStepModel *>(
        feed.data(feed.index(0, 0), ChatFeedModel::StepModelRole).value<QObject *>());
    QVERIFY(step);
    // Внутри шага — порядок вызова, старые сверху: так его рисует лестница.
    QCOMPARE(step->rowCount(), 3);
    QCOMPARE(step->data(step->index(0, 0), MiniFeedModel::TextRole).toString(),
             QStringLiteral("a.txt"));
    QCOMPARE(step->data(step->index(2, 0), MiniFeedModel::TextRole).toString(),
             QStringLiteral("c.txt"));
    QCOMPARE(step->data(step->index(2, 0), ChatFeedStepModel::SourceRowRole).toInt(), 3);

    // Строка ленты по номеру записи контроллера — для прокрутки к найденному.
    QCOMPARE(feed.rowOfSourceRow(2), 0);
    QCOMPARE(feed.rowOfSourceRow(0), 1);
    QCOMPARE(feed.rowOfSourceRow(9), -1);
}

void TestChatFeedModel::stepGrowsInPlace()
{
    MiniFeedModel source;
    source.append(QStringLiteral("tool"), QStringLiteral("a.txt"));

    ChatFeedModel feed;
    feed.setSource(&source);

    auto *step = qobject_cast<ChatFeedStepModel *>(
        feed.data(feed.index(0, 0), ChatFeedModel::StepModelRole).value<QObject *>());
    QVERIFY(step);

    QSignalSpy removed(&feed, &QAbstractItemModel::rowsRemoved);
    QSignalSpy inserted(&feed, &QAbstractItemModel::rowsInserted);
    QSignalSpy childInserted(step, &QAbstractItemModel::rowsInserted);

    source.append(QStringLiteral("tool"), QStringLiteral("b.txt"));

    // Шаг тот же самый: лента не пересоздавала строку — иначе лестница мигала
    // бы на каждом вызове инструмента, — вызов просто дописался в неё.
    QCOMPARE(removed.count(), 0);
    QCOMPARE(inserted.count(), 0);
    QCOMPARE(feed.rowCount(), 1);
    QCOMPARE(feed.data(feed.index(0, 0), ChatFeedModel::StepCountRole).toInt(), 2);
    QCOMPARE(step->rowCount(), 2);
    QCOMPARE(childInserted.count(), 1);
    QCOMPARE(step->data(step->index(1, 0), MiniFeedModel::TextRole).toString(),
             QStringLiteral("b.txt"));
}

void TestChatFeedModel::textRowBreaksToolRun()
{
    MiniFeedModel source;
    source.append(QStringLiteral("tool"), QStringLiteral("a.txt"));
    source.append(QStringLiteral("assistant"), QStringLiteral("так"));
    source.append(QStringLiteral("tool"), QStringLiteral("b.txt"));

    ChatFeedModel feed;
    feed.setSource(&source);

    // Между вызовами вклинилась реплика — это уже три строки, а не шаг.
    QCOMPARE(feed.rowCount(), 3);
    for (int row = 0; row < feed.rowCount(); ++row)
        QCOMPARE(feed.data(feed.index(row, 0), ChatFeedModel::StepCountRole).toInt(), 1);
}

void TestChatFeedModel::removingCallShrinksStep()
{
    MiniFeedModel source;
    source.append(QStringLiteral("user"), QStringLiteral("прочитай"));
    source.append(QStringLiteral("tool"), QStringLiteral("a.txt"));
    source.append(QStringLiteral("tool"), QStringLiteral("b.txt"));

    ChatFeedModel feed;
    feed.setSource(&source);
    QCOMPARE(feed.rowCount(), 2);

    auto *step = qobject_cast<ChatFeedStepModel *>(
        feed.data(feed.index(0, 0), ChatFeedModel::StepModelRole).value<QObject *>());
    QVERIFY(step);

    QSignalSpy inserted(&feed, &QAbstractItemModel::rowsInserted);
    QSignalSpy removed(&feed, &QAbstractItemModel::rowsRemoved);

    source.removeAt(2);

    // Строка ленты осталась на месте — у шага стало на вызов меньше.
    QCOMPARE(inserted.count(), 0);
    QCOMPARE(removed.count(), 0);
    QCOMPARE(feed.rowCount(), 2);
    QCOMPARE(feed.data(feed.index(0, 0), ChatFeedModel::StepCountRole).toInt(), 1);
    QCOMPARE(feed.data(feed.index(0, 0), ChatFeedModel::SourceRowRole).toInt(), 1);
    QCOMPARE(step->rowCount(), 1);
    QCOMPARE(step->data(step->index(0, 0), MiniFeedModel::TextRole).toString(),
             QStringLiteral("a.txt"));
}

void TestChatFeedModel::insertInsideToolRunSplitsStep()
{
    MiniFeedModel source;
    source.append(QStringLiteral("tool"), QStringLiteral("a.txt"));
    source.append(QStringLiteral("tool"), QStringLiteral("b.txt"));

    ChatFeedModel feed;
    feed.setSource(&source);
    QCOMPARE(feed.rowCount(), 1);

    // Вставка в середину пачки разрывает её: шаг приходится собрать заново.
    source.insertAt(1, QStringLiteral("assistant"), QStringLiteral("так"));

    QCOMPARE(feed.rowCount(), 3);
    QCOMPARE(feed.data(feed.index(0, 0), MiniFeedModel::TextRole).toString(),
             QStringLiteral("b.txt"));
    QCOMPARE(feed.data(feed.index(1, 0), MiniFeedModel::KindRole).toString(),
             QStringLiteral("assistant"));
    QCOMPARE(feed.data(feed.index(2, 0), MiniFeedModel::TextRole).toString(),
             QStringLiteral("a.txt"));
    QCOMPARE(feed.data(feed.index(0, 0), ChatFeedModel::StepCountRole).toInt(), 1);
}

void TestChatFeedModel::dataChangedReachesTheStep()
{
    MiniFeedModel source;
    source.append(QStringLiteral("tool"), QStringLiteral("a.txt"));
    source.append(QStringLiteral("tool"), QStringLiteral("b.txt"));

    ChatFeedModel feed;
    feed.setSource(&source);

    auto *step = qobject_cast<ChatFeedStepModel *>(
        feed.data(feed.index(0, 0), ChatFeedModel::StepModelRole).value<QObject *>());
    QVERIFY(step);

    QSignalSpy stepChanged(step, &QAbstractItemModel::dataChanged);
    QSignalSpy feedChanged(&feed, &QAbstractItemModel::dataChanged);

    // Строка внутри шага — шаг обязан перечитать свою лестницу.
    source.setText(0, QStringLiteral("a.txt!"));
    QCOMPARE(stepChanged.count(), 1);
    QCOMPARE(stepChanged.first().at(0).value<QModelIndex>().row(), 0);
    // Самая свежая строка шага не менялась — строка ленты молчит.
    QCOMPARE(feedChanged.count(), 0);

    source.setText(1, QStringLiteral("b.txt!"));
    QCOMPARE(feedChanged.count(), 1);
}

namespace test_support {

int runTestChatFeedModel(int argc, char **argv)
{
    TestChatFeedModel test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "ChatFeedTests.moc"
