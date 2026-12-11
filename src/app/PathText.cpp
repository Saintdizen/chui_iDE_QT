#include "app/PathText.h"

#include "project/ProjectPath.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

namespace PathText {
namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("PathText", text);
}

// Абсолютный путь без «.» и «..». QDir::cleanPath по файловой системе не ходит,
// поэтому у несуществующего файла (вкладку сохранили и удалили) имя остаётся
// именем, а не пустой строкой.
QString cleaned(const QString &path)
{
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

} // namespace

Form formFromName(const QString &name)
{
    if (name == QStringLiteral("relative"))
        return Form::Relative;
    if (name == QStringLiteral("name"))
        return Form::FileName;
    return Form::Absolute;
}

QString text(const QString &path, Form form, const QString &projectRoot)
{
    if (path.isEmpty())
        return QString();

    const QString absolute = cleaned(path);

    switch (form) {
    case Form::Absolute:
        return absolute;
    case Form::FileName:
        return QFileInfo(absolute).fileName();
    case Form::Relative:
        break;
    }

    if (projectRoot.isEmpty())
        return QString();
    // Границы проекта — канонически (та же проверка, что у «показать в дереве»
    // и у инструментов агента): ссылка `link -> /etc` внутри дерева не делает
    // файл частью проекта.
    if (!ProjectPath::inside(projectRoot, absolute))
        return QString();
    // А сам путь считается лексически: вкладку могли только что переименовать
    // в дереве, и канонизация по диску вернула бы прежнее имя.
    const QString relative = QDir(cleaned(projectRoot)).relativeFilePath(absolute);
    // Файл и есть корень проекта: «.» — не путь от корня, копировать нечего.
    return relative == QStringLiteral(".") ? QString() : relative;
}

QString reason(const QString &path, Form form, const QString &projectRoot)
{
    if (path.isEmpty())
        return tr("Копировать нечего: у файла нет пути на диске");

    if (form == Form::Absolute || form == Form::FileName)
        return QString();

    if (projectRoot.isEmpty())
        return tr("Проект не открыт — относительного пути нет");
    if (!ProjectPath::inside(projectRoot, cleaned(path)))
        return tr("Файл вне корня проекта — относительного пути нет");
    return tr("Это сам корень проекта — относительного пути у него нет");
}

} // namespace PathText
