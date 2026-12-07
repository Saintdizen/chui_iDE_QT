#include "app/SystemIcons.h"

#include <QHash>
#include <QIcon>
#include <QPainter>
#include <QPixmap>
#include <QQuickImageProvider>

namespace {

// Идентификатор запроса к провайдеру: "16/ffd4d4d4/breeze/window-close/dialog-close".
// Имена — отдельные сегменты пути: любой другой разделитель QUrl кодирует
// в %XX, и провайдер получает уже испорченное имя значка.
// Тема в ключе нужна, чтобы при её смене Image не показывал старую картинку
// из внутреннего кэша QML (ссылка стала другой — загрузка пошла заново).
QString iconId(const QStringList &names, int size, const QString &tint)
{
    QString theme = QIcon::themeName();
    if (theme.isEmpty())
        theme = QStringLiteral("default");
    for (QChar &c : theme) {
        if (!c.isLetterOrNumber() && c != QLatin1Char('-') && c != QLatin1Char('_'))
            c = QLatin1Char('_');
    }
    return QStringLiteral("%1/%2/%3/%4").arg(size).arg(tint, theme, names.join(QLatin1Char('/')));
}

// Перекраска значка в один цвет: значок монохромный в любой теме, а цвет
// задаёт палитра приложения — иначе на светлой теме наша шапка получала бы
// чёрные глифы на тёмном фоне.
QPixmap tinted(const QPixmap &source, const QColor &color)
{
    if (source.isNull() || !color.isValid())
        return source;

    QPixmap result(source.size());
    result.setDevicePixelRatio(source.devicePixelRatio());
    result.fill(Qt::transparent);

    QPainter painter(&result);
    painter.drawPixmap(0, 0, source);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(QRect(QPoint(0, 0), source.size()), color);
    painter.end();
    return result;
}

class ThemeIconProvider : public QQuickImageProvider
{
public:
    ThemeIconProvider() : QQuickImageProvider(QQuickImageProvider::Pixmap) {}

    QPixmap requestPixmap(const QString &id, QSize *size, const QSize &requestedSize) override
    {
        if (const auto it = m_cache.constFind(id); it != m_cache.constEnd()) {
            if (size)
                *size = it.value().size();
            return it.value();
        }

        const QStringList parts = id.split(QLatin1Char('/'));
        const bool parsed = parts.size() >= 4;
        int px = parsed ? parts.at(0).toInt() : 16;
        QColor color;
        if (parsed && parts.at(1) != QLatin1String("auto"))
            color = QColor::fromString(QLatin1Char('#') + parts.at(1));
        const QStringList names = parsed ? parts.mid(3) : QStringList{id};

        if (requestedSize.width() > 0)
            px = requestedSize.width();
        if (px <= 0)
            px = 16;

        QIcon icon;
        for (const QString &name : names) {
            if (!QIcon::hasThemeIcon(name))
                continue;
            icon = QIcon::fromTheme(name);
            if (!icon.isNull())
                break;
        }

        QPixmap pixmap;
        if (!icon.isNull()) {
            pixmap = icon.pixmap(QSize(px, px));
            pixmap = tinted(pixmap, color);
        }

        if (size)
            *size = pixmap.size();
        // Кэш маленький и живёт столько же, сколько окно: ключей ровно столько,
        // сколько кнопок × состояний наведения, но потолок держим на будущее.
        if (m_cache.size() > 64)
            m_cache.clear();
        m_cache.insert(id, pixmap);
        return pixmap;
    }

private:
    QHash<QString, QPixmap> m_cache;
};

} // namespace

SystemIcons::SystemIcons(QObject *parent)
    : QObject(parent)
{
}

bool SystemIcons::hasThemeIcon(const QStringList &names) const
{
    for (const QString &name : names) {
        if (QIcon::hasThemeIcon(name))
            return true;
    }
    return false;
}

QUrl SystemIcons::iconUrl(const QStringList &names, int size, const QColor &color)
{
    const QString tint = color.isValid() ? color.name(QColor::HexArgb).mid(1)
                                         : QStringLiteral("auto");
    return urlFor(names, size, tint);
}

QUrl SystemIcons::themeIconUrl(const QStringList &names, int size)
{
    return urlFor(names, size, QStringLiteral("auto"));
}

QUrl SystemIcons::urlFor(const QStringList &names, int size, const QString &tint)
{
    ensureProvider();
    if (names.isEmpty())
        return QUrl();
    return QUrl(QStringLiteral("image://themeicon/") + iconId(names, size, tint));
}

void SystemIcons::ensureProvider()
{
    if (m_installed)
        return;
    if (QQmlEngine *engine = qmlEngine(this)) {
        install(engine);
        m_installed = true;
    }
}

void SystemIcons::install(QQmlEngine *engine)
{
    if (!engine)
        return;
    // addImageProvider забирает владение; повторная установка затёрла бы
    // провайдер вместе с его кэшем, поэтому ставим один раз.
    if (!engine->imageProvider(QStringLiteral("themeicon")))
        engine->addImageProvider(QStringLiteral("themeicon"), new ThemeIconProvider);
}
