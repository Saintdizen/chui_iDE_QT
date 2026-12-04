#pragma once

#include "lsp/LspClient.h"
#include "lsp/LspSettings.h"

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>

class QTimer;

// LspManager — реестр серверов, их запуск и жизненный цикл.
//
// Клиент (LspClient) знает протокол, но не знает, что в проекте открывают
// разные файлы; здесь решается: по расширению выбрать язык, найти программу
// сервера в PATH, поднять его один раз на язык и дальше только гонять
// didOpen/didChange/didClose. Сервера, которого нет в системе, просто нет:
// ни ошибки, ни модального окна — в лог одна строка.
//
// Правки уходят с паузой (kUpdateDelayMs): сервер разбирает документ целиком,
// и на каждый символ это была бы лишняя нагрузка. За паузу правки копятся и
// уходят одним didChange — диапазонами, если сервер просит инкрементальную
// синхронизацию, иначе итоговым текстом. Семантические токены запрашиваются
// после того же изменения, что и didChange.
class LspManager : public QObject
{
    Q_OBJECT

public:
    explicit LspManager(QObject *parent = nullptr);
    ~LspManager() override;

    // Корень проекта: rootUri для серверов. Смена корня останавливает всё —
    // серверы держат индексы именно того дерева, с которым запускались.
    void setProjectRoot(const QString &path);
    QString projectRoot() const { return m_root; }

    // Документы. Путь — локальный файл; язык определяется по расширению.
    void openDocument(const QString &path, const QString &text);
    // Полная замена содержимого: перечитывание файла, «Сохранить как».
    void updateDocument(const QString &path, const QString &text);
    // Правка из редактора: position/removed — в UTF-16 (как у QString),
    // inserted — что встало на место удалённого. Позиции — в координатах
    // документа на момент правки, то есть так, как их ждёт LSP.
    void updateDocument(const QString &path, int position, int removed, const QString &inserted);
    void closeDocument(const QString &path);
    void saveDocument(const QString &path);

    // Вопросы к серверу про место в файле: наведение и переход к определению.
    // Позиция — LSP: строка и колонка с нуля. Ответ — сигналом; если сервер
    // для языка не поднят, ответа не будет вовсе.
    void requestHover(const QString &path, int line, int character);
    void requestDefinition(const QString &path, int line, int character);
    // Автодополнение для того же места. Ответ — сигналом completion().
    void requestCompletion(const QString &path, int line, int character);

    void stopAll();

    // Настройки серверов из lsp.ini: путь, аргументы, initializationOptions,
    // корень, включённость. Перезапускаются только языки, у которых изменился
    // итоговый запуск, — остальные серверы со своими индексами живут дальше.
    void setSettings(const LspSettings &settings);
    const LspSettings &settings() const { return m_settings; }

    // Язык сервера для файла ("" — сервера нет). static: нужно тестам и
    // логу, чтобы объяснить, почему для .md ничего не запустилось.
    static QString languageForPath(const QString &path);

    // Подмена реестра (тесты и отладка): languageId → «программа арг1 арг2».
    // Пустой список программ означает «сервера для языка нет».
    static void setServerOverride(const QHash<QString, QStringList> &servers);
    static void clearServerOverride();

    // Сколько серверов поднято (тесты и статусбар).
    int runningCount() const;

signals:
    // {line, character, endLine, endCharacter, severity, message, source, code}
    void diagnostics(const QString &path, const QVariantList &items);
    // {line, character, length, type, modifiers}
    void semanticTokens(const QString &path, const QVariantList &items);
    // Подсказка наведения: text пустой — сервер ничего не сказал.
    void hover(const QString &path, int line, int character, const QString &text);
    // Цели перехода: {path, line, character} — может быть несколько.
    void definition(const QString &path, int line, int character, const QVariantList &locations);
    // Варианты автодополнения: {label, detail, kind, kindName, sortText,
    // filterText, newText, edit, additionalEdits} — уже в порядке выдачи.
    void completion(const QString &path, int line, int character, const QVariantList &items);
    // Для статусбара: «clangd: 3 ошибки» и т.п. Решает вызывающий.
    void statusChanged(const QString &text);

private:
    struct ServerSpec
    {
        QStringList programs;   // кандидаты в PATH, первый найденный побеждает
        QStringList arguments;
        QString languageId;
        // Всё ниже — из lsp.ini: пустые значения означают «как в реестре».
        bool enabled = true;
        QString initializationOptions; // текст JSON для initialize
        QString root;                  // пусто — корень проекта
    };

    ServerSpec specForLanguage(const QString &language) const;
    // Что именно меняет запуск сервера: по этой строке setSettings решает,
    // кого перезапускать.
    QString signatureFor(const QString &language) const;
    void restartLanguage(const QString &language);
    // Правки, ещё не ушедшие серверу, — в m_openText: перезапуск не должен
    // терять последние 120 мс набора.
    void foldPendingChanges(const QString &path);
    // Переопределение из окружения: CHUI_LSP_<ЯЗЫК> = «программа аргументы».
    static QStringList programOverride(const QString &language);

    LspClient *ensureSession(const QString &language);
    void flushPendingDocuments(LspClient *client, const QString &language);
    void scheduleUpdate(const QString &path);
    // Клиент, который уже открыл этот документ: по нему и спрашиваем.
    LspClient *sessionForPath(const QString &path);

    QString m_root;
    LspSettings m_settings;
    QHash<QString, LspClient *> m_sessions;      // languageId → клиент
    QSet<QString> m_failed;                      // язык, сервер которого не поднялся
    QHash<QString, QString> m_openText;          // путь → текст, который знает сервер
    QHash<QString, QString> m_openLanguage;      // путь → язык
    QHash<QString, QTimer *> m_updateTimers;     // путь → пауза перед didChange
    // Правки, накопившиеся за паузу: уйдут одним didChange в том же порядке.
    QHash<QString, QVector<LspClient::TextChange>> m_pendingChanges;
    // Полная замена, ждущая паузы: путь → текст после неё. Она отменяет
    // накопленные до неё правки, но те, что придут после, к ней применяются —
    // иначе правка потерялась бы, а сервер получил бы устаревший текст.
    QHash<QString, QString> m_fullUpdates;
};
