#pragma once

#include <QHash>
#include <QString>
#include <QStringList>
#include <QtGlobal>

// TreeState — что было раскрыто, выбрано и прокручено в проводнике: дерево
// должно открываться таким, каким его оставили, а не свёрнутым в корень.
//
// Почему отдельный юнит рядом с SessionSnapshot, а не пара свойств в панели:
//   * состояние живёт не в одном файле, а в одном на все проекты — ключ это
//     корень проекта, и открытие второго проекта не должно стирать первый;
//   * файл читается и пишется из QML (панель), а проверяется тестом без окна —
//     формат, потолки и раскладка по проектам видны снаружи;
//   * хранение — JSON (tree.json рядом с session.json, ai.ini и lsp.ini):
//     его видно глазами, когда разбираешься, почему дерево открылось не так.
struct TreeRestoreState
{
    // Абсолютные пути раскрытых папок, от коротких к длинным: раскрывать надо
    // в этом порядке — иначе родитель ещё закрыт, и строки ребёнка в дереве
    // нет вовсе (QFileSystemModel грузит каталоги лениво).
    QStringList expanded;
    // Выбранная строка; пусто — ничего не было выбрано.
    QString selected;
    // Первая видимая строка: прокрутка восстанавливается по номеру строки, а не
    // по пикселям — высота строки одна на всё дерево.
    int scrollRow = 0;
    // Когда проект трогали в последний раз (мс с эпохи). По этому полю
    // вытесняются давние проекты, когда их набралось больше потолка; 0 — метку
    // ставит save().
    qint64 used = 0;

    bool isEmpty() const
    {
        return expanded.isEmpty() && selected.isEmpty() && scrollRow <= 0;
    }
};

class TreeState
{
public:
    // Версия формата: чужой файл не разбирается — лучше открыть дерево
    // свёрнутым, чем раскрыть чужие пути.
    static constexpr int kVersion = 1;
    // Потолки: файл помнит несколько проектов, но не растёт бесконечно, а
    // раскрытых папок в одном проекте не может быть больше, чем строк в дереве.
    static constexpr int kMaxProjects = 20;
    static constexpr int kMaxExpanded = 500;

    // tree.json рядом с session.json; CHUI_TREE_JSON подменяет путь — тесты и
    // смоук не трогают боевой файл.
    static QString filePath();

    // Раскладка по проектам: ключ — абсолютный путь корня.
    static QString toJson(const QHash<QString, TreeRestoreState> &projects);
    static bool fromJson(const QString &json, QHash<QString, TreeRestoreState> *projects,
                         QString *error = nullptr);
    // Атомарная запись готового текста (QSaveFile): половина файла хуже, чем
    // его отсутствие, — читать её будет панель при каждом открытии проекта.
    static bool write(const QString &json, QString *error = nullptr);
    // Сохранить состояние одного проекта, не потеряв остальные: файл читается,
    // запись этого корня заменяется, метка времени обновляется.
    static bool save(const QString &root, const TreeRestoreState &state, QString *error = nullptr);
    // false — состояния для этого корня нет (это не ошибка: дерево просто
    // откроется как раньше); error заполняется, только когда файл испорчен.
    static bool load(const QString &root, TreeRestoreState *state, QString *error = nullptr);
};
