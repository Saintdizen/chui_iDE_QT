// Лента чата снизу вверх: перевёрнутая модель контроллера (ChatFeedModel).
// Проверяется без QML: строки, роли, вставка/удаление в хвост и в середину,
// точечное dataChanged и настоящий номер записи ролью sourceRow.

#include "TestCommon.h"
#include "TestSupport.h"

#include "ai/ChatFeedHtml.h"
#include "ai/ChatFeedModel.h"

#include <QImage>
#include <QTemporaryDir>
#include <QUrl>

using namespace test_support;

namespace {

// Минимальная модель-источник: три роли и никакой вёрстки. Вставка и удаление
// дёргаются руками, чтобы проверить переупаковку сигналов в прокси.
class MiniFeedModel : public QAbstractListModel
{
public:
    enum {
        KindRole = Qt::UserRole + 1,
        TextRole,
        PendingRole,
        ToolOkRole,
        ToolMsRole,
        ToolGroupExpandedRole,
        AttachmentsRole
    };

    explicit MiniFeedModel(QObject *parent = nullptr) : QAbstractListModel(parent) {}

    struct Entry
    {
        QString kind;
        QString text;
        bool pending = false;
        bool toolOk = true;
        int toolMs = 0;
        bool groupExpanded = false;
        QVariantList attachments{};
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
        case KindRole: return entry.kind;
        case TextRole: return entry.text;
        case PendingRole: return entry.pending;
        case ToolOkRole: return entry.toolOk;
        case ToolMsRole: return entry.toolMs;
        case ToolGroupExpandedRole: return entry.groupExpanded;
        case AttachmentsRole: return entry.attachments;
        default: return {};
        }
    }

