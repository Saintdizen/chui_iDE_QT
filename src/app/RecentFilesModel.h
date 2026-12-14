// RecentFilesModel — две истории одного назначения, которые ведёт контроллер:
//
//   недавние (Ctrl+Shift+E) — MRU-список открытых путей без удаления:
//                            строки для попапа «Недавние файлы…»;
//   закрытые (Ctrl+Shift+U) — стек последних закрытых вкладок вместе с местом
//                            каретки: «вернуть закрытую вкладку».
//
// Разбор и строки живут здесь, а не в разметке QML: так их видно тесту без
// окна — ровно как у CommandRegistry (палитра команд) и FilePaletteModel
// (палитра файлов). Попап у «недавних» тот же самый (qml/panels/FilePalette.qml):
// модель отдаёт те же count/rows/hint/note/activate, поэтому второй разметки
// для списка не появилось.
//
// Файл открывает Main.qml по сигналу activated(path, line): у модели нет ни
// вкладок, ни редактора. У неё нет и записи на диск — история живёт одну сессию.
// Недавние и закрытые — состояния сессии, как и стек отмены редактора; после
// перезапуска список начинается заново.
#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

class RecentFilesModel : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Создаётся ApplicationController")
    // Запрос по списку недавних (попап показывает поле ввода).
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    Q_PROPERTY(int count READ count NOTIFY rowsChanged)
    Q_PROPERTY(QVariantList rows READ rows NOTIFY rowsChanged)
    // Подсказка в поле попапа.
    Q_PROPERTY(QString hint READ hint NOTIFY queryChanged)
    // Почему список пуст: «Недавних файлов нет» или «Ничего не найдено».
    Q_PROPERTY(QString note READ note NOTIFY rowsChanged)
    // Сколько закрытых вкладок помнит стек. Есть что вернуть — можно и сказать.
    Q_PROPERTY(int closedCount READ closedCount NOTIFY closedChanged)

public:
    explicit RecentFilesModel(QObject *parent = nullptr);

    // Потолки: список без конца бесполезен (по нему не найти), а стек без дна
    // держал бы пути файлов, которые уже никто не вернёт.
    static constexpr int kMaxRecent = 30;
    static constexpr int kMaxClosed = 20;

    QString query() const { return m_query; }
    void setQuery(const QString &query);
    int count() const { return int(m_rows.size()); }
    QVariantList rows() const { return m_rows; }
    QString hint() const;
    QString note() const;
    int closedCount() const { return int(m_closed.size()); }

    // Файл открыли: он первый в «недавних», а «закрытым» больше не числится —
    // стек помнит только то, что закрыто сейчас.
    void noteOpened(const QString &path);
    // Вкладку закрыли: путь и место каретки (строка и столбец с единицы, 0 —
    // место неизвестно). Вкладка без файла («Без имени N») не запоминается:
    // на диске её нет, возвращать нечего.
    void noteClosed(const QString &path, int line, int column);
    // Верхушка стека: закрытую вкладку снимает и отдаёт её путь с местом.
    // Пустой словарь — закрытых нет (это не ошибка: закрывать было нечего).
    Q_INVOKABLE QVariantMap takeClosed();
    // Путь пропал с диска или не открылся: из обеих историй убираем — иначе
    // строка списка вела бы в никуда, а «вернуть» возвращало бы ошибку.
    void forget(const QString &path);

    // Открытие попапа: пустой запрос — целый список.
    Q_INVOKABLE void reset();
    // Enter или клик по строке: путь и место каретки уходят сигналом activated.
    Q_INVOKABLE void activate(int row);
    Q_INVOKABLE QVariantMap rowAt(int row) const;

signals:
    void queryChanged();
    void rowsChanged();
    void closedChanged();
    // Выбор строки. line = 0 — место неизвестно (файл ни разу не закрывали):
    // открываем с начала.
    void activated(const QString &path, int line);

private:
    // Значение строки (для стека) и столбца (для восстановления каретки).
    struct Entry
    {
        QString path;
        int line = 0;
        int column = 0;
    };

    void rebuild();
    // Путь наверх «недавних»: повтор открытия не плодит строку, а поднимает
    // существующую — по списку из одних повторов ничего не найти.
    void touch(const QString &path);
    int indexOfRecent(const QString &path) const;

    QVector<Entry> m_recent;
    QVector<Entry> m_closed;
    QVariantList m_rows;
    QString m_query;
};
