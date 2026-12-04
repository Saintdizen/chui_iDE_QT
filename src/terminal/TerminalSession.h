#pragma once

#include <QQmlEngine>
#include <QtCore/QObject>
#include <QtCore/QString>

#include "CommandLineTracker.h"
#include "VtScreen.h"

class TerminalProcess;

// TerminalSession — одна оболочка в псевдотерминале плюс её экран.
//
// Связывает три слоя, которые проверяются и живут по отдельности:
// VtScreen (парсер, чистый C++), TerminalProcess (PTY/ConPTY) и QML-виджет
// TerminalItem, который читает экран и присылает ввод. Здесь только проводка:
// байты процесса → парсер → сигнал перерисовки, ответы парсера → процесс.
class TerminalSession : public QObject
{
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(QString title READ title NOTIFY titleChanged)
    Q_PROPERTY(QString workingDirectory READ workingDirectory WRITE setWorkingDirectory
                   NOTIFY workingDirectoryChanged)
    Q_PROPERTY(QString shell READ shell WRITE setShell NOTIFY shellChanged)
    Q_PROPERTY(int columns READ columns NOTIFY sizeChanged)
    Q_PROPERTY(int rows READ rows NOTIFY sizeChanged)
    Q_PROPERTY(int exitCode READ exitCode NOTIFY exitCodeChanged)
    // Текст для шапки панели: запуск, ошибка или код выхода.
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusTextChanged)
    Q_PROPERTY(bool supported READ supported CONSTANT)

public:
    explicit TerminalSession(QObject *parent = nullptr);
    ~TerminalSession() override;

    bool running() const { return m_running; }
    QString title() const { return m_screen.title(); }
    QString workingDirectory() const { return m_workingDirectory; }
    void setWorkingDirectory(const QString &path);
    QString shell() const { return m_shell; }
    void setShell(const QString &shell);
    int columns() const { return m_screen.columns(); }
    int rows() const { return m_screen.rows(); }
    int exitCode() const { return m_exitCode; }
    QString statusText() const { return m_statusText; }
    bool supported() const;

    // C++-доступ для рендера: QML видит только свойства выше.
    VtScreen *screen() { return &m_screen; }

    Q_INVOKABLE void start();
    Q_INVOKABLE void restart();
    Q_INVOKABLE void stop();
    // Ввод пользователя: печатать текст как есть (включая ESC-последовательности).
    Q_INVOKABLE void sendText(const QString &text);
    Q_INVOKABLE void write(const QByteArray &data);
    Q_INVOKABLE void resize(int columns, int rows);
    Q_INVOKABLE void clear();
    Q_INVOKABLE void scrollBy(int lines);
    Q_INVOKABLE void scrollToBottom();

signals:
    void runningChanged();
    void titleChanged();
    void workingDirectoryChanged();
    void shellChanged();
    void sizeChanged();
    void exitCodeChanged();
    void statusTextChanged();
    void screenChanged();
    void bell();
    // Набранная и отправленная Enter команда: панель кладёт её в историю.
    // Источник — write(), поэтому вставка из буфера тоже попадает сюда.
    void commandSubmitted(const QString &command);

private:
    void applyOutput(const QByteArray &data);
    void onFinished(int code);
    void setStatus(const QString &text);
    void setRunning(bool running);

    VtScreen m_screen;
    // Накопитель строки ввода: оболочка по своей истории не спросится.
    CommandLineTracker m_tracker;
    // Был ли прошлый вывод на альтернативном экране: переход его сбрасывает.
    bool m_lastAlternateScreen = false;
    TerminalProcess *m_process = nullptr;
    QString m_workingDirectory;
    QString m_shell;
    QString m_statusText;
    QString m_lastTitle;
    int m_exitCode = -1;
    bool m_running = false;
    // Перезапуск ждёт завершения старого процесса: новый fork при живом старом
    // оставил бы на экране два приглашения сразу.
    bool m_restartPending = false;
};
