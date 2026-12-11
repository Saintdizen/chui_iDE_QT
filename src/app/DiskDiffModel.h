// DiskDiffModel — «вкладка против диска»: строки readonly-просмотра, числа
// «сколько добавлено и удалено» и ответ на вопрос «есть ли что возвращать».
//
// Сравнение живёт здесь, а не в разметке QML: так его видно тесту без окна —
// ровно как у CommandRegistry и RecentFilesModel. Текст с диска читает
// CodeDocument::readDiskText — тот же путь, что при открытии файла (BOM снят,
// CRLF сведён к \n): иначе вкладка и диск одного и того же файла выглядели бы
// разными из-за одних переводов строк.
//
// Возврата к диску здесь нет: перечитывание вкладки делает контроллер
// (CodeDocument::load плюс сервер и индекс), а модель только говорит, есть ли
// что возвращать (canRevert). Окно после возврата показывает «одно и то же» —
// это и есть ответ, что возврат удался.
#pragma once

#include "document/LineDiff.h"

#include <QAbstractListModel>
#include <QQmlEngine>
#include <QString>
#include <QVariantMap>
#include <QVector>

class DiskDiffModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Создаётся ApplicationController")

public:
    // Что показывает окно — словами, а не разбором пустого списка в QML.
    enum State {
        Empty,      // ничего не сравнивали
        Untitled,   // у вкладки нет файла: сравнивать не с чем
        Missing,    // файла на диске нет (не сохраняли или удалили)
        Unreadable, // файл не читается: двоичный, больше потолка, нет прав
        Same,       // на диске и во вкладке одно и то же
        Differs,    // есть отличия
    };
    Q_ENUM(State)

    enum Roles {
        KindRole = Qt::UserRole + 1,
        TextRole,
        OldLineRole,
        NewLineRole,
    };
    Q_ENUM(Roles)

    Q_PROPERTY(QString path READ path NOTIFY diffChanged)
    Q_PROPERTY(State state READ state NOTIFY diffChanged)
    Q_PROPERTY(int count READ count NOTIFY diffChanged)
    Q_PROPERTY(int added READ added NOTIFY diffChanged)
    Q_PROPERTY(int removed READ removed NOTIFY diffChanged)
    Q_PROPERTY(int hunks READ hunks NOTIFY diffChanged)
    // Подпись под путём: «на диске и во вкладке одно и то же», «файла нет»,
    // текст ошибки чтения. Пустая — отличия видно по строкам и числам.
    Q_PROPERTY(QString note READ note NOTIFY diffChanged)
    // Есть что возвращать: отличаются и файл на диске читается.
    Q_PROPERTY(bool canRevert READ canRevert NOTIFY diffChanged)

    explicit DiskDiffModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString path() const { return m_path; }
    State state() const { return m_state; }
    int count() const { return int(m_result.rows.size()); }
    // Числа и строки — из одного результата сравнения: второй копии нет.
    int added() const { return m_result.added; }
    int removed() const { return m_result.removed; }
    int hunks() const { return m_result.hunks; }
    QString note() const { return m_note; }
    bool canRevert() const { return m_state == Differs; }

    // Строка целиком: {kind, text, oldLine, newLine} — по ней проверяются
    // номера обеих сторон без ролей.
    Q_INVOKABLE QVariantMap rowAt(int row) const;

    // Ничего не сравнивали: активной вкладки нет. Подпись говорит об этом, а
    // не оставляет пустое окно без ответа.
    Q_INVOKABLE void clear();

    // Сравнить буфер вкладки с файлом на диске. Путь и текст берёт контроллер
    // у активного документа: у модели нет ни вкладок, ни редактора.
    void compare(const QString &path, const QString &bufferText);

signals:
    void diffChanged();

private:
    void setResult(State state, LineDiff::Result result, const QString &note);

    QString m_path;
    State m_state = State::Empty;
    LineDiff::Result m_result;
    QString m_note;
};
