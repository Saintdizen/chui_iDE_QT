#pragma once

#include <QAbstractListModel>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

// CommandRegistry — список команд приложения: пункты гамбургер-меню и строки
// палитры команд (Ctrl+Shift+P).
//
// Список живёт здесь, а не разметкой QML, по двум причинам. Первая: меню и
// палитра показывают одно и то же, и разъехаться им нечем — обе берут строки
// отсюда (menuSections() для меню, модель для палитры). Вторая: свою команду
// объявит плагин (TASKS.md, «Отложено») через addCommand()/registerCommand(),
// не трогая Main.qml.
//
// Команда — это данные: id (ключ действия, его выполняет Main.qml в
// runMenuAction), заголовок, раздел меню, сочетание клавиш и признак «передо
// мной разделитель». Реестр ничего не выполняет сам: выбор он отдаёт сигналом
// triggered(id) — палитра по нему закрывается, а действие выполняет тот, кто
// его знает.
//
// Поиск тоже здесь: строка запроса — свойство реестра, а не фильтр в QML,
// поэтому «пустой запрос показывает все команды», порядок подсказок и разбор
// слов проверяются тестом без окна.
class CommandRegistry : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    // Сколько строк видно с текущим запросом (без запроса — все).
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    enum Roles {
        IdRole = Qt::UserRole + 1,
        TitleRole,
        // Раздел меню: в палитре он подписью под заголовком — по нему видно,
        // откуда команда («Вид», «Правка», «Python»).
        SectionRole,
        ShortcutRole,
    };
    Q_ENUM(Roles)

    struct Command
    {
        QString id;
        QString title;
        QString section;
        QString shortcut;
        // В меню — черта над пунктом; в палитре разделителей нет: там список
        // сплошной, а раздел виден подписью строки.
        bool separatorBefore = false;
    };

    explicit CommandRegistry(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString query() const { return m_query; }
    void setQuery(const QString &query);

    int count() const { return int(m_visible.size()); }

    // Добавить команду (плагины). id и заголовок обязательны, повтор id
    // отклоняется: два пункта с одним ключом действия — это двойной вызов.
    // Возвращает false, если команда не принята.
    bool addCommand(const Command &command);
    Q_INVOKABLE bool registerCommand(const QVariantMap &command);

    // Строка палитры целиком: {id, title, section, shortcut}. Пустая карта —
    // номера нет (палитра закрыта или список успел сузиться).
    Q_INVOKABLE QVariantMap commandAt(int row) const;

    // Выполнить строку: сигнал triggered(id), возвращает этот же id (пусто,
    // если строки нет). Ничего не делает сам — это дело того, кто слушает.
    Q_INVOKABLE QString trigger(int row);

    // Пункты гамбургер-меню: разделы в порядке первого появления команды,
    // внутри — строки {t, k, a} и разделители {sep: true}. Форма та же, что
    // ждёт MenuList: меню остаётся данными.
    Q_INVOKABLE QVariantList menuSections() const;

    // Недавние проекты для подменю «Проект»: пути (свежий сверху) и текущий
    // корень — он в списке отмечен галочкой. Список ведёт
    // ApplicationController (recent-projects.json): история переживает
    // перезапуск, а реестр команд — нет, поэтому он её только показывает.
    Q_INVOKABLE void setRecentProjects(const QStringList &paths, const QString &current);

signals:
    void queryChanged();
    void countChanged();
    void triggered(const QString &id);

private:
    // Собрать видимые строки заново: пустой запрос — все команды, иначе —
    // подходящие, сначала совпавшие с начала заголовка.
    void rebuild();

    QVector<Command> m_commands;
    // Номера видимых команд в порядке показа: сама модель — это фильтр, а
    // состав команд лежит в m_commands и от запроса не меняется.
    QVector<int> m_visible;
    QString m_query;
    // Строки «Недавние» в подменю «Проект»: пусто — строк нет вовсе.
    QStringList m_recentProjects;
    QString m_currentProject;
};
