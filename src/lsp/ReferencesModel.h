#pragma once

#include <QAbstractListModel>
#include <QQmlEngine>
#include <QString>
#include <QVariantList>
#include <QVector>

// ReferencesModel — «кто это использует» (Shift+F12): ответ
// textDocument/references, свёрнутый в строки той же формы, что у панели поиска
// по проекту: путь от корня, номер строки с единицы и текст самой строки файла.
// Enter в панели открывает файл на этой строке — путь чтения и перехода уже
// написан для поиска по проекту.
class ReferencesModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by ApplicationController")
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    // Имя символа, про который спрашивали: подпись шапки панели.
    Q_PROPERTY(QString symbol READ symbol NOTIFY resultChanged)
    // Строка состояния панели: «ссылок — N», «ничего не найдено» или причина,
    // по которой сервер не ответил. Молчание за «никто не использует» не выдаём.
    Q_PROPERTY(QString note READ note NOTIFY resultChanged)

public:
    enum Roles {
        // Путь от корня проекта — так строка и показывается в панели.
        FileRole = Qt::UserRole + 1,
        // Абсолютный путь: его получает openPath() при переходе.
        PathRole,
        // Номер строки с единицы (LSP считает с нуля).
        LineRole,
        CharacterRole,
        // Текст строки файла: видно, что за ссылка, не открывая её.
        TextRole,
    };
    Q_ENUM(Roles)

    explicit ReferencesModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return int(m_rows.size()); }
    QString symbol() const { return m_symbol; }
    QString note() const { return m_note; }

    // Ответ сервера: места в виде {path, line (с нуля), character}. root нужен,
    // чтобы путь строки сократился до «src/app/Main.cpp». Пустая строка файла
    // (его успели удалить) не мешает переходу — просто текста нет.
    void setResults(const QString &root, const QString &symbol, const QVariantList &locations);
    // Сервер не умеет ссылки, документ не открыт или ответа не будет: панель
    // говорит причину словами, а не показывает пустой список.
    void setNote(const QString &symbol, const QString &note);
    // Новый запрос: строки прошлого ответа к нему не относятся.
    void clear(const QString &symbol = QString());

    // Одна строка целиком по номеру: {file, path, line, character, text}.
    // Нужна QML, когда переходят клавишей, а не делегатом: номера ролей через
    // границу QML тянуть не надо.
    Q_INVOKABLE QVariantMap rowInfo(int row) const;

signals:
    void countChanged();
    void resultChanged();

private:
    struct Row {
        QString file;
        QString path;
        int line = 1;
        int character = 0;
        QString text;
    };
    QVector<Row> m_rows;
    QString m_symbol;
    QString m_note;
};
