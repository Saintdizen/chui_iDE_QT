// LocalHistoryModel — «История файла» (Local History): версии файла по времени
// (снимки FileHistory) и дифф выбранной версии против того, что лежит на диске.
//
// Механизм один с откатом правок агента (ai/FileHistory): тот же каталог, тот
// же стек на файл, тот же отпечаток диск-байтов. Отличие в том, кто и когда
// снимает слой: агент — перед своим edit_file/write_file (origin «agent»),
// редактор — перед обычным сохранением (FileHistory::recordSave, origin
// «save»). Восстановление версии из истории слой не расходует и сначала
// записывает текущее состояние в историю — восстановление обратимо.
//
// Строки модели — строки диффа (те же роли, что у DiskDiffModel), список версий
// — свойство versions: окно рисует и список, и дифф без второй модели, а
// проверяется всё без окна и без контроллера.
#pragma once

#include "ai/FileHistory.h"
#include "document/LineDiff.h"

#include <QAbstractListModel>
#include <QQmlEngine>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

class LocalHistoryModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Создаётся ApplicationController")

public:
    // Что показывает окно — словами, а не разбором пустого списка в QML.
    enum State {
        Empty,     // история не открывалась
        Untitled,  // у вкладки нет файла: истории у неё нет
        NoHistory, // снимков файла нет (не сохраняли и агент не правил)
        Differs,   // выбранная версия отличается от файла на диске
        Same,      // выбранная версия совпадает с файлом на диске
    };
    Q_ENUM(State)

    enum Roles {
        KindRole = Qt::UserRole + 1,
        TextRole,
        OldLineRole,
        NewLineRole,
    };
    Q_ENUM(Roles)

    Q_PROPERTY(QString path READ path NOTIFY changed)
    // Путь от корня проекта — так его называют лента и FileHistory.
    Q_PROPERTY(QString relativePath READ relativePath NOTIFY changed)
    Q_PROPERTY(State state READ state NOTIFY changed)
    Q_PROPERTY(QString note READ note NOTIFY changed)
    // Версии от новых к старым: [{id, label, originLabel, sizeLabel, selected}].
    Q_PROPERTY(QVariantList versions READ versions NOTIFY changed)
    Q_PROPERTY(int count READ count NOTIFY changed)
    Q_PROPERTY(int selected READ selected NOTIFY changed)
    Q_PROPERTY(QString selectedId READ selectedId NOTIFY changed)
    Q_PROPERTY(int added READ added NOTIFY changed)
    Q_PROPERTY(int removed READ removed NOTIFY changed)
    Q_PROPERTY(int hunks READ hunks NOTIFY changed)
    // Есть что восстанавливать: версия выбрана и отличается от диска.
    Q_PROPERTY(bool canRestore READ canRestore NOTIFY changed)

    explicit LocalHistoryModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString path() const { return m_path; }
    QString relativePath() const { return m_relative; }
    QString root() const { return m_root; }
    // Отпечаток файла на диске в момент открытия окна: по нему восстановление
    // отличает «тот же файл, что видел человек» от изменённого после выбора.
    QString diskSha1() const { return m_diskSha1; }
    State state() const { return m_state; }
    QString note() const { return m_note; }
    QVariantList versions() const;
    int count() const { return int(m_result.rows.size()); }
    int selected() const { return m_selected; }
    QString selectedId() const;
    int added() const { return m_result.added; }
    int removed() const { return m_result.removed; }
    int hunks() const { return m_result.hunks; }
    bool canRestore() const;

    // Строка диффа целиком: {kind, text, oldLine, newLine} — по ней
    // проверяются номера обеих сторон без ролей.
    Q_INVOKABLE QVariantMap rowAt(int row) const;

    // Открыть историю файла: корень проекта и абсолютный путь файла. Пустой
    // путь — «у вкладки нет файла», об этом говорит состояние Untitled.
    void open(const QString &root, const QString &absolutePath);
    // Перечитать историю и диск (после восстановления): выбранная версия
    // остаётся выбранной, если она ещё в списке.
    void refresh();
    Q_INVOKABLE void select(int row);
    Q_INVOKABLE void clear();

signals:
    void changed();

private:
    void reload(bool keepSelection);
    void applyDiff();
    void setResult(State state, LineDiff::Result result, const QString &note);
    QVariantMap versionAt(int index) const;

    QString m_root;
    QString m_path;
    QString m_relative;
    QVector<FileHistory::Entry> m_entries;
    int m_selected = -1;
    // Текст и отпечаток файла на диске: читаются один раз на открытие/выбор —
    // по ним дифф и сверка восстановления.
    QString m_diskText;
    QString m_diskSha1;
    LineDiff::Result m_result;
    State m_state = State::Empty;
    QString m_note;
};
