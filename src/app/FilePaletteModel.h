// FilePaletteModel — палитра файлов (Ctrl+P) с префиксами, как в Sublime Text:
//
//   (ничего)   файл или путь        — плоский список файлов проекта
//   :42        строка 42            — переход к строке активного файла
//   @send      символ в файле       — карта активного файла
//   #таймаут   текст по проекту     — поиск по содержимому, как Ctrl+Shift+F
//
// Разбор запроса, отбор строк и подсказки живут здесь, а не в разметке QML:
// так их видно тесту без окна — ровно как у CommandRegistry в палитре команд.
// Палитра (qml/panels/FilePalette.qml) только показывает rows и отдаёт выбор сигналом
// activated(path, line): файл открывает Main.qml, у палитры нет ни вкладок, ни
// редактора.
//
// Символов у палитры своих нет: карту файла собирает контроллер (сервер
// documentSymbol, а пока он молчит — своя Skeleton) и отдаёт обратно
// applySymbols. Поиск по тексту — тоже чужая работа: строки приходят от
// ProjectSearchModel, которую палитре передают (setSearch).
#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

class FileTreeModel;
class ProjectSearchModel;
class QTimer;

class FilePaletteModel : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Создаётся ApplicationController")
    // Запрос целиком, с префиксом: `@send`. Фильтр — часть запроса.
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    // Что делает запрос: files, line, symbol, text. По нему палитра решает, что
    // показать подписью строки и куда ведёт Enter.
    Q_PROPERTY(QString mode READ modeName NOTIFY queryChanged)
    Q_PROPERTY(int count READ count NOTIFY rowsChanged)
    Q_PROPERTY(QVariantList rows READ rows NOTIFY rowsChanged)
    // Подсказка в поле: она же объясняет префикс (в режиме файлов).
    Q_PROPERTY(QString hint READ hint NOTIFY queryChanged)
    // Почему список пуст (или что происходит): «Ищем…», «Сервер не ответил».
    Q_PROPERTY(QString note READ note NOTIFY rowsChanged)
    // Ответ ещё в пути (поиск по проекту или карта файла).
    Q_PROPERTY(bool busy READ busy NOTIFY rowsChanged)
    // Файл, к которому относятся `:` и `@`: активная вкладка. Ставит
    // контроллер — палитра не знает ни про вкладки, ни про курсор.
    Q_PROPERTY(QString activePath READ activePath NOTIFY activePathChanged)

public:
    // Префикс запроса. Порядок — как в enum, значения наружу не уходят:
    // QML читает mode строкой.
    enum Mode {
        Files = 0,
        Line,
        Symbol,
        Text,
    };

    explicit FilePaletteModel(QObject *parent = nullptr);

    // Источники строк. Пустые — палитра честно пуста, а не падает: тест может
    // собрать её с одним деревом или вовсе без.
    void setTree(FileTreeModel *tree);
    void setSearch(ProjectSearchModel *search);

    QString query() const { return m_query; }
    void setQuery(const QString &query);

    QString modeName() const;
    int count() const { return int(m_rows.size()); }
    QVariantList rows() const { return m_rows; }
    QString hint() const { return m_hint; }
    QString note() const { return m_note; }
    bool busy() const { return m_busy; }
    QString activePath() const { return m_activePath; }
    void setActivePath(const QString &path);

    // Открытие палитры: пустой запрос и чистый список. Прошлый поиск не
    // напоминал бы о себе чужими строками, а карта файла — прошлым файлом.
    Q_INVOKABLE void reset();
    // Enter или клик: путь и строка уходят сигналом activated. line = 0 —
    // только открыть файл (для `:` без числа не зовётся вовсе).
    Q_INVOKABLE void activate(int row);
    Q_INVOKABLE QVariantMap rowAt(int row) const;
    // Карта активного файла. Своя (Skeleton) приходит сразу и держится, пока
    // сервер молчит; ответ сервера её заменяет — он точнее.
    Q_INVOKABLE void applySymbols(const QVariantList &items, bool fromServer);

signals:
    void queryChanged();
    void rowsChanged();
    void activePathChanged();
    // Нужна карта файла: спрашивает контроллер — палитра не знает ни про
    // языковой сервер, ни про разбор дерева.
    void symbolsNeeded(const QString &path);
    // Выбор строки. path пустой — активный файл без пути (новая вкладка):
    // открывать нечего, только перейти к строке.
    void activated(const QString &path, int line);

private:
    void rebuild();
    void rebuildFiles();
    void rebuildLine();
    void rebuildSymbols();
    void rebuildText();
    // Отбор уже полученной карты по запросу: без него каждая буква после `@`
    // дёргала бы сервер заново.
    void filterSymbols();
    // Строки режима `#` — из модели поиска (она ходит по проекту в фоне).
    void takeSearchRows();

    FileTreeModel *m_tree = nullptr;
    ProjectSearchModel *m_search = nullptr;
    QTimer *m_searchTimer = nullptr;

    QString m_query;
    Mode m_mode = Files;
    // Запрос без префикса и без пробелов по краям: по нему сравниваются строки.
    QString m_needle;
    QString m_activePath;
    QVariantList m_rows;
    // Карта файла и её паспорт: для какого пути, от кого и спрашивали ли уже.
    QVariantList m_symbols;
    QString m_symbolsPath;
    bool m_symbolsFromServer = false;
    bool m_symbolsAsked = false;
    QString m_hint;
    QString m_note;
    bool m_busy = false;
};
