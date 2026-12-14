// MultiBufferModel — результаты поиска по проекту и «Проблем» одним правимым
// буфером (Zed): куски файлов с заголовком «── путь:строка ──», правка на
// месте и запись обратно в файлы.
//
// Зачем: панель показывает строки, а замена — диалог с диффом; поправить три
// места в разных файлах можно только тремя вкладками. Здесь куски лежат рядом,
// правятся как обычный текст, а Ctrl+S раскладывает правки по файлам тем же
// путём, что правки языкового сервера (FileTools::applyServerEdits: границы
// проекта, BOM/CRLF, QSaveFile), и тем же следом — открытые вкладки, сервер и
// индекс проекта узнают о записи через reloadAfterServerEdit.
//
// Заголовки участков — не текст файлов: их нельзя менять, добавлять или
// удалять. При записи проверяется и число заголовков, и путь с номером строки
// в каждом; не сошлось — не записано ничего. Строки кода под заголовком — ровно
// те, что лежат в файле с этой строки; если файл на диске уже не тот, что при
// сборке буфера, запись отказывает, а не затирает чужую правку.
//
// Окно участка — kContext строк до и после совпадения; окна одного файла,
// которые пересекаются или стоят вплотную, склеиваются в один участок.
#pragma once

#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVector>

// Полный тип: Q_PROPERTY с указателем на CodeDocument moc разворачивает, и
// вперёд объявленного класса ему мало.
#include "document/CodeDocument.h"

class MultiBufferModel : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Создаётся ApplicationController")
    // Документ буфера — обычная вкладка без файла: правки, undo, каретка и
    // подсветка работают как в любом файле, а раскладку по файлам делает save().
    Q_PROPERTY(CodeDocument *document READ document NOTIFY changed)
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(QString title READ title NOTIFY changed)
    Q_PROPERTY(int excerptCount READ excerptCount NOTIFY changed)
    Q_PROPERTY(QString note READ note NOTIFY changed)

public:
    // Место, ради которого собирается буфер: абсолютный путь и строка с 1.
    struct Hit
    {
        QString path;
        int line = 0;
    };

    explicit MultiBufferModel(QObject *parent = nullptr);

    CodeDocument *document() const { return m_document; }
    bool active() const { return !m_excerpts.isEmpty(); }
    QString title() const { return m_title; }
    int excerptCount() const { return int(m_excerpts.size()); }
    QString note() const { return m_note; }

    // Собрать буфер: root — корень проекта (для путей в заголовках и границ
    // записи), hits — строки поиска или диагностики (абсолютные пути, строки
    // с единицы). Существующий документ переиспользуется: вкладка остаётся
    // одна, а не плодится на каждый поиск.
    void open(const QString &root, const QString &title, const QVector<Hit> &hits);
    // Разложить правки буфера по файлам. Пустая строка — записали (или менять
    // нечего) и m_note говорит, что именно; иначе причина, и не записано
    // ничего. writtenPaths — абсолютные пути файлов, куда легли правки.
    QString save(QStringList *writtenPaths = nullptr);
    // Забыть участки: вкладку закрыли или собрали новый буфер.
    void clear();

signals:
    void changed();

private:
    struct Excerpt
    {
        // Путь от корня — ровно то, что стоит в заголовке.
        QString relative;
        QString absolute;
        // Строка файла с единицы, с которой начинаются lines.
        int firstLine = 0;
        // Строки файла на момент сборки: с ними сверяется и заголовок, и диск.
        QStringList lines;
    };

    QPointer<CodeDocument> m_document;
    QString m_root;
    QString m_title;
    QString m_note;
    QVector<Excerpt> m_excerpts;
};
