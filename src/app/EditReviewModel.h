// EditReviewModel — обзор правки агента прямо в редакторе, а не карточкой в
// ленте: какие строки тронуты, переход по участкам и «было/стало» у каждого.
//
// Зачем своя модель, а не карточка ленты: карточка живёт в переписке и
// уводит взгляд от кода, а правку принимают, глядя на файл. Сравнение —
// LineDiff (patience) против снимка, который FileHistory делает перед каждой
// правкой агента; второй копии старого текста нет.
//
// Приёмка по кускам, а не только целым ходом: у каждого участка своё
// «оставить» и «вернуть как было». «Вернуть» правит сам буфер (QTextCursor по
// QTextDocument документа), а не диск: правка ложится в undo-стек, вкладка
// становится несохранённой, и «Вернуть как было» в ленте после этого честно
// откажет — файл уже правили. «Оставить» ничего не пишет: в файле уже то,
// что записал агент, и снимок остаётся страховкой в ленте.
//
// «Было/стало» — переключатель показа текста участка: сам текст документа не
// подменяется (иначе каретка, язык и сохранение видели бы чужой файл), старые
// строки показывает плашка в редакторе рядом с подсвеченными строками.
#pragma once

#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

// Полный тип: Q_PROPERTY с указателем на CodeDocument moc разворачивает, и
// вперёд объявленного класса ему мало.
#include "document/CodeDocument.h"

class EditReviewModel : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Создаётся ApplicationController")

public:
    explicit EditReviewModel(QObject *parent = nullptr);

    // Обзор открыт и есть что показывать: у него есть документ и хотя бы
    // один нерешённый участок. Пересоздаётся на каждой правке.
    Q_PROPERTY(bool active READ active NOTIFY changed)
    // Путь относительно корня проекта — как его называет лента и FileHistory.
    Q_PROPERTY(QString path READ path NOTIFY changed)
    // Документ, для которого открыт обзор: редактор сверяет его со своим,
    // прежде чем красить (одна вкладка — один буфер).
    Q_PROPERTY(CodeDocument *document READ document NOTIFY changed)
    // Участков всего и решённых — для подписи «участок 2 из 5».
    Q_PROPERTY(int hunkCount READ hunkCount NOTIFY changed)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY changed)
    // Текущий участок и строка в редакторе, к которой он ведёт (с единицы).
    Q_PROPERTY(int currentIndex READ currentIndex NOTIFY currentChanged)
    Q_PROPERTY(int currentLine READ currentLine NOTIFY currentChanged)
    // Участок целиком: {index, oldFirst, oldLast, newFirst, newLast, oldText,
    // newText, state, line, label}. QML по нему рисует плашку.
    Q_PROPERTY(QVariantMap current READ current NOTIFY currentChanged)
    // Что подсветить редактору: [{firstLine, lastLine, kind}], kind — added
    // или removed. Строки с единицы, как у lineAt.
    Q_PROPERTY(QVariantList marks READ marks NOTIFY changed)
    // Показывать «было» вместо «стало» в плашке.
    Q_PROPERTY(bool showBefore READ showBefore WRITE setShowBefore NOTIFY showBeforeChanged)
    // Подпись под путём: «правка агента: 3 участка» или почему обзора нет.
    Q_PROPERTY(QString note READ note NOTIFY changed)

    bool active() const;
    QString path() const { return m_path; }
    CodeDocument *document() const { return m_document; }
    int hunkCount() const { return int(m_hunks.size()); }
    int pendingCount() const;
    int currentIndex() const { return m_current; }
    int currentLine() const;
    QVariantMap current() const;
    QVariantList marks() const;
    bool showBefore() const { return m_showBefore; }
    void setShowBefore(bool before);
    QString note() const;

    // Открыть обзор правки: путь от корня проекта, старый текст (из снимка
    // FileHistory) и документ, на который обзор ложится. Пустой старый текст —
    // файл создан правкой (тогда все строки — добавленные).
    void openFor(CodeDocument *document, const QString &relativePath, const QString &before);
    // Правку отменили в ленте («вернуть как было») — обзора больше нет.
    void clear();

    // Переход по участкам. next/prev — по кругу; возвращают false, когда
    // переходить некуда (участок один).
    Q_INVOKABLE bool next();
    Q_INVOKABLE bool prev();
    Q_INVOKABLE bool select(int index);
    // Решение по участку. Пустая строка — сделано, иначе причина отказа.
    Q_INVOKABLE QString accept(int index);
    Q_INVOKABLE QString revert(int index);
    // По всем участкам разом: «оставить всё» закрывает обзор, «вернуть всё»
    // возвращает буфер к снимку целиком (одной записью undo).
    Q_INVOKABLE QString acceptAll();
    Q_INVOKABLE QString revertAll();
    Q_INVOKABLE void close();
    Q_INVOKABLE bool toggleBefore();

signals:
    void changed();
    void currentChanged();
    void showBeforeChanged();

private:
    struct Hunk
    {
        int oldFirst = 0;
        int oldLast = 0;
        int newFirst = 0;
        int newLast = 0;
        // Куда вставлять, если новых строк нет (чистое удаление): номер строки
        // нового текста, перед которой стоял удалённый кусок. 1 — перед первой,
        // lineCount()+1 — в конец.
        int newAt = 0;
        QStringList oldLines;
        QStringList newLines;
        bool accepted = false;

        int oldCount() const { return oldFirst > 0 ? oldLast - oldFirst + 1 : 0; }
        int newCount() const { return newFirst > 0 ? newLast - newFirst + 1 : 0; }
        // Ключ участка для памяти о принятых: старые строки — его лицо, они
        // не меняются, пока участок не откатили.
        QString key() const
        {
            return QStringLiteral("%1:%2").arg(oldFirst).arg(oldLast);
        }
        // Строка в новом тексте, где участок виден (для перехода кареткой).
        int line() const { return newFirst > 0 ? newFirst : newAt; }
    };

    void rebuild();
    void setHunks(QVector<Hunk> hunks);
    void refreshMarks();
    // Заменить в буфере строки [newFirst..newLast] на oldLines. Пусто — нечего.
    QString revertHunk(const Hunk &hunk);
    void scheduleRebuild();
    void setCurrent(int index);

    QPointer<CodeDocument> m_document;
    QString m_path;
    QString m_before;
    QVector<Hunk> m_hunks;
    // Принятые участки: их ключи. Снимок при этом цел — откат в ленте ещё
    // возможен, а вот второй раз «оставить» спрашивать не за что.
    QStringList m_accepted;
    int m_current = -1;
    bool m_showBefore = false;
    // Пересчёт участков после правки буфера — по паузе: набор в редакторе
    // иначе гонял бы LineDiff по всему файлу на каждую букву.
    QTimer m_rebuildTimer;
};
