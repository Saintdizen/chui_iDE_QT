#pragma once

#include <QAbstractItemModel>
#include <QHash>
#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVector>

// Лента чата одной HTML-страницей (qml/chat/ChatWebFeed.qml, WebEngine).
//
// Строки берутся из ChatFeedModel:
// готовые блоки markdown (Markdown::blocks) уже несут html, поэтому разметка
// записи собирается здесь, до QML, ровно как раньше собирались блоки.
//
// Страница грузится один раз полным документом (document()), дальше идут
// только изменения (sync): перезагрузка документа на каждом токене сбрасывала
// бы прокрутку и выделение.
class ChatFeedHtml : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    // Модель ленты (экземпляр ChatFeedModel в QML). Своих данных не держит.
    Q_PROPERTY(QAbstractItemModel *source READ source WRITE setSource NOTIFY sourceChanged)
    // Плотность ленты из ai.ini (compact | detailed): меняет только отступы,
    // поэтому едет классом на <body>.
    Q_PROPERTY(QString density READ density WRITE setDensity NOTIFY densityChanged)
public:
    explicit ChatFeedHtml(QObject *parent = nullptr);

    QAbstractItemModel *source() const { return m_source; }
    void setSource(QAbstractItemModel *source);
    QString density() const { return m_density; }
    void setDensity(const QString &density);

    // Полный документ: стили, скрипт страницы и все строки.
    Q_INVOKABLE QString document();
    // Страница перезагружена (первая загрузка, смена треда): то, что уже
    // ушло в неё, больше не в ней — следующий sync пришлёт всё заново.
    Q_INVOKABLE void pageReloaded();

    // Значок инструмента в шапке карточки вызова: имя инструмента → файл
    // в :/icons. Правило жило в qml/ui/ToolIcon.qml, но разметку ленты теперь
    // собирает этот файл, и знать про значки больше некому.
    static QString iconFileForTool(const QString &tool);

signals:
    void sourceChanged();
    void densityChanged();
    // order — id строк в порядке модели (свежая первой), rows — [{id, kind,
    // html}] только для новых и изменившихся, removed — id пропавших.
    void sync(const QVariantList &order, const QVariantList &rows, const QStringList &removed);

private slots:
    void flush();

private:
    void schedule();
    // Значок строки: span с классом файла значка; форму даёт CSS-маска из
    // SVG (см. iconCss), цвет — currentColor, то есть тот же, что у подписи.
    // accent — значок идёт акцентом: так помечен идущий вызов и живые мысли.
    static QString iconHtml(const QString &file, bool accent = false);
    static QString iconCss();
    static QVariant role(const QModelIndex &index, const QHash<QByteArray, int> &roles,
                         const char *name);
    QString rowId(const QModelIndex &index, const QHash<QByteArray, int> &roles) const;
    QString rowHtml(const QModelIndex &index, const QHash<QByteArray, int> &roles) const;
    QString stepHtml(QAbstractItemModel *step) const;
    // member — строка-член раскрытой группы: рисуется своей карточкой, а не
    // сводкой группы (сводку рисует голова).
    QString stepRowHtml(const QModelIndex &index, const QHash<QByteArray, int> &roles,
                        bool member = false) const;
    QString promptHtml(const QModelIndex &index, const QHash<QByteArray, int> &roles) const;
    QString rowSignature(const QModelIndex &index, const QHash<QByteArray, int> &roles) const;
    QString blocksHtml(const QVariantList &blocks) const;
    QString attachmentsHtml(const QVariantList &chips) const;
    // Миниатюра картинки-вложения data-URL-ом: страница живёт на chui:// и
    // file:// не откроет, поэтому 40×40 превью едет в разметке. Результат
    // кэшируется по url — миниатюра не пересобирается на каждой пересборке.
    QString thumbUrl(const QString &fileUrl) const;
    static QString pageCss();
    static QString pageJs();
    // Структура ленты поменялась (вставка, удаление, сброс): кэш строк больше
    // не соответствует модели, нужен полный проход в следующем flush.
    void invalidate();

    QAbstractItemModel *m_source = nullptr;
    QString m_density = QStringLiteral("compact");
    QTimer m_timer;
    // Что уже показано странице: id → html, id → подпись содержимого (чтобы не
    // пересобирать разметку строк, которые не менялись) и порядок id.
    QHash<QString, QString> m_sent;
    QHash<QString, QString> m_html;
    QHash<QString, QString> m_signature;
    // Полный проход нужен после структурной правки модели: порядок строк и их
    // id могли поменяться. Иначе flush разбирает только строки из
    // m_dirtyRows — те, что пришли в dataChanged.
    bool m_full = true;
    QSet<int> m_dirtyRows;
    QVector<QString> m_order;
    // url вложения → data-URL миниатюры (пустая строка — файл не читается).
    mutable QHash<QString, QString> m_thumbs;
};