    QHash<int, QByteArray> roleNames() const override
    {
        return {
            {KindRole, QByteArrayLiteral("kind")},
            {TextRole, QByteArrayLiteral("text")},
            {PendingRole, QByteArrayLiteral("pending")},
            {ToolOkRole, QByteArrayLiteral("toolOk")},
            {ToolMsRole, QByteArrayLiteral("toolMs")},
            {ToolGroupExpandedRole, QByteArrayLiteral("toolGroupExpanded")},
            {AttachmentsRole, QByteArrayLiteral("attachments")},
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

    // Исход и время вызова: по ним свёрнутая группа шага считает свою шапку.
    void setTool(int row, bool ok, int ms)
    {
        m_rows[row].toolOk = ok;
        m_rows[row].toolMs = ms;
        const QModelIndex index_ = index(row, 0);
        emit dataChanged(index_, index_, {ToolOkRole, ToolMsRole});
    }

    // Вложения строки: [{ name, previewUrl }] — так их кладёт контроллер
    // (ChatController::attachmentChips) в роль attachments.
    void setAttachments(int row, const QVariantList &chips)
    {
        if (row < 0 || row >= m_rows.size())
            return;
        m_rows[row].attachments = chips;
        emit dataChanged(index(row, 0), index(row, 0), {AttachmentsRole});
    }

    // Идущий ответ: по этой роли страница раньше рисовала бегущую каретку
    // в конце текста, а теперь ничего не рисует.
    void setPending(int row, bool on)
    {
        if (row < 0 || row >= m_rows.size())
            return;
        m_rows[row].pending = on;
        emit dataChanged(index(row, 0), index(row, 0), {PendingRole});
    }

    void setGroupExpanded(int row, bool on)
    {
        m_rows[row].groupExpanded = on;
        const QModelIndex index_ = index(row, 0);
        emit dataChanged(index_, index_, {ToolGroupExpandedRole});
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
    void groupingFoldsToolRun();
    void groupingNeedsThinking();
    void dataChangedReachesTheStep();
    void expandedGroupShowsItsCards();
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

    // Сигнал вставки приходит на начало ленты, а не в хвост: так свежая
    // запись встаёт к нижней кромке.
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

// Вызовы инструмента подряд — один шаг ленты: одной строкой (иначе лестница
// состояла бы из отдельных карточек), а сами вызовы — в его модели (роль
// stepModel).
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
    // Номер строки у шага — его самая свежая запись, как у одиночной строки:
    // на sourceRow завязаны поиск и откат правок.
    QCOMPARE(feed.data(feed.index(0, 0), ChatFeedModel::SourceRowRole).toInt(), 3);
    auto *single = qobject_cast<ChatFeedStepModel *>(
        feed.data(feed.index(1, 0), ChatFeedModel::StepModelRole).value<QObject *>());
    QVERIFY(single);
    QCOMPARE(single->rowCount(), 1);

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
    for (int row = 0; row < feed.rowCount(); ++row) {
        auto *step = qobject_cast<ChatFeedStepModel *>(
            feed.data(feed.index(row, 0), ChatFeedModel::StepModelRole).value<QObject *>());
        QVERIFY(step);
        QCOMPARE(step->rowCount(), 1);
    }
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
    auto *first = qobject_cast<ChatFeedStepModel *>(
        feed.data(feed.index(0, 0), ChatFeedModel::StepModelRole).value<QObject *>());
    QVERIFY(first);
    QCOMPARE(first->rowCount(), 1);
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
    // И сама строка ленты: HTML-лента собирает шаг из всех ступеней, и по
    // подписи строки решает, перерисовывать ли карточку — поэтому о любой
    // ступени шаг говорит и наружу, а не только о самой свежей.
    QCOMPARE(feedChanged.count(), 1);

    source.setText(1, QStringLiteral("b.txt!"));
    QCOMPARE(stepChanged.count(), 2);
    QCOMPARE(feedChanged.count(), 2);
}

// Группировка вызовов шага (TASKS.md, P6): подряд идущие вызовы одной
// ступени сворачиваются в одну сводку — сколько вызовов, все ли удались,
// сколько времени ушло. Размышления в группу не входят: они отдельная
// ступень, и это видно по нулевым ролям группы.
void TestChatFeedModel::groupingFoldsToolRun()
{
    MiniFeedModel source;
    source.append(QStringLiteral("tool"), QStringLiteral("a.txt"));
    source.append(QStringLiteral("tool"), QStringLiteral("b.txt"));
    source.append(QStringLiteral("tool"), QStringLiteral("c.txt"));
    source.append(QStringLiteral("thinking"), QStringLiteral("мысли"));
    source.append(QStringLiteral("tool"), QStringLiteral("d.txt"));
    source.setTool(0, true, 100);
    source.setTool(1, true, 50);
    source.setTool(2, false, 30);

    ChatFeedModel feed;
    feed.setSource(&source);

    auto *step = qobject_cast<ChatFeedStepModel *>(
        feed.data(feed.index(0, 0), ChatFeedModel::StepModelRole).value<QObject *>());
    QVERIFY(step);
    QCOMPARE(step->rowCount(), 5);

    // По умолчанию (off) группы нет: каждая карточка отдельно, как раньше.
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupSizeRole).toInt(), 0);
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupKeyRole).toInt(), -1);
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupFirstRole).toBool(), false);

    // always — вся подряд идущая тройка вызовов одна группа.
    feed.setGrouping(QStringLiteral("always"));
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupSizeRole).toInt(), 3);
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupKeyRole).toInt(), 0);
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupFirstRole).toBool(), true);
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupOkRole).toBool(), false);
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupMsRole).toInt(), 180);
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupExpandedRole).toBool(), false);
    // Остальные строки группы читают её шапку у первой: та же сводка, но не
    // «первая» — разметка прячет их, пока группа свёрнута.
    QCOMPARE(step->data(step->index(1, 0), ChatFeedStepModel::GroupSizeRole).toInt(), 3);
    QCOMPARE(step->data(step->index(1, 0), ChatFeedStepModel::GroupKeyRole).toInt(), 0);
    QCOMPARE(step->data(step->index(1, 0), ChatFeedStepModel::GroupFirstRole).toBool(), false);
    QCOMPARE(step->data(step->index(2, 0), ChatFeedStepModel::GroupMsRole).toInt(), 180);
    // Размышления — не вызов: в группу не попадают.
    QCOMPARE(step->data(step->index(3, 0), ChatFeedStepModel::GroupSizeRole).toInt(), 0);
    // Одинокий вызов сворачивать некуда — он и так одна карточка.
    QCOMPARE(step->data(step->index(4, 0), ChatFeedStepModel::GroupSizeRole).toInt(), 0);

    // Раскрытие группы живёт на первом вызове: флаг уехал в источник, оттуда
    // же его читают все строки группы.
    QSignalSpy stepChanged(step, &QAbstractItemModel::dataChanged);
    source.setGroupExpanded(0, true);
    QVERIFY(stepChanged.count() >= 1);
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupExpandedRole).toBool(), true);
    QCOMPARE(step->data(step->index(2, 0), ChatFeedStepModel::GroupExpandedRole).toBool(), true);
    QCOMPARE(step->data(step->index(4, 0), ChatFeedStepModel::GroupExpandedRole).toBool(), false);

    // Исход вызова меняет сводку группы: шаг обязан её пересчитать.
    source.setTool(2, true, 30);
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupOkRole).toBool(), true);

    // off возвращает карточки как были.
    feed.setGrouping(QStringLiteral("off"));
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupSizeRole).toInt(), 0);
}

