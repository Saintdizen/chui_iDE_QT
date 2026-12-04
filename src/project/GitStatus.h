#pragma once

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>

class QFileSystemWatcher;

// Git-статус рабочего дерева для проводника: какие файлы изменены, добавлены,
// удалены, переименованы, не отслеживаются или в конфликте. Отдельный юнит,
// потому что разбор `git status --porcelain=v1 -z` — чистая функция, и её можно
// проверять тестами без репозитория и без процесса.
// Значения карты — однобуквенный код для делегата дерева:
//   M — изменён, A — добавлен, D — удалён, R — переименован, U — конфликт,
//   ? — не отслеживается, ! — игнорируется (git о нём молчит),
//   * — каталог, внутри которого есть изменения (сам он git-у не виден).
// Пустая карта — не репозиторий, git не найден или всё чисто: «нет данных» и
// «чисто» в интерфейсе выглядят одинаково (подсвечивать нечего).
namespace GitStatus {

// Разбор вывода `git status --porcelain=v1 -z`. root — корень проекта:
// относительные пути из вывода превращаются в абсолютные, чтобы делегат
// сверял их с путём строки дерева без склейки в QML.
QHash<QString, QString> parse(const QByteArray &porcelainZ, const QString &root);

// `git status` в корне проекта. Синхронный вызов: он рассчитан на рабочий
// поток (FileTreeModel запускает его через QtConcurrent), в UI-потоке его
// звать нельзя — на большом дереве git думает секунды.
QHash<QString, QString> read(const QString &root);

// Строка для шапки проводника: «изменено 3 · новых 1 · не отслеживается 2».
// Пустая — подсвечивать нечего. Каталоги (*) в счёт не идут: они лишь
// повторяют изменения своих файлов.
QString summary(const QHash<QString, QString> &statuses);

// Каталог `.git` проекта: у обычного репозитория — <root>/.git, у worktree и
// подмодуля `.git` — файл со строкой «gitdir: <путь>» (путь часто
// относительный). Пусто — не репозиторий.
QString gitDir(const QString &root);

// Наблюдение за внутренностями репозитория вместо опроса по таймеру:
// `git add`, `git checkout`, `git commit` из терминала не проходят через
// модель, и до этого о них узнавали только при следующей правке из дерева.
//
// Следим минимальным набором: каталог .git (там появляется и переименовывается
// index), HEAD, packed-refs и refs/heads|tags|remotes — правка ссылки на ветку
// при коммите происходит внутри refs, а не в самом .git. Пока репозитория нет,
// наблюдаем за корнем проекта: иначе `git init` в открытой папке остался бы
// незамеченным.
//
// Сигнал changed() приходит и на одиночную правку, и на пачку событий checkout:
// гасить дребезг — дело вызывающего (FileTreeModel перезапускает свой таймер).
class Watcher : public QObject
{
    Q_OBJECT

public:
    explicit Watcher(QObject *parent = nullptr);

    QString root() const { return m_root; }
    // Пустой путь — снять наблюдение. Повторный вызов с тем же корнем не
    // пустой ход: состав наблюдений сверяется с диском, поэтому `git init` и
    // удаление .git подхватываются.
    void setRoot(const QString &root);
    // Что сейчас под наблюдением (тесты и отладка).
    QStringList watchedPaths() const;

signals:
    void changed();

private:
    void rewatch();
    void onChanged();

    QFileSystemWatcher *m_watcher = nullptr;
    QString m_root;
    // removePaths/addPaths внутри rewatch не должны выглядеть как правка
    // репозитория — иначе сигнал ушёл бы от собственных действий.
    bool m_updating = false;
};

} // namespace GitStatus
