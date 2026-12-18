#include "app/UiProbe.h"

#include <QList>
#include <QMetaProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRectF>
#include <QSet>
#include <QSizeF>
#include <QVariant>
#include <QtGlobal>

namespace {

// Допуск в полтора пикселя: округление раскладки (целые пиксели против дробных
// долей шрифта) не должно выглядеть дефектом.
bool insideWithSlack(const QRectF &inner, const QRectF &outer)
{
    constexpr qreal slack = 1.5;
    return inner.left() >= outer.left() - slack && inner.top() >= outer.top() - slack
        && inner.right() <= outer.right() + slack && inner.bottom() <= outer.bottom() + slack;
}

bool isAncestorOf(const QQuickItem *candidate, const QQuickItem *item)
{
    for (const QQuickItem *parent = item; parent; parent = parent->parentItem()) {
        if (parent == candidate)
            return true;
    }
    return false;
}

QString clipped(const QString &text, int limit = 40)
{
    const QString line = text.simplified();
    return line.size() > limit ? line.left(limit - 1) + QChar(0x2026) : line;
}

QString itemName(const QQuickItem *item)
{
    return item->objectName().isEmpty() ? QString::fromLatin1(item->metaObject()->className())
                                        : item->objectName();
}

// Обход по дереву элементов, а не QObject::findChildren: делегаты ListView
// живут в дереве элементов, но их QObject-родитель — не окно, поэтому
// findChildren с вершины окна их не видит.
void collectItems(QQuickItem *root, const QSet<QString> &wanted, bool all,
                  QList<QQuickItem *> *found, QSet<QString> *foundNames)
{
    for (QQuickItem *child : root->childItems()) {
        const QString name = child->objectName();
        if (!name.isEmpty() && (all || wanted.contains(name))) {
            found->append(child);
            foundNames->insert(name);
        }
        collectItems(child, wanted, all, found, foundNames);
    }
}

// Окно-попап (AppDialog) — это QQuickPopup: objectName стоит на QObject вне
// дерева элементов, поэтому его видимая часть — contentItem. Его и берём.
QQuickItem *popupContent(QQuickWindow *window, const QString &name)
{
    for (QObject *object : window->findChildren<QObject *>(name)) {
        if (auto *item = qobject_cast<QQuickItem *>(object))
            return item;
        const QVariant content = object->property("contentItem");
        if (auto *item = content.value<QQuickItem *>())
            return item;
    }
    return nullptr;
}

// Ближайший именованный контейнер: у ScrollView/TextArea и делегатов есть
// внутренние Item без имени, и элемент честно лежит в них. Проверять «вылез»
// надо по панели/окну, а не по служебной рамке.
const QQuickItem *namedFrame(const QQuickItem *item, const QQuickItem *sceneRoot)
{
    for (const QQuickItem *frame = item->parentItem(); frame; frame = frame->parentItem()) {
        if (!frame->objectName().isEmpty())
            return frame;
    }
    return sceneRoot;
}

// Элемент лежит в прокручиваемом содержимом (дифф с NoWrap листается по
// горизонтали, строка списка — по вертикали). Там переполнение намеренное,
// и дефектом его считать нельзя; раздувание самого списка ловится отдельно —
// по contentWidth у ListView.
bool scrollsInside(const QQuickItem *item, const QQuickItem *frame)
{
    // Сам frame тоже проверяется: у делегата ближайший именованный предок — это
    // ListView, а прокручиваемость живёт именно в нём.
    for (const QQuickItem *parent = item->parentItem(); parent; parent = parent->parentItem()) {
        if (parent->property("contentWidth").isValid())
            return true;
        if (parent == frame)
            break;
    }
    return false;
}

} // namespace

bool UiProbe::textElided(const QQuickItem *item)
{
    if (!item)
        return false;
    const QMetaObject *meta = item->metaObject();
    const int index = meta->indexOfProperty("elide");
    if (index < 0)
        return false;
    const QMetaProperty property = meta->property(index);
    const int value = property.read(item).toInt();
    // ElideNone ищется по имени: в Qt 6.12 порядок значений перечисления
    // поменялся (ElideNone стал 3), а сравнение с нулём ловило бы обратное.
    const int none = property.isEnumType() ? property.enumerator().keyToValue("ElideNone") : -1;
    return value != (none >= 0 ? none : 0);
}

