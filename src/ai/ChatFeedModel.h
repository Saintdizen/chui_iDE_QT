#pragma once

#include <QAbstractItemModel>
#include <QtQml/qqmlregistration.h>
#include <QAbstractListModel>
#include <QHash>
#include <QList>
#include <QVector>

// Строки одного шага ленты (см. ChatFeedModel): прокси поверх источника,
// который показывает только отобранные строки — по порядку вызова, старые
// сверху (так их рисует лестница шагов). Своих данных не держит: роль отдаёт
// источник, а номер строки — роль sourceRow. Нужна, чтобы шаг был одной
// строкой ленты (одним делегатом), а вызовы внутри него — обычным Repeater
// по модели.
class ChatFeedStepModel : public QAbstractListModel
{
    Q_OBJECT

public:
    // Настоящий номер строки в модели контроллера (не в перевёрнутой ленте).
    static constexpr int SourceRowRole = Qt::UserRole + 400;
    // Группа вызовов внутри шага (TASKS.md, P6): подряд идущие вызовы одной
    // ступени сворачиваются в одну карточку-сводку. Роли — у каждой строки
    // группы, чтобы делегат ступени решал по своим свойствам, а не по соседям.
    static constexpr int GroupSizeRole =
        Qt::UserRole + 406; // вызовов в группе, 0 — строка не в группе
    static constexpr int GroupKeyRole = Qt::UserRole + 407; // sourceRow первого вызова группы
    static constexpr int GroupFirstRole = Qt::UserRole + 408; // строка открывает группу
    static constexpr int GroupExpandedRole = Qt::UserRole + 409; // группа раскрыта
    static constexpr int GroupOkRole = Qt::UserRole + 410; // все вызовы группы удались
    static constexpr int GroupMsRole = Qt::UserRole + 411; // сумма времени вызовов группы
    static constexpr int GroupPendingRole = Qt::UserRole + 412; // в группе ещё идёт вызов

    explicit ChatFeedStepModel(QAbstractItemModel *source, QObject *parent = nullptr);

    // Строки шага: номера строк источника, старые сверху, свежие снизу.
    const QList<int> &rows() const { return m_rows; }

    // Первое наполнение: шаг только что собран, показывать ещё нечего.
    void fill(const QList<int> &rows);
    // Номера строк уехали вместе с источником (вставка или удаление выше по
    // ленте): строки, которых больше нет, выпадают. Молча, без сигналов —
    // их всё равно пошлёт syncTo.
    void shift(const QVector<int> &oldToNew);
    // Приводит список к нужному, посылая только вставки и удаления: шаг чаще
    // всего не пересобирается целиком, а получает строку сверху или снизу.
    void syncTo(const QList<int> &rows);
    // Строка источника изменилась — вью должно перечитать её роли.
    void notify(int sourceRow, const QList<int> &roles);
    // Группировка вызовов шага: off — каждая карточка отдельно,
    // withThinking — сворачивать вызовы только в шагах с размышлениями,
    // always — сворачивать всегда. Пусто — как off.
    void setGrouping(const QString &mode);
    QString grouping() const { return m_grouping; }
    // Номера строк сменились: вью держит в делегатах старые.
    void notifyRenumbered();

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

private:
    // Что известно о группе каждой строке шага: считается по видам строк и
    // пересчитывается, когда шаг меняется или источник шлёт dataChanged.
    struct GroupRow
    {
        int head = -1; // sourceRow первого вызова группы (-1 — строка не в группе)
        int size = 0; // вызовов в группе
        bool ok = true;
        bool pending = false;
        int ms = 0;
        bool expanded = false;
        bool operator==(const GroupRow &other) const = default;
    };

    QString kindOf(int sourceRow) const;
    QVariant sourceData(int sourceRow, int role) const;
    // Пересчитывает группы; true — что-то изменилось и роли надо перечитать.
    bool recomputeGroups();
    void emitGroupsChanged();

    QAbstractItemModel *m_source = nullptr;
    QList<int> m_rows;
    QHash<int, QByteArray> m_roles;
    QString m_grouping = QStringLiteral("off");
    QList<GroupRow> m_groups;
    int m_kindRole = -1;
    int m_okRole = -1;
    int m_msRole = -1;
    int m_pendingRole = -1;
    int m_groupExpandedRole = -1;
};

