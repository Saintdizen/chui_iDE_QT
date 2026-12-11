#pragma once

#include <QString>
#include <QVector>
#include <QtGlobal>

// SessionSnapshot — снимок сессии для восстановления после падения (hot exit):
// какие вкладки были открыты, у каких остались несохранённые правки, как эти
// правки будут записаны (BOM и CRLF), где стояли каретки и какая вкладка была
// активной.
//
// Почему это отдельный юнит, а не метод контроллера:
//   * текст попадает в снимок только тогда, когда его больше нигде нет — у
//     «Безымянного» и у изменённой вкладки; чистая вкладка восстанавливается
//     чтением с диска (иначе снимок десяти вкладок весил бы как проект);
//   * BOM и CRLF помнит и CodeDocument, поэтому снимок обязан помнить их тоже:
//     без флагов восстановление переписало бы CRLF-файл в LF на первом Ctrl+S;
//   * потолки (число вкладок, один буфер, весь снимок) не дают снимку вырасти в
//     копию проекта, а то, что не влезло, помечается (textDropped) — терять
//     несохранённое молча нельзя.
// Формат — JSON: его видно глазами и можно разобрать без этого класса.

// Потолки снимка. Значения по умолчанию — как у открытия файла в CodeDocument
// (16 МБ) и запас на десяток таких: снимок не должен ни упереться в память, ни
// писать мегабайты на каждый тик таймера. Объявлены вне класса: значение по
// умолчанию у параметра функции-члена с вложенной структурой компилятор
// разобрать не может — класс в этот момент ещё не доопределён.
struct SessionLimits
{
    int maxEntries = 64;
    int maxTextBytes = 16 * 1024 * 1024;
    qint64 maxTotalBytes = 64 * 1024 * 1024;
};

class SessionSnapshot
{
public:
    struct Entry
    {
        // Абсолютный путь файла; пусто — вкладка без файла («Безымянный»).
        QString path;
        // Имя вкладки без файла («Без имени 3»).
        QString displayName;
        // Текст буфера; пусто и hasText == false — читать с диска.
        QString text;
        bool hasText = false;
        // Текст не влез в потолок снимка: вкладка восстановится, правки — нет.
        bool textDropped = false;
        // Вид записи: как текст ляжет на диск (в буфере всегда \n без BOM).
        bool bom = false;
        bool crlf = false;
        // Были ли в буфере несохранённые правки: без этого флага вкладка
        // восстановилась бы чистой, и Ctrl+S не переписал бы файл.
        bool modified = false;
        // Каретка: строка и столбец с единицы, 0 — место неизвестно.
        int line = 0;
        int column = 0;
    };

    struct Session
    {
        QString projectPath;
        QVector<Entry> entries;
        // Строка активной вкладки в entries; -1 — не запомнена.
        int activeIndex = -1;
        // Сколько вкладок не влезло в потолок: об этом надо сказать словами.
        int droppedEntries = 0;

        bool isEmpty() const { return entries.isEmpty(); }
    };

    // Версия формата: снимок другой версии не разбирается — лучше не
    // восстановить вкладки, чем восстановить их неправильно.
    static constexpr int kVersion = 1;

    // session.json рядом с ai.ini, lsp.ini и editor.ini; CHUI_SESSION_JSON
    // подменяет путь — тесты и смоук не трогают боевой снимок.
    static QString filePath();

    // Нужен ли тексту снимок: у вкладки без файла его нет ни на диске, ни в
    // истории, а у изменённой он расходится с файлом. Чистая вкладка при
    // восстановлении читается с диска.
    static bool needsText(const QString &path, bool modified);

    static QString toJson(const Session &session, const SessionLimits &limits = SessionLimits());
    static bool fromJson(const QString &json, Session *session, QString *error = nullptr);
    // Атомарная запись готового текста (QSaveFile): половина снимка хуже, чем
    // его отсутствие.
    static bool write(const QString &json, QString *error = nullptr);
    static bool save(const Session &session, QString *error = nullptr,
                     const SessionLimits &limits = SessionLimits());
    // false — снимка нет (это не ошибка: восстанавливать нечего); error
    // заполняется только когда файл есть, но испорчен.
    static bool load(Session *session, QString *error = nullptr);
};
