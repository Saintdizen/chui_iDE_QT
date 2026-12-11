#pragma once

#include <QAbstractListModel>
#include <QHash>
#include <QQmlEngine>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

class DiagnosticsModel;

// DiagnosticsGroupsModel — «Проблемы» деревом: папка → файл → строка.
//
// Сами проблемы по-прежнему живут в DiagnosticsModel: там один плоский список,
// по нему ходят F8 и инструмент агента, и его номер — единственный адрес
// проблемы. Здесь тот же список разложен в строки показа: заголовок папки,
// заголовок файла и проблемы под ними. Поэтому ProblemRowRole остаётся путём
// к плоской строке, а у заголовков его нет (−1).
//
// Фильтр тоже живёт здесь, а не в DiagnosticsModel: фильтр — это про показ,
// а не про список проблем (в статусбаре и у агента он не должен ничего менять).
// Шаг F8 идёт по видимым строкам, иначе клавиша уводила бы на то, что панель
// спрятала.
class DiagnosticsGroupsModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by ApplicationController")
    // Строк показа: заголовки и видимые проблемы вместе.
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    // Подстрока без учёта регистра по тексту сообщения, пути файла и имени
    // сервера. Состояние не сохраняется: панель — не настройка.
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged)
    // Видимых проблем (после фильтра) и всех, что есть в модели.
    Q_PROPERTY(int problems READ problems NOTIFY countChanged)
    Q_PROPERTY(int totalProblems READ totalProblems NOTIFY countChanged)
    Q_PROPERTY(int errorCount READ errorCount NOTIFY countChanged)
    Q_PROPERTY(int warningCount READ warningCount NOTIFY countChanged)
    // Номер текущей проблемы в DiagnosticsModel (−1 — ещё не выбирали):
    // живёт он там же, где список, а эта модель только переводит его в строку
    // показа и обратно.
    Q_PROPERTY(int currentProblem READ currentProblem NOTIFY currentProblemChanged)

public:
    enum Kind { FolderKind = 0, FileKind = 1, ProblemKind = 2 };
    Q_ENUM(Kind)

    enum Roles {
        KindRole = Qt::UserRole + 1,
        // Номер проблемы в DiagnosticsModel (−1 у заголовков).
        ProblemRowRole,
        DepthRole,
        // Что писать в заголовке: путь папки от корня («.» — файлы в корне)
        // или имя файла.
        LabelRole,
        // Путь от корня — как в панели поиска и у плоской модели.
        FileRole,
        PathRole,
        LineRole,
        ColumnRole,
        SeverityRole,
        MessageRole,
        SourceRole,
        // Сколько проблем под заголовком и сколько из них ошибок/предупреждений.
        ProblemsRole,
        ErrorsRole,
        WarningsRole,
    };
    Q_ENUM(Roles)

    explicit DiagnosticsGroupsModel(DiagnosticsModel *source, QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return int(m_rows.size()); }
    QString filter() const { return m_filter; }
    void setFilter(const QString &filter);

    int problems() const { return m_problems; }
    int totalProblems() const { return m_total; }
    int errorCount() const { return m_errors; }
    int warningCount() const { return m_warnings; }
    int currentProblem() const;

    // Строка показа целиком для QML: {kind, problemRow, depth, label, file,
    // path, line, column, severity, message, source, problems, errors, warnings}.
    Q_INVOKABLE QVariantMap rowInfo(int row) const;

    // Номер строки показа для проблемы с таким плоским номером: −1 — её не
    // видно (фильтр спрятал) или список уже другой.
    Q_INVOKABLE int viewRowForProblem(int problemRow) const;

    // Выбор проблемы: панель зовёт его кликом и стрелками, F8 — через
    // stepProblem. Адрес остаётся плоским — как у F8 и у быстрых правок.
    Q_INVOKABLE void setCurrentProblem(int problemRow);

    // Шаг по видимым проблемам по кругу. Возвращает ту же строку, что rowInfo
    // плоской модели (пусто — видимых проблем нет): по ней Main.qml открывает
    // файл и ставит каретку.
    Q_INVOKABLE QVariantMap stepProblem(int step);

    // «Копировать» из панели: «путь:строка:колонка: текст (сервер)» — строку
    // с единицами понимают и терминал, и агент. У заголовка текста нет.
    Q_INVOKABLE QString problemText(int row) const;
    // «Копировать всё» — видимые строки: копируют то, что видят.
    Q_INVOKABLE QString allProblemsText() const;

signals:
    void countChanged();
    void filterChanged();
    void currentProblemChanged();

private:
    struct Row
    {
        int kind = ProblemKind;
        int flat = -1;
        int depth = 2;
        QString label;
        QString file;
        QString path;
        int line = 0;
        int column = 0;
        int severity = 0;
        QString message;
        QString source;
        int problems = 0;
        int errors = 0;
        int warnings = 0;
    };

    void rebuild();

    DiagnosticsModel *m_source = nullptr;
    QVector<Row> m_rows;
    QString m_filter;
    int m_problems = 0;
    int m_total = 0;
    int m_errors = 0;
    int m_warnings = 0;
};