QRectF UiProbe::sceneRect(const QQuickItem *item)
{
    if (!item)
        return QRectF();
    return item->mapRectToScene(QRectF(QPointF(0, 0), QSizeF(item->width(), item->height())));
}

QQuickItem *UiProbe::itemByName(QQuickWindow *window, const QString &name)
{
    if (!window || name.isEmpty() || !window->contentItem())
        return nullptr;
    QList<QQuickItem *> found;
    QSet<QString> foundNames;
    collectItems(window->contentItem(), QSet<QString>{name}, false, &found, &foundNames);
    if (!found.isEmpty())
        return found.constFirst();
    return popupContent(window, name);
}

int UiProbe::inspect(QQuickWindow *window, const QStringList &names, const char *tag)
{
    const QString mark = QString::fromLatin1(tag && *tag ? tag : "UI");
    if (!window) {
        qWarning("%s дефект: окна нет", qUtf8Printable(mark));
        return 1;
    }
    QQuickItem *sceneRoot = window->contentItem();
    if (!sceneRoot) {
        qWarning("%s дефект: у окна нет contentItem", qUtf8Printable(mark));
        return 1;
    }
    const QRectF windowRect(QPointF(0, 0), QSizeF(sceneRoot->width(), sceneRoot->height()));

    // Делегаты списков рождаются на кадре раскладки. В offscreen без дисплея
    // кадра может не быть вовсе — просим списки разложиться явно.
    for (QQuickItem *item : window->findChildren<QQuickItem *>()) {
        if (item->metaObject()->indexOfMethod("forceLayout()") >= 0)
            QMetaObject::invokeMethod(item, "forceLayout");
    }

    const bool all = names.isEmpty();
    const QSet<QString> wanted(names.begin(), names.end());
    QList<QQuickItem *> found;
    QSet<QString> foundNames;
    collectItems(sceneRoot, wanted, all, &found, &foundNames);
    if (!all) {
        for (const QString &name : names) {
            if (foundNames.contains(name))
                continue;
            if (QQuickItem *content = popupContent(window, name)) {
                found.append(content);
                foundNames.insert(name);
            }
        }
    }

    int defects = 0;
    auto report = [&defects, &mark](const QQuickItem *item, const QString &what) {
        ++defects;
        const QString parent =
            item->parentItem() ? itemName(item->parentItem()) : QStringLiteral("-");
        qWarning("%s дефект: %s — %s (родитель %s)", qUtf8Printable(mark),
                 qUtf8Printable(itemName(item)), qUtf8Printable(what), qUtf8Printable(parent));
    };

    if (!all) {
        for (const QString &name : names) {
            if (foundNames.contains(name))
                continue;
            ++defects;
            qWarning("%s дефект: %s не найден в сцене", qUtf8Printable(mark),
                     qUtf8Printable(name));
        }
    }

    for (QQuickItem *item : found) {
        const QRectF rect = UiProbe::sceneRect(item);
        const bool visible = item->isVisible();
        const bool empty = item->width() < 1.0 || item->height() < 1.0;
        const QVariant text = item->property("text");
        const int wrap =
            item->property("wrapMode").isValid() ? item->property("wrapMode").toInt() : 0;
        // Текст не влезает в отведённую ширину. Обрезка (elide) и перенос —
        // намеренное поведение, это не дефект вёрстки.
        const bool overflowText = text.isValid() && item->implicitWidth() > item->width() + 1.0;
        const bool elided = overflowText && UiProbe::textElided(item);
        const QVariant count = item->property("count");
        const QVariant contentWidth = item->property("contentWidth");
        // Поле ввода длинный текст прокручивает по горизонтали само (курсор,
        // выделение) — так задумано. Иначе любая длинная ссылка или JSON
        // в initializationOptions считались бы дефектом вёрстки.
        const bool inputField = item->inherits("QQuickTextInput") ||
                                item->inherits("QQuickTextField") ||
                                item->inherits("QQuickTextArea");

        qInfo("%s %-22s %gx%g @%g,%g видим=%d%s текст=%s", qUtf8Printable(mark),
              qUtf8Printable(itemName(item)), item->width(), item->height(), rect.x(), rect.y(),
              int(visible),
              count.isValid() ? qUtf8Printable(QStringLiteral(" строк=%1").arg(count.toInt())) : "",
              qUtf8Printable(text.isValid() ? clipped(text.toString()) : QStringLiteral("-")));

        // Скрытое по замыслу (свёрнутые подписи действий, меши пилюль,
        // репитеры до наполнения, строка-распорка нулевой высоты) вёрсткой
        // не проверяется: у невидимого элемента и размеры, и «вылез» ничего
        // не значат. Дефект — только у того, что видно.
        if (!visible)
            continue;

        // Делегаты за пределами вьюпорта Qt скрывает сам — это не вёрстка:
        // они лежат в кэше ленты.
        const bool inScroll = scrollsInside(item, sceneRoot);
        if (empty && !inScroll)
            report(item,
                   QStringLiteral("нулевой размер %1x%2").arg(item->width()).arg(item->height()));
        // Внутри прокрутки элемент вправе быть выше/ниже окна — это скролл,
        // а не вылезшая вёрстка; горизонталь ловится по contentWidth.
        if (!inScroll && !insideWithSlack(rect, windowRect))
            report(item, QStringLiteral("вылез за окно: rect %1,%2 %3x%4 при окне %5x%6")
                             .arg(rect.x())
                             .arg(rect.y())
                             .arg(rect.width())
                             .arg(rect.height())
                             .arg(windowRect.width())
                             .arg(windowRect.height()));
        if (const QQuickItem *frame = namedFrame(item, sceneRoot); frame && !inScroll) {
            if (!insideWithSlack(rect, UiProbe::sceneRect(frame)))
                report(item, QStringLiteral("вылез за %1: rect %2,%3 %4x%5 при %6x%7")
                                 .arg(itemName(frame))
                                 .arg(rect.x())
                                 .arg(rect.y())
                                 .arg(rect.width())
                                 .arg(rect.height())
                                 .arg(frame->width())
                                 .arg(frame->height()));
        }
        if (overflowText && !elided && wrap == 0 && !inputField)
            report(item,
                   QStringLiteral("текст не влезает: нужно %1 px при %2 px, без elide и переноса")
                       .arg(item->implicitWidth())
                       .arg(item->width()));
        // Список/лента: контент шире вьюпорта — значит строка раздулась и её
        // придётся листать по горизонтали (для колонки файлов это дефект).
        if (contentWidth.isValid() && contentWidth.toReal() > item->width() + 1.0 && !inputField)
            report(item, QStringLiteral("контент шире вьюпорта: %1 при %2")
                             .arg(contentWidth.toReal())
                             .arg(item->width()));

        // Сколько строк реально создано в списке: count модели и дети
        // contentItem расходятся, пока делегаты не родились. Печатается, чтобы
        // «список пуст» отличать от «строки не совпали с ожиданием».
        if (contentWidth.isValid()) {
            const QVariant content = item->property("contentItem");
            if (QQuickItem *contentItem = content.value<QQuickItem *>())
                qInfo("%s   %s: строк на экране %d", qUtf8Printable(mark),
                      qUtf8Printable(itemName(item)), int(contentItem->childItems().size()));
        }

        // Обрезка текста — не дефект, но она и есть ответ на вопрос «длинный
        // путь не раздувает строку»: печатаем отдельно, чтобы это было видно.
        if (elided)
            qInfo("%s   %s: обрезано намеренно (%d px текста в %d px)", qUtf8Printable(mark),
                  qUtf8Printable(itemName(item)), int(item->implicitWidth()),
                  int(item->width()));
    }

    // Наложения: два видимых элемента из проверяемого набора не должны
    // перекрываться, если один не предок другого (кнопки в строке, чипы в ряду).
    for (int i = 0; i < found.size(); ++i) {
        for (int j = i + 1; j < found.size(); ++j) {
            QQuickItem *a = found.at(i);
            QQuickItem *b = found.at(j);
            if (!a->isVisible() || !b->isVisible())
                continue;
            if (a->width() < 1.0 || b->width() < 1.0)
                continue;
            if (isAncestorOf(a, b) || isAncestorOf(b, a))
                continue;
            const QRectF overlap = UiProbe::sceneRect(a).intersected(UiProbe::sceneRect(b));
            if (overlap.width() > 1.0 && overlap.height() > 1.0) {
                ++defects;
                qWarning("%s дефект: %s наехал на %s (%gx%g)", qUtf8Printable(mark),
                         qUtf8Printable(itemName(a)), qUtf8Printable(itemName(b)), overlap.width(),
                         overlap.height());
            }
        }
    }

    qInfo("%s итог: элементов %d, дефектов %d", qUtf8Printable(mark), int(found.size()), defects);
    return defects;
}
