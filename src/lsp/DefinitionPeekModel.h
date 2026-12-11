#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QVariantList>
#include <QVector>

#include <functional>

// DefinitionPeekModel — «определение в просмотре» (Alt+F12): ответ
// textDocument/definition не открывается вкладкой, а показывается островком над
// редактором. Строка панели — файл и строка объявления, тело панели — отрывок
// текста вокруг него, Enter открывает место вкладкой.
//
// Сервер вправе ответить несколькими целями (Location[]: объявление и
// определение, перегрузки, шаблон и его инстанцирование). Поэтому целей список:
// первая показана сразу, стрелки листают остальные, а не выбирают «первую
// попавшуюся» молча.
//
// Здесь только то, что видно без окна: строки списка целей, отрывок текста и
// причины, по которым показа нет. Поэтому модель проверяется тестом без QML.
class DefinitionPeekModel : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Создаётся ApplicationController")
    // Слово под кареткой: по нему видно, о чём спросили.
    Q_PROPERTY(QString symbol READ symbol NOTIFY resultsChanged)
    // Строка шапки: «мест — 2», «объявление не найдено» или причина, по которой
    // сервер не ответил. Пустая — ответа ещё нет («спрашиваю сервер…»).
    Q_PROPERTY(QString note READ note NOTIFY resultsChanged)
    Q_PROPERTY(int count READ count NOTIFY resultsChanged)
    // Цели: {file, path, line, character, text}. line — с единицы, как gotoLine.
    Q_PROPERTY(QVariantList targets READ targets NOTIFY resultsChanged)
    // Какая цель показана телом панели.
    Q_PROPERTY(int current READ current NOTIFY currentChanged)
    // Файл (от корня проекта) и строка (с единицы) показанной цели.
    Q_PROPERTY(QString file READ file NOTIFY currentChanged)
    Q_PROPERTY(int line READ line NOTIFY currentChanged)
    // Отрывок текста: {number, text, target} — number с единицы, target
    // помечает строку объявления (её и подсвечивает панель).
    Q_PROPERTY(QVariantList preview READ preview NOTIFY currentChanged)
    // Почему отрывка нет: «файл не читается», «строки N в файле нет».
    Q_PROPERTY(QString previewNote READ previewNote NOTIFY currentChanged)

public:
    // Чем читать файл цели. По умолчанию — с диска; контроллер подставляет
    // чтение открытых вкладок: в буфере может быть несохранённое, и превью
    // показывало бы не тот текст, что перед глазами.
    using Reader = std::function<QString(const QString &)>;

    explicit DefinitionPeekModel(QObject *parent = nullptr);

    void setReader(Reader reader) { m_reader = std::move(reader); }

    // Ответ сервера: места в виде {path, line (с нуля), character, endLine?}.
    // root нужен, чтобы путь строки сократился до «src/app/Main.cpp». endLine
    // (LocationLink и Location с диапазоном) задаёт конец объявления — тогда
    // отрывок показывает его целиком, а не окно вокруг первой строки.
    void setResults(const QString &root, const QString &symbol, const QVariantList &locations);
    // Сервер не умеет/ещё не поднялся, документа нет: панель говорит причину
    // словами, а не показывает пустой отрывок.
    void setNote(const QString &symbol, const QString &note);
    // Новый запрос: цели прошлого ответа к нему не относятся.
    void clear(const QString &symbol = QString());

    QString symbol() const { return m_symbol; }
    QString note() const { return m_note; }
    int count() const { return int(m_places.size()); }
    QVariantList targets() const { return m_targets; }
    int current() const { return m_current; }
    // Выбор цели. Файл перечитывается только при смене цели: стрелка по списку
    // из десяти мест не должна десять раз читать один и тот же файл.
    void setCurrent(int row);
    QString file() const;
    int line() const;
    QVariantList preview() const { return m_preview; }
    QString previewNote() const { return m_previewNote; }

    // Шаг по целям: стрелки в панели. За края не выходит.
    Q_INVOKABLE void step(int delta);

signals:
    void resultsChanged();
    void currentChanged();

private:
    struct Place
    {
        QString path;
        int line = 0;      // строка объявления (с нуля)
        int character = 0;
        int endLine = -1;  // конец объявления, если сервер его дал
    };

    void rebuildPreview();
    QString readFile(const QString &path) const;

    Reader m_reader;
    QString m_root;
    QString m_symbol;
    QString m_note;
    QVector<Place> m_places;
    QVariantList m_targets;
    QVariantList m_preview;
    QString m_previewNote;
    int m_current = -1;
};