// withThinking сворачивает вызовы только в шагах, где есть размышления: шаг
// без мыслей остаётся карточками.
void TestChatFeedModel::groupingNeedsThinking()
{
    MiniFeedModel plain;
    plain.append(QStringLiteral("tool"), QStringLiteral("a.txt"));
    plain.append(QStringLiteral("tool"), QStringLiteral("b.txt"));

    ChatFeedModel feed;
    feed.setSource(&plain);
    feed.setGrouping(QStringLiteral("withThinking"));
    auto *step = qobject_cast<ChatFeedStepModel *>(
        feed.data(feed.index(0, 0), ChatFeedModel::StepModelRole).value<QObject *>());
    QVERIFY(step);
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupSizeRole).toInt(), 0);

    feed.setGrouping(QStringLiteral("always"));
    QCOMPARE(step->data(step->index(0, 0), ChatFeedStepModel::GroupSizeRole).toInt(), 2);

    // Тот же режим, но в шаге есть размышления — группа появляется.
    MiniFeedModel thinking;
    thinking.append(QStringLiteral("thinking"), QStringLiteral("мысли"));
    thinking.append(QStringLiteral("tool"), QStringLiteral("a.txt"));
    thinking.append(QStringLiteral("tool"), QStringLiteral("b.txt"));

    ChatFeedModel second;
    second.setSource(&thinking);
    second.setGrouping(QStringLiteral("withThinking"));
    auto *withThinking = qobject_cast<ChatFeedStepModel *>(
        second.data(second.index(0, 0), ChatFeedModel::StepModelRole).value<QObject *>());
    QVERIFY(withThinking);
    // Размышления открывают шаг, группа — со второго ряда.
    QCOMPARE(
        withThinking->data(withThinking->index(0, 0), ChatFeedStepModel::GroupSizeRole).toInt(), 0);
    QCOMPARE(
        withThinking->data(withThinking->index(1, 0), ChatFeedStepModel::GroupSizeRole).toInt(), 2);
    QCOMPARE(
        withThinking->data(withThinking->index(1, 0), ChatFeedStepModel::GroupFirstRole).toBool(),
        true);
}
// Клик по карточке внутри шага: раскрытая группа обязана показать карточки
// своих вызовов, а не пустое тело. Заодно проверяется, что строка ленты
// перерисовывается от изменения любой ступени шага, а не только самой свежей.
void TestChatFeedModel::expandedGroupShowsItsCards()
{
    MiniFeedModel source;
    source.append(QStringLiteral("tool"), QStringLiteral("a.txt"));
    source.append(QStringLiteral("tool"), QStringLiteral("b.txt"));
    source.append(QStringLiteral("tool"), QStringLiteral("c.txt"));

    ChatFeedModel feed;
    feed.setSource(&source);
    feed.setGrouping(QStringLiteral("always"));

    ChatFeedHtml page;
    QSignalSpy synced(&page, &ChatFeedHtml::sync);
    page.setSource(&feed);

    auto stepHtml = [&synced]() {
        const QVariantList rows = synced.last().at(1).toList();
        for (const QVariant &value : rows) {
            const QVariantMap row = value.toMap();
            if (row.value(QStringLiteral("kind")).toString() == QLatin1String("tool"))
                return row.value(QStringLiteral("html")).toString();
        }
        return QString();
    };

    QMetaObject::invokeMethod(&page, "flush");
    QVERIFY(!synced.isEmpty());
    const QString folded = stepHtml();
    QVERIFY(folded.contains(QStringLiteral("groupCard")));
    QCOMPARE(folded.count(QStringLiteral("data-act=\"tool\"")), 0);

    // Раскрытие группы — флаг на первом вызове, как его ставит toggleGroup.
    synced.clear();
    source.setGroupExpanded(0, true);
    QMetaObject::invokeMethod(&page, "flush");
    QVERIFY(!synced.isEmpty());
    const QString open = stepHtml();
    QVERIFY(open.contains(QStringLiteral("groupCard")));
    QCOMPARE(open.count(QStringLiteral("data-act=\"tool\"")), 2);
}

