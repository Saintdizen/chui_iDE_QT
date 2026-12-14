#pragma once

#include <QAbstractListModel>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVector>

#include "ai/ProjectIndex.h"

// ProjectSearchModel — результаты поиска по проекту для панели (Ctrl+Shift+F).
//
// Индекс уже умеет всё остальное: список путей, триграммы, сегмент постингов на
// диске, наблюдение за деревом (см. ProjectIndex). Здесь только QML-обёртка:
// строки результата и запуск поиска ВНЕ UI-потока — холодный обход большого
// дерева занимает секунды, и синхронный вызов подвесил бы окно.
//
// Запрос задаётся свойством query, а поиск запускается явно (search()):
// паузу-дребезг держит QML, чтобы на каждую букву не уходил отдельный проход.
// Пока проход идёт, новый запрос только помечает «перезапустить после» — второй
// параллельный поиск встал бы в очередь на общем мьютексе индекса и задержал
// бы свежий результат.
class ProjectSearchModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by ApplicationController")
    Q_PROPERTY(QString rootPath READ rootPath WRITE setRootPath NOTIFY rootPathChanged)
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    // Область поиска: папка (путь от корня; пусто — весь проект) и две маски —
    // «файлы» и «кроме». Маски — как у gitignore: «*.cpp», «src/**», «test/*»
    // через запятую или пробел. Пустое поле — без ограничения.
    Q_PROPERTY(QString scope READ scope WRITE setScope NOTIFY scopeChanged)
    Q_PROPERTY(QString include READ include WRITE setInclude NOTIFY filtersChanged)
    Q_PROPERTY(QString exclude READ exclude WRITE setExclude NOTIFY filtersChanged)
    // Область задана хотя бы чем-то — панель показывает это словом, чтобы
    // «ничего не найдено» не выглядело как будто поиск сломался.
    Q_PROPERTY(bool filtered READ filtered NOTIFY resultChanged)
    // Искать регуляркой: в query тогда шаблон, а не подстрока. Регистр не важен —
    // так же, как у обычного поиска (флаг — только в замене, Options::caseSensitive).
    Q_PROPERTY(bool regex READ regex WRITE setRegex NOTIFY regexChanged)
    // Шаблон не разобрался. Панель говорит причину, а не «ничего не найдено»:
    // иначе человек правит не то место.
    Q_PROPERTY(QString regexError READ regexError NOTIFY resultChanged)
    Q_PROPERTY(int limit READ limit WRITE setLimit NOTIFY limitChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    // Совпадений больше, чем влезло в limit: панель пишет «есть ещё».
    Q_PROPERTY(bool more READ more NOTIFY resultChanged)
    // Индекс путей упёрся в ProjectIndex::kMaxFiles.
    Q_PROPERTY(bool listTruncated READ listTruncated NOTIFY resultChanged)
    Q_PROPERTY(bool searching READ searching NOTIFY searchingChanged)
    // Сколько файлов проверено по индексу содержимого и сколько прочитано
    // с диска: по этой паре видно, работает кэш или каждый поиск идёт в файлы.
    Q_PROPERTY(int indexed READ indexed NOTIFY resultChanged)
    Q_PROPERTY(int fromDisk READ fromDisk NOTIFY resultChanged)

public:
    enum Roles {
        // Путь от корня проекта — так совпадение и показывается в панели.
        FileRole = Qt::UserRole + 1,
        // Абсолютный путь: его получает openPath() при переходе к строке.
        PathRole,
        LineRole,
        TextRole,
    };
    Q_ENUM(Roles)

    explicit ProjectSearchModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString rootPath() const { return m_root; }
    void setRootPath(const QString &path);

    QString query() const { return m_query; }
    void setQuery(const QString &query);

    QString scope() const { return m_scope; }
    void setScope(const QString &scope);
    QString include() const { return m_include; }
    void setInclude(const QString &include);
    QString exclude() const { return m_exclude; }
    void setExclude(const QString &exclude);
    bool filtered() const { return !makeFilters().isEmpty(); }
    // «Искать в этой папке» из проводника: папка приходит абсолютным путём,
    // а хранится он от корня — тем же, чем сужает поиск индекс.
    Q_INVOKABLE void setScopePath(const QString &absolutePath);
    // Сбросить область и маски — вернуться к поиску по всему проекту.
    Q_INVOKABLE void clearFilters();

    bool regex() const { return m_regex; }
    void setRegex(bool on);
    QString regexError() const { return m_regexError; }

    int limit() const { return m_limit; }
    void setLimit(int limit);

    int count() const { return int(m_matches.size()); }
    bool more() const { return m_more; }
    bool listTruncated() const { return m_listTruncated; }
    bool searching() const { return m_searching; }
    int indexed() const { return m_indexed; }
    int fromDisk() const { return m_fromDisk; }

    // Одна строка целиком по номеру: {file, path, line, text}. Нужна QML,
    // когда результат выбирают не делегатом, а клавишей — Enter в поле запроса.
    // Номера ролей через границу QML тянуть не надо.
    Q_INVOKABLE QVariantMap rowInfo(int row) const;
    // Уникальные абсолютные пути файлов текущего результата: по ним работает
    // «Заменить в найденном» (qml/panels/ProjectSearchPanel.qml) — заменять по всему
    // проекту без списка страшнее, чем кажется.
    Q_INVOKABLE QStringList resultPaths() const;

public slots:
    // Перезапустить поиск для текущего query (QML зовёт после паузы).
    void search();
    // Сбросить строки и отбросить летящий ответ (закрыли панель, сменили корень).
    void clear();

signals:
    void rootPathChanged();
    void queryChanged();
    void scopeChanged();
    void filtersChanged();
    void regexChanged();
    void limitChanged();
    void countChanged();
    void resultChanged();
    void searchingChanged();

private:
    void launch(const QString &query);
    void apply(const ProjectIndex::Search &found);
    // Собранная область поиска: папка плюс маски, разобранные из строк.
    ProjectIndex::Filters makeFilters() const;

    QString m_root;
    QString m_query;
    QString m_scope;
    QString m_include;
    QString m_exclude;
    bool m_regex = false;
    QString m_regexError;
    int m_limit = 200;

    QVector<ProjectIndex::Match> m_matches;
    // Абсолютные пути тех же строк: считается один раз на результат, а не в
    // data() на каждый ребинд делегата.
    QStringList m_paths;
    bool m_more = false;
    bool m_listTruncated = false;
    bool m_searching = false;
    int m_indexed = 0;
    int m_fromDisk = 0;

    // Поколение запроса: ответ, пришедший с устаревшим номером, отбрасывается —
    // иначе медленный поиск по старому запросу затирал бы свежий результат.
    int m_generation = 0;
    // За время прохода пришёл новый запрос: после ответа запускаем свежий.
    bool m_pendingRestart = false;
};
