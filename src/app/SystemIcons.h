#pragma once

#include <QColor>
#include <QObject>
#include <QQmlEngine>
#include <QStringList>
#include <QUrl>

// Значки из темы иконок рабочего стола (Breeze у Plasma, Adwaita у GNOME и т. д.).
// QML не умеет QIcon, а перерисовывать чужие глифы руками — значит расходиться
// с системой на каждой смене темы. Поэтому иконку отдаёт image provider:
// iconUrl() возвращает ссылку image://themeicon/…, pixmap рисуется в C++ по
// запросу Image (и там же тонируется в цвет темы приложения).
//
// hasThemeIcon() — проверка «в теме системы есть такой значок». Если темы
// иконок нет (минимальная тема, Windows/macOS без XDG-темы), QML рисует свой
// резервный глиф, и кнопки окна не остаются пустыми.
class SystemIcons : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    explicit SystemIcons(QObject *parent = nullptr);

    // Есть ли в теме системы хотя бы одно из имён (берётся первое найденное,
    // поэтому порядок в списке — это порядок предпочтения).
    Q_INVOKABLE bool hasThemeIcon(const QStringList &names) const;

    // Ссылка на значок для Image. size — сторона квадрата в пикселях, color —
    // цвет тонировки (невалидный цвет оставляет цвета темы как есть).
    Q_INVOKABLE QUrl iconUrl(const QStringList &names, int size,
                             const QColor &color = QColor());

    // То же без тонировки: цвета остаются из темы (в Breeze крестик красный).
    Q_INVOKABLE QUrl themeIconUrl(const QStringList &names, int size);

    // Провайдер цепляется к движку один раз. main.cpp зовёт это явно; если
    // приложение забыло (тест грузит WindowControls напрямую), iconUrl
    // доцепит провайдер сам при первом вызове.
    static void install(QQmlEngine *engine);

private:
    // Сборка ссылки: tint — "auto" (цвета темы) или ARGB без «#».
    QUrl urlFor(const QStringList &names, int size, const QString &tint);
    void ensureProvider();

    bool m_installed = false;
};
