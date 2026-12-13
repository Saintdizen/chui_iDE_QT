#pragma once

#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QVector>
#include <QtQml/QQmlEngine>

#include "TerminalHistory.h"

class TerminalSession;

// TerminalTabs — сессии одной панели терминала: вкладки и история команд.
//
// Вкладка — это TerminalSession (своя оболочка на своём PTY) плюс заголовок.
// Экран в панели один: переключение вкладки меняет сессию у TerminalItem,
// поэтому закрытая вкладка не держит ни процесса, ни сетки экрана.
//
// История общая для панели, но разложена по рабочим каталогам (проектам) —
// см. TerminalHistory. Введённое приходит из TerminalSession::commandSubmitted.
class TerminalTabs : public QObject
{
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int currentIndex READ currentIndex WRITE setCurrentIndex NOTIFY currentIndexChanged)
    Q_PROPERTY(TerminalSession *current READ current NOTIFY currentChanged)
    // Заголовки для полосы вкладок: пустой title оболочки заменяется номером.
    Q_PROPERTY(QStringList titles READ titles NOTIFY titlesChanged)
    // Каталог новых сессий — корень проекта (приходит из QML).
    Q_PROPERTY(QString workingDirectory READ workingDirectory WRITE setWorkingDirectory
                   NOTIFY workingDirectoryChanged)
    // История команд текущего проекта: новые сначала.
    Q_PROPERTY(QStringList history READ history NOTIFY historyChanged)

public:
    explicit TerminalTabs(QObject *parent = nullptr);

    int count() const { return int(m_sessions.size()); }
    int currentIndex() const { return m_currentIndex; }
    void setCurrentIndex(int index);
    TerminalSession *current() const;
    QStringList titles() const;

    QString workingDirectory() const { return m_workingDirectory; }
    void setWorkingDirectory(const QString &path);

    QStringList history() const { return m_history.recent(m_workingDirectory); }

    Q_INVOKABLE TerminalSession *sessionAt(int index) const;
    Q_INVOKABLE QString titleAt(int index) const;

    // Новая вкладка становится текущей; запускает её панель (QML) — так
    // скрытая панель не плодит оболочки.
    Q_INVOKABLE int addTab();
    // То же, но оболочка стартует в заданном каталоге («Открыть терминал
    // в папке» из проводника). Каталог панели при этом не меняется: новые
    // вкладки по-прежнему начинают в корне проекта, как в чужих IDE.
    Q_INVOKABLE int addTabIn(const QString &directory);
    Q_INVOKABLE void closeTab(int index);
    // Забыть (remove) или очистить (clear) историю текущего проекта.
    Q_INVOKABLE void rememberCommand(const QString &command);
    Q_INVOKABLE void forgetCommand(const QString &command);
    Q_INVOKABLE void clearHistory();

    // C++-доступ для тестов: тот же объект, что читает QML.
    const TerminalHistory &storedHistory() const { return m_history; }

signals:
    void countChanged();
    void currentIndexChanged();
    void currentChanged();
    void titlesChanged();
    void workingDirectoryChanged();
    void historyChanged();

private:
    // directory — каталог оболочки: пустой — каталог панели.
    TerminalSession *createSession(const QString &directory = QString());
    int appendSession(TerminalSession *session);
    // Команда в историю конкретного каталога (сессия знает свой, панель —
    // текущий для новых вкладок).
    void appendCommand(const QString &scope, const QString &command);
    void saveHistory();

    QVector<TerminalSession *> m_sessions;
    int m_currentIndex = -1;
    QString m_workingDirectory;
    TerminalHistory m_history;
};
