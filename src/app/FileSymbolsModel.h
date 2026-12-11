// FileSymbolsModel — карта активного файла: один список объявлений на три
// показа — островок символов (Ctrl+Shift+O), строку крошек под полосой вкладок
// и закреплённую строку при прокрутке.
//
// Карту собирает контроллер: ответ сервера (textDocument/documentSymbol), а
// пока его нет — своя (Skeleton). Вид строки тот же, что у палитры (`@символ`),
// поэтому островок и палитра читаются одинаково, а вид карты один на оба
// источника: {name, container, kindName, detail, depth, line, endLine}, строки
// сервера и Skeleton считаются с нуля.
//
// Здесь только то, что видно без окна: отбор по запросу, цепочка крошек по
// строке и номер строки для перехода. Поэтому островок и крошки проверяются
// тестом без QML, как палитра и «Проблемы».
#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QVariantList>
#include <QVector>

class FileSymbolsModel : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Создаётся ApplicationController")
    // Файл, к которому относится карта: активная вкладка. Ставит контроллер —
    // модель не знает ни про вкладки, ни про сервер.
    Q_PROPERTY(QString path READ path NOTIFY mapChanged)
    // Фильтр островка: подстрока по имени, контейнеру и виду.
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY rowsChanged)
    Q_PROPERTY(int count READ count NOTIFY rowsChanged)
    // Строки островка: {name, dir, depth, line} — line с единицы, как gotoLine.
    Q_PROPERTY(QVariantList rows READ rows NOTIFY rowsChanged)
    // Почему список пуст: «Объявлений не нашлось», «Сервер не нашёл» и т. п.
    Q_PROPERTY(QString note READ note NOTIFY rowsChanged)
    // Карта пришла от сервера (иначе — своя, по разбору файла).
    Q_PROPERTY(bool fromServer READ fromServer NOTIFY mapChanged)
    // Счётчик правок карты. Нужен связям QML: крошки и закреплённая строка
    // зависят от карты, а не от числа строк в ней, и без этого счётчика смена
    // карты при той же длине списка осталась бы незамеченной (своя карта
    // уступила место ответу сервера).
    Q_PROPERTY(int mapRevision READ mapRevision NOTIFY mapChanged)

public:
    explicit FileSymbolsModel(QObject *parent = nullptr);

    // Активная вкладка. Другой путь — прежняя карта чужая и снимается: крошки
    // над новым файлом по старой карте указывали бы не туда.
    void setPath(const QString &path);
    QString path() const { return m_path; }

    void setQuery(const QString &query);
    QString query() const { return m_query; }

    // Карта файла того же вида, что у палитры. fromServer=false — своя
    // (Skeleton): у неё нет вида объявления, зато есть границы узлов. Ответ
    // сервера свою карту заменяет, своя опоздавшая — не затирает сервер.
    void applySymbols(const QString &path, const QVariantList &items, bool fromServer);

    int count() const { return int(m_rows.size()); }
    QVariantList rows() const { return m_rows; }
    QString note() const { return m_note; }
    bool fromServer() const { return m_fromServer; }
    int mapRevision() const { return m_revision; }

    // Хлебные крошки: цепочка объявлений, накрывающих строку (с единицы), от
    // внешнего к внутреннему — {name, line, kind}. Пусто — строка вне
    // объявлений (или карты нет). Глубина и границы уже в карте, поэтому
    // дерево разбора здесь не нужно.
    Q_INVOKABLE QVariantList crumbs(int line) const;
    // Строка островка → строка файла (с единицы); 0 — за пределами списка.
    Q_INVOKABLE int lineAt(int row) const;

signals:
    void mapChanged();
    void rowsChanged();

private:
    struct Item
    {
        QString name;
        QString container;
        QString kind;
        QString detail;
        int depth = 0;
        int line = 0;    // строка имени (с нуля)
        int endLine = 0; // последняя строка объявления (с нуля)
    };

    void rebuildRows();
    // Строка карты → объявление. Границы: line — строка имени, endLine —
    // конец тела. У ответа сервера это разные поля (blockEndLine), у своей
    // карты — endLine узла разбора.
    static Item itemFrom(const QVariantMap &symbol);

    QString m_path;
    QString m_query;
    QVariantList m_rows;
    QString m_note;
    QVector<Item> m_items;
    bool m_fromServer = false;
    // Считается по правкам карты, а не по времени: QML видит, что карта другая.
    int m_revision = 0;
};