// Значки ленты: имя инструмента → файл значка и сами значки в разметке
// страницы. Имена инструментов берём из схемы: новый инструмент без
// своего значка — красный тест.
class TestFeedIcons : public QObject
{
    Q_OBJECT

private slots:
    void everyToolHasItsOwnIcon();
    void unknownIsGeneric();
    void rowsCarryIcons();
};

void TestFeedIcons::everyToolHasItsOwnIcon()
{
    const QJsonArray tools = ToolSchema::definitions(QStringLiteral("full"));
    QVERIFY2(tools.size() > 15, "схема инструментов пуста — список имён не проверить");

    for (const QJsonValue &value : tools) {
        const QString name = value.toObject()
                                 .value(QStringLiteral("function"))
                                 .toObject()
                                 .value(QStringLiteral("name"))
                                 .toString();
        QVERIFY2(!name.isEmpty(), "в схеме инструмент без имени");
        const QString file = ChatFeedHtml::iconFileForTool(name);
        QVERIFY2(file != QStringLiteral("tool-generic.svg"),
                 qPrintable(QStringLiteral("%1 остался без своего значка").arg(name)));
        QVERIFY2(QFile::exists(QStringLiteral(":/icons/") + file),
                 qPrintable(QStringLiteral("нет в :/icons: %1 (для %2)").arg(file, name)));
    }
}

void TestFeedIcons::unknownIsGeneric()
{
    QCOMPARE(ChatFeedHtml::iconFileForTool(QStringLiteral("не_инструмент")),
             QStringLiteral("tool-generic.svg"));
    QVERIFY2(QFile::exists(QStringLiteral(":/icons/tool-generic.svg")),
             "нет в :/icons: tool-generic.svg");
}

// Разметка несёт пустой span с классом ico-<файл>, а форму значку даёт маска
// из SVG в CSS страницы: без неё span был бы просто пустым местом.
void TestFeedIcons::rowsCarryIcons()
{
    MiniFeedModel source;
    source.append(QStringLiteral("user"), QStringLiteral("вопрос"));
    source.append(QStringLiteral("tool"), QStringLiteral("a.txt"));

    ChatFeedModel feed;
    feed.setSource(&source);

    ChatFeedHtml page;
    page.setSource(&feed);
    const QString doc = page.document();

    QVERIFY2(doc.contains(QStringLiteral("ico ico-tool-")), "у карточки вызова нет значка");
    QVERIFY2(doc.contains(QStringLiteral("ico ico-pill-copy")), "у «копировать» нет значка");
    QVERIFY2(doc.contains(QStringLiteral("mask-image: url(data:image/svg+xml;base64,")),
             "в CSS страницы нет масок значков");
}