// Лента чата снизу вверх: строки модели-источника в обратном порядке и,
// поверх этого, шагами.
//
// ListView с verticalLayoutDirection: BottomToTop кладёт строку 0 к нижней
// кромке, поэтому свежая запись должна быть нулевой. Контроллер же нумерует
// записи как обычно (0 — самый старый вопрос): на эти номера завязаны поиск
// по переписке, правка вопроса, откат правок и тесты. Ломать их ради вёрстки
// незачем — прокси только переставляет строки, а настоящий номер отдаёт
// ролью sourceRow.
//
// Вторая забота — шаги: подряд идущие вызовы инструмента (kind == "tool")
// лента показывает одной строкой-«лестницей» (ChatFeedHtml, stepHtml). Так ход агента
// читается конвейером: один шаг — сколько бы вызовов в нём ни случилось.
// Внутри строки шаг отдаёт свою модель вызовов (роль stepModel), их число
// (stepCount) и номера (stepRows). Остальные строки — как раньше: одна
// запись источника — одна строка ленты.
//
// Данных вставляемых строк в момент rowsAboutToBeInserted у источника ещё
// нет, а вид строки решает, станет она отдельным шагом или допишется в
// пачку. Поэтому прокси запоминает диапазон и сверяется уже после того, как
// источник разложил строки, — так же делает и QSortFilterProxyModel.
class ChatFeedModel : public QAbstractItemModel
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QAbstractItemModel *source READ source WRITE setSource NOTIFY sourceChanged)
    // Группировка вызовов в шаге (TASKS.md, P6): off | withThinking | always.
    // Привязывается к ChatController.stepGrouping; ``off`` — прежний вид,
    // каждая карточка отдельно.
    Q_PROPERTY(QString grouping READ grouping WRITE setGrouping NOTIFY groupingChanged)

public:
    static constexpr int SourceRowRole = ChatFeedStepModel::SourceRowRole;
    // Модель вызовов шага (QAbstractItemModel*, строки — сверху вниз).
    static constexpr int StepModelRole = Qt::UserRole + 401;
    // Номера строк шага: QVariantList<int>, старые сверху.
    static constexpr int StepRowsRole = Qt::UserRole + 402;
    // Сколько вызовов в шаге.
    static constexpr int StepCountRole = Qt::UserRole + 403;
    // Все вызовы шага удачны (у строки не-вызова — всегда true): по этой
    // роли «Плотная» вёрстка прячет шаг целиком.
    static constexpr int StepOkRole = Qt::UserRole + 404;
    // Шаг можно свернуть в «Плотной»: только удачные вызовы, без размышлений
    // (их просят держать в ленте всегда — карточкой-ступенью).
    static constexpr int StepQuietRole = Qt::UserRole + 405;

    explicit ChatFeedModel(QObject *parent = nullptr);

    QAbstractItemModel *source() const { return m_source; }
    void setSource(QAbstractItemModel *source);

    QString grouping() const { return m_grouping; }
    void setGrouping(const QString &mode);

    // Строка ленты, в которой лежит эта строка источника (-1 — нет такой):
    // по ней лента прокручивает к найденному совпадению и к вопросу из
    // списка нитей.
    Q_INVOKABLE int rowOfSourceRow(int sourceRow) const;

    QModelIndex index(int row, int column = 0,
                      const QModelIndex &parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

signals:
    void sourceChanged();
    void groupingChanged();

private:
    // Шаг ленты: строки источника [first - count + 1 .. first] и модель его
    // вызовов. У одиночной строки count == 1.
    struct Step
    {
        int first = 0; // самая свежая строка шага (её же видят роли строки)
        int count = 0;
        ChatFeedStepModel *model = nullptr;
    };

    QList<Step> buildSteps() const;
    // Разнести режим группировки по собранным шагам (новый режим — сразу).
    void applyGrouping();
    Step withModel(const Step &shape);
    QList<int> stepRows(const Step &step) const;
    bool isToolRow(int sourceRow) const;
    bool isThinkingRow(int sourceRow) const;
    // Строка шага лестницы: вызов инструмента или размышления шага.
    bool isStepRow(int sourceRow) const;
    bool stepOk(const Step &step) const;
    bool stepQuiet(const Step &step) const;

    void release(const QList<ChatFeedStepModel *> &models);
    void resetFromSource();
    void refresh(const QVector<int> &oldToNew);
    void onSourceDataChanged(const QModelIndex &topLeft, const QModelIndex &bottomRight,
                             const QList<int> &roles);
    void onRowsAboutToBeInserted(const QModelIndex &parent, int first, int last);
    void onRowsInserted(const QModelIndex &parent);
    void onRowsAboutToBeRemoved(const QModelIndex &parent, int first, int last);
    void onRowsRemoved(const QModelIndex &parent);
    void onSourceReset();

    // Что случилось с источником: между aboutToBe и готовым сигналом данных
    // ещё нет, поэтому диапазон запоминается, а сверка идёт уже после.
    struct PendingChange
    {
        int first = 0;
        int last = -1;
        int count = 0; // сколько строк было до изменения
        bool insert = true;
    };
    // Список, а не одно поле: вложенные вставки и удаления закрываются в
    // обратном порядке, и единственный диапазон затёр бы внешний.
    QVector<PendingChange> m_pending;
    // Ближайшее к концу изменение нужного вида: false — такого нет.
    bool takePending(bool insert, PendingChange *out);

    QAbstractItemModel *m_source = nullptr;
    QList<Step> m_steps;
    // Роли источника по имени: id задаёт сам источник, а шагу нужны kind и
    // toolOk. -1 — такой роли у источника нет (тогда шагов нет вовсе).
    int m_kindRole = -1;
    int m_okRole = -1;
    // Режим группировки вызовов в шаге: off | withThinking | always.
    QString m_grouping = QStringLiteral("off");
};
