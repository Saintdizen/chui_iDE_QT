#pragma once

#include <QHash>
#include <QRegularExpression>
#include <QSharedPointer>
#include <QString>
#include <QStringList>
#include <QVector>

// IgnoreRules — правила .gitignore проекта: один снимок на обход, поэтому
// дерево проводника, индекс поиска, поиск по проекту и обзор агента скрывают
// одно и то же. Жёсткий список ProjectPath::noisyNames() остаётся запасным:
// он работает и там, где .gitignore нет вовсе.
//
// Снимок собирается один раз (load) и дальше только читается — поэтому его
// можно отдать в рабочий поток: ни диска, ни блокировок на запрос.
//
// Что поддержано из gitignore: пустые строки и комментарии, экранирование
// ведущих «#» и «!», отрицание «!», завершающий слэш (только каталоги),
// маски «*», «?», «**» и классы «[…]», шаблон без слэша — по имени на любом
// уровне, со слэшем — от каталога своего .gitignore.
//
// Чего нет: .git/info/exclude и глобальный core.excludesFile — они лежат вне
// проекта, а дерево, индекс и поиск спрашивают только про проект.
class IgnoreRules
{
public:
    // Собрать правила всего дерева: корневой .gitignore и вложенные. В
    // игнорируемый каталог обход не заходит — как в git: правила из него уже
    // ничего не вернут.
    static QSharedPointer<const IgnoreRules> load(const QString &root);

    // Правил нет: спрашивать нечего, обход работает как раньше.
    bool isEmpty() const { return m_dirs.isEmpty(); }
    int patternCount() const { return m_patterns; }
    // Сколько каталогов обошли при сборке (для лога и тестов).
    int visitedDirs() const { return m_visited; }

    // Скрыт ли путь (абсолютный) — файл или каталог.
    bool ignores(const QString &absolutePath, bool isDir) const;

    // Скрыто ли имя — быстрая проверка для проводника: он знает только имя
    // строки и в фоновом потоке не может прочитать полный путь. Слэш в
    // шаблоне («src/build») сюда не входит — такие правила действуют там, где
    // путь известен, то есть в индексе и поиске.
    bool ignoresName(const QString &name) const;

    // Одна маска против пути — та же грамматика, что у gitignore: «*» не
    // пересекает слэш, «**» пересекает, шаблон без слэша судится по имени на
    // любом уровне. Ею живут «файлы» и «кроме» в области поиска по проекту.
    static bool globMatches(const QString &glob, const QString &path);

private:
    struct Pattern
    {
        QRegularExpression regex;
        bool negated = false;
        bool dirOnly = false;
    };

    // Одна строка .gitignore → шаблон. false — строка пустая, комментарий или
    // битая: правило из неё не выйдет. anchored — шаблон со слэшем (привязан к
    // каталогу файла), такой в проверку по имени не идёт.
    static bool parseLine(const QString &line, Pattern *pattern, bool *anchored);

    QHash<QString, QVector<Pattern>> m_dirs; // каталог → его правила
    QString m_root;
    int m_patterns = 0;
    int m_visited = 0;
    // Для ignoresName: имена и маски без слэша, отрицания — отдельно.
    QVector<QRegularExpression> m_namePatterns;
    QVector<QRegularExpression> m_nameExceptions;
};
