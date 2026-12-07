#include "project/ProjectPath.h"

#include <QDir>
#include <QFileInfo>

namespace ProjectPath {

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
    const QString prefix = canonicalRoot.endsWith(QLatin1Char('/'))
                               ? canonicalRoot
                               : canonicalRoot + QLatin1Char('/');
    return canonicalPath.startsWith(prefix);
}

bool inside(const QString &root, const QString &path)
{
    if (root.isEmpty() || path.isEmpty())
        return false;
    const QString base = canonical(QDir(root).absolutePath());
    if (base.isEmpty())
        return false;
    return insideCanonical(base, canonical(path));
}

} // namespace ProjectPath
