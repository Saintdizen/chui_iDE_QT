#pragma once

#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>

// StartScreen — данные и команды стартового окна (StartWindow.qml): недавние
// проекты, клонирование репозитория, создание папки проекта.
//
// Почему отдельный класс, а не ApplicationController: стартовое окно живёт до
// IDE — со своим движком и своим циклом событий, когда контроллер ещё не
// открыл ни дерева, ни языковых серверов, а его окна ещё нет вовсе. Здесь
// только история проектов, git и файловая система; решение «показать IDE»
// принимает main по сигналу projectChosen.
//
// Чистые правила (имя папки из адреса, проверки адреса и имени) — статические:
// их видно тесту без окна, без git и без сети.
class StartScreen : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QStringList recentProjects READ recentProjects NOTIFY recentProjectsChanged)
    // Хвост вывода git: окно показывает его моноширинной строкой, пока идёт клон.
    Q_PROPERTY(QString cloneTail READ cloneTail NOTIFY cloneTailChanged)
    Q_PROPERTY(bool cloning READ cloning NOTIFY cloningChanged)
    Q_PROPERTY(QString message READ message NOTIFY messageChanged)
    Q_PROPERTY(bool messageIsError READ messageIsError NOTIFY messageChanged)
    // Куда окно подставляет путь по умолчанию (поле «Папка»).
    Q_PROPERTY(QString defaultFolder READ defaultFolder CONSTANT)
public:
    explicit StartScreen(QObject *parent = nullptr);
    ~StartScreen() override;

    QStringList recentProjects() const { return m_recent; }
    QString cloneTail() const { return m_tail.join(QLatin1Char('\n')); }
    bool cloning() const { return m_clone != nullptr; }
    QString message() const { return m_message; }
    bool messageIsError() const { return m_messageIsError; }
    QString defaultFolder() const;

    // Открыть проект: путь проверяется здесь, история обновляется здесь же.
    Q_INVOKABLE void chooseProject(const QString &path);
    // Убрать строку из истории; саму папку не трогаем.
    Q_INVOKABLE void forgetRecent(const QString &path);
    // Клонировать url в parentDir/name (имя пусто — берётся из адреса).
    // Ход и итог — сигналами и строкой состояния: окно не блокируется.
    Q_INVOKABLE void cloneRepository(const QString &url, const QString &parentDir,
                                     const QString &name);
    Q_INVOKABLE void cancelClone();
    // Новая папка проекта: создать (пустую) и открыть.
    Q_INVOKABLE void createProject(const QString &parentDir, const QString &name);
    Q_INVOKABLE void quit();
    // Имя папки, которое окно подставит в форму клона по мере ввода адреса.
    Q_INVOKABLE QString suggestedName(const QString &url) const;

    // ── чистые правила ────────────────────────────────────────────────────
    // Имя репозитория из адреса: «…/user/repo.git» и «git@host:user/repo.git»
    // дают «repo»; хвостовые «/» и «.git» отбрасываются.
    static QString repoNameFromUrl(const QString &url);
    // Пустая строка — адрес годится; иначе текст отказа для строки состояния.
    static QString checkRepoUrl(const QString &url);
    // Пустая строка — имя годится; иначе текст отказа.
    static QString checkFolderName(const QString &name);

signals:
    void recentProjectsChanged();
    void cloneTailChanged();
    void cloningChanged();
    void messageChanged();
    // Проект выбран (открыт, создан или склонирован) — main грузит IDE.
    void projectChosen(const QString &path);
    // Стартовое окно закрыли, не выбрав проект — приложение выходит.
    void quitRequested();

private:
    void setMessage(const QString &text, bool isError);
    void appendLog(const QString &chunk);
    void finishClone(int exitCode, QProcess::ExitStatus status);
    void rememberProject(const QString &root);

    QStringList m_recent;
    QProcess *m_clone = nullptr;
    QString m_cloneTarget;
    bool m_cloneCancelled = false;
    QStringList m_tail;
    QString m_message;
    bool m_messageIsError = false;
};
