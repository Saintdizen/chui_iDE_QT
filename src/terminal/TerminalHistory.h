#pragma once

#include <QtCore/QHash>
#include <QtCore/QString>
#include <QtCore/QStringList>

// TerminalHistory — история команд терминала, разложенная по проектам.
//
// У каждой оболочки есть своя история, но она живёт в процессе: закрыл
// вкладку — потерял. Панель запоминает набранное сама и хранит список в
// `terminal.ini` рядом с `ai.ini`/`lsp.ini` (CHUI_TERMINAL_INI подменяет путь,
// так изолируются тесты). Ключ записи — рабочий каталог сессии: команды
// `cmake --build` одного проекта не должны всплывать в другом.
class TerminalHistory
{
public:
    // Потолок на проект: история нужна для подсказки, а не как архив.
    static constexpr int kMaxCommands = 200;

    static QString filePath();
    // Ключ в ini для рабочего каталога: hex абсолютного пути. Не процентная
    // кодировка и не сам путь — QSettings раскодирует «%2F» и заведёт вложенные
    // группы по «/»; подробности — в начале TerminalHistory.cpp.
    static QString scopeKey(const QString &workingDirectory);

    // Старые команды сначала — так список и хранится.
    QStringList commands(const QString &scope) const;
    // Новые сначала: в этом порядке история показывается в панели.
    QStringList recent(const QString &scope) const;

    // true, если история изменилась (дубликат переезжает в конец, как в shell).
    bool add(const QString &scope, const QString &command);
    bool remove(const QString &scope, const QString &command);
    void clear(const QString &scope);

    bool load(QString *error = nullptr);
    bool save(QString *error = nullptr) const;

private:
    // Проект → команды (старые сначала).
    QHash<QString, QStringList> m_commands;
};
