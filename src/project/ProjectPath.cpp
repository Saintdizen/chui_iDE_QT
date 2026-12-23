#include "project/ProjectPath.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>

namespace ProjectPath {

const QStringList &noisyNames()
{
    // Один список на весь проект: палитра, поиск, дерево, агент и выбор
    // стартового файла для языкового сервера. Копии расходились — обход
    // агента не видел .venv, а LSP брал файл из target/.
    static const QStringList names{
        QStringLiteral(".git"),         QStringLiteral("build"),  QStringLiteral(".cache"),
        QStringLiteral("node_modules"), QStringLiteral(".venv"),  QStringLiteral("__pycache__"),
        QStringLiteral(".mypy_cache"),  QStringLiteral("target"), QStringLiteral("dist")};
    return names;
}

bool isNoisyName(const QString &name)
{
    return noisyNames().contains(name);
}

bool isNoisy(const QString &path)
{
    if (path.isEmpty())
        return false;
    // Сравниваем компоненты, а не подстроку: «src/build» шумный, а
    // «builder.cpp» — нет.
    const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        if (isNoisyName(part))
            return true;
    }
    return false;
}

QString absolute(const QString &root, const QString &path)
{
    if (path.trimmed().isEmpty())
        return {};
    const QFileInfo info(path);
    // Абсолютный путь берётся как есть: файл может быть вне проекта (свой
    // заголовок из /usr/include, файл из ссылки в выводе сборки).
    if (info.isAbsolute())
        return QDir::cleanPath(info.absoluteFilePath());
    // Относительный — от корня проекта: «src/main.cpp» в выводе сборки значит
    // файл проекта, а не файл рядом с программой. Без корня — как раньше, от
    // рабочего каталога процесса (в смоуках и тестах это он и есть).
    if (root.isEmpty())
        return QDir::cleanPath(info.absoluteFilePath());
    return QDir::cleanPath(QDir(root).absoluteFilePath(path));
}

QString relative(const QString &root, const QString &path)
{
    if (root.isEmpty())
        return path;
    const QString rel = QDir(root).relativeFilePath(path);
    // Файл вне корня: «..» в начале — это не короткий путь, а признак того,
    // что файл чужой, и показывать его надо полным.
    if (rel.isEmpty() || rel.startsWith(QLatin1String("..")))
        return path;
    return rel;
}

QString canonical(const QString &absolute)
{
    const QString resolved = QFileInfo(absolute).canonicalFilePath();
    if (!resolved.isEmpty())
        return resolved;
    // Несуществующий хвост пути: разворачиваем ближайшего существующего предка.
    // Пустой путь и корень файловой системы («/») остаются как есть — иначе
    // рекурсия ушла бы в бесконечность на пустом lastIndexOf.
    const int slash = absolute.lastIndexOf(QLatin1Char('/'));
    if (slash <= 0)
        return absolute;
    return canonical(absolute.left(slash)) + absolute.mid(slash);
}

bool insideCanonical(const QString &canonicalRoot, const QString &canonicalPath)
{
    if (canonicalRoot.isEmpty() || canonicalPath.isEmpty())
        return false;
    if (canonicalPath == canonicalRoot)
        return true;
    // Корень «/» уже кончается слэшем: склейка дала бы «//», и ни один файл
    // на машине не оказался бы внутри проекта.
    const QString prefix =
        canonicalRoot.endsWith(QLatin1Char('/')) ? canonicalRoot : canonicalRoot + QLatin1Char('/');
    return canonicalPath.startsWith(prefix);
}

namespace {

// Корень проекта канонизируется на каждый вызов, а это stat/readlink по всем
// компонентам пути; при обходе файлов inside() спрашивается тысячи раз с тем
// же корнем. Кэш на поток: обход идёт и в фоновом потоке.
QString canonicalRoot(const QString &root)
{
    thread_local QHash<QString, QString> cache;
    const auto it = cache.constFind(root);
    if (it != cache.constEnd())
        return it.value();
    const QString resolved = canonical(QDir(root).absolutePath());
    if (cache.size() >= 64)
        cache.clear();
    cache.insert(root, resolved);
    return resolved;
}

} // namespace

bool inside(const QString &root, const QString &path)
{
    if (root.isEmpty() || path.isEmpty())
        return false;
    const QString base = canonicalRoot(root);
    if (base.isEmpty())
        return false;
    return insideCanonical(base, canonical(path));
}

} // namespace ProjectPath