// Вложения вопроса в разметке: снимок — миниатюрой 40×40, файл — пилюлей с
// именем. Страница живёт на chui:// и file:// не откроет, поэтому превью
// едет data-URL-ом, а оригинал панель открывает по data-url.
class TestFeedAttachments : public QObject
{
    Q_OBJECT

private slots:
    void imageIsAThumbnail();
    void fileChipKeepsItsName();
    void pendingRowHasNoCaret();
};

void TestFeedAttachments::imageIsAThumbnail()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("снимок.png"));
    QImage shot(160, 90, QImage::Format_RGB32);
    shot.fill(QColor(30, 90, 200));
    QVERIFY(shot.save(path));

    const QString url = QUrl::fromLocalFile(path).toString();
    MiniFeedModel source;
    source.append(QStringLiteral("user"), QStringLiteral("вот снимок"));
    source.setAttachments(0, {QVariantMap{{QStringLiteral("name"), QStringLiteral("снимок.png")},
                                          {QStringLiteral("image"), true},
                                          {QStringLiteral("previewUrl"), url}}});

    ChatFeedModel feed;
    feed.setSource(&source);

    ChatFeedHtml page;
    page.setSource(&feed);
    const QString doc = page.document();

    QVERIFY2(doc.contains(QStringLiteral("chip thumb")), "у снимка нет миниатюры");
    QVERIFY2(doc.contains(QStringLiteral("src=\"data:image/png;base64,")),
             "миниатюра не вшита в разметку");
    QVERIFY2(doc.contains(QStringLiteral("data-act=\"preview\"")), "миниатюра не открывает превью");
    QVERIFY2(doc.contains(QStringLiteral("data-url=\"file://")),
             "у миниатюры нет ссылки на оригинал");
    QVERIFY2(doc.contains(QStringLiteral("title=\"снимок.png\"")),
             "у миниатюры нет подсказки с именем файла");
}

void TestFeedAttachments::fileChipKeepsItsName()
{
    MiniFeedModel source;
    source.append(QStringLiteral("user"), QStringLiteral("вот файл"));
    source.setAttachments(0, {QVariantMap{{QStringLiteral("name"), QStringLiteral("отчёт.txt")},
                                          {QStringLiteral("image"), false},
                                          {QStringLiteral("previewUrl"), QString()}}});

    ChatFeedModel feed;
    feed.setSource(&source);

    ChatFeedHtml page;
    page.setSource(&feed);
    const QString doc = page.document();

    QVERIFY2(doc.contains(QStringLiteral("<span class=\"chip\">отчёт.txt</span>")),
             "у файла нет пилюли с именем");
}

// Каретки в конце идущего ответа нет: страница — только текст, а «печатает»
// показывает сама панель (статус).
void TestFeedAttachments::pendingRowHasNoCaret()
{
    MiniFeedModel source;
    source.append(QStringLiteral("assistant"), QStringLiteral("ответ"));
    source.setPending(0, true);

    ChatFeedModel feed;
    feed.setSource(&source);

    ChatFeedHtml page;
    page.setSource(&feed);
    const QString doc = page.document();

    QVERIFY2(!doc.contains(QStringLiteral("class=\"cursor\"")), "в ленте осталась каретка");
    QVERIFY2(!doc.contains(QStringLiteral("@keyframes blink")), "в CSS осталась мигалка каретки");
}

namespace test_support {

int runTestChatFeedModel(int argc, char **argv)
{
    TestChatFeedModel test;
    int failed = QTest::qExec(&test, argc, argv);
    TestFeedIcons icons;
    failed += QTest::qExec(&icons, argc, argv);
    TestFeedAttachments attachments;
    failed += QTest::qExec(&attachments, argc, argv);
    return failed;
}

} // namespace test_support

#include "ChatFeedTests.moc"
