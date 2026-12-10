#include "app/Notifier.h"

#include "ai/ChatController.h"

#include <QApplication>
#include <QGuiApplication>
#include <QIcon>
#include <QSystemTrayIcon>
#include <QWindow>

#ifdef CHUI_HAVE_DBUS
#include <QDBusConnection>
#include <QDBusMessage>
#endif

namespace {

// Системный путь на Linux: org.freedesktop.Notifications. QSystemTrayIcon
// молчит, если трея нет (GNOME без расширения), а D-Bus-сервис уведомлений
// есть почти всегда. false — сервиса нет или он не ответил: тогда трей.
#ifdef CHUI_HAVE_DBUS
bool dbusPresent(const QString &title, const QString &body)
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return false;
    QDBusMessage call = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.Notifications"),
        QStringLiteral("/org/freedesktop/Notifications"),
        QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("Notify"));
    // app_name, replaces_id, app_icon, summary, body, actions, hints, timeout.
    // Действие "default" — то, что человек ждёт от клика по уведомлению;
    // подпись второго действия нужна части демонов, чтобы считать его кнопкой.
    call << QStringLiteral("chui_iDE") << uint(0) << QStringLiteral("accessories-text-editor")
         << title << body
         << QStringList{QStringLiteral("default"), QStringLiteral("Открыть окно")} << QVariantMap()
         << 5000;
    const QDBusMessage reply = bus.call(call, QDBus::Block, 2000);
    return reply.type() == QDBusMessage::ReplyMessage;
}
#endif

} // namespace

Notifier::Notifier(QObject *parent)
    : QObject(parent)
{
#ifdef CHUI_HAVE_DBUS
    // Клик по уведомлению приходит не ответом на запрос, а сигналом — службы
    // уведомлений не знают, кто их позвал. Подписка дешёвая: без сервиса она
    // просто никогда не сработает.
    QDBusConnection::sessionBus().connect(
        QStringLiteral("org.freedesktop.Notifications"),
        QStringLiteral("/org/freedesktop/Notifications"),
        QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("ActionInvoked"), this,
        SLOT(handleAction(uint, QString)));
#endif
}

Notifier::~Notifier()
{
    // Иконка трея — индикатор, а не настройка: с закрытием окна она не нужна.
    if (m_tray)
        m_tray->hide();
}

void Notifier::setPresenter(std::function<void(const QString &, const QString &)> presenter)
{
    m_presenter = std::move(presenter);
}

bool Notifier::windowActive()
{
    const QWindow *window = QGuiApplication::focusWindow();
    return window && window->isActive();
}

// Два повода позвонить — ровно те, что названы в TASKS.md: конец хода и
// вопрос ask_user. Оба решаются здесь, а не в main.cpp: иначе правило
// «не звонить, когда окно в фокусе» проверялось бы только глазами.
void Notifier::attach(ChatController *chat)
{
    if (m_chat)
        disconnect(m_chat, nullptr, this, nullptr);
    m_chat = chat;
    m_turnWasBusy = false;
    if (!chat)
        return;

    connect(chat, &ChatController::busyChanged, this, [this] {
        if (m_chat->busy()) {
            m_turnWasBusy = true;
            return;
        }
        if (!m_turnWasBusy)
            return;
        m_turnWasBusy = false;
        // Пауза ask_user тоже гасит busy, но ход жив — о ней говорит сигнал
        // ниже. «Ход закончен» на вопрос, который человек ещё не прочитал,
        // было бы прямой ложью.
        if (m_chat->promptPending())
            return;
        notify(QStringLiteral("ход закончен"), m_chat->statusText());
    });
    connect(chat, &ChatController::promptPendingChanged, this, [this] {
        if (!m_chat->promptPending())
            return;
        // Вопрос — пауза, а не конец: конец хода придёт своим busyChanged.
        m_turnWasBusy = false;
        notify(QStringLiteral("агент ждёт ответа"), m_chat->statusText());
    });
}

bool Notifier::notify(const QString &title, const QString &body)
{
    // Выключатель — в настройках AI (AiSettings::notify): без контроллера
    // настройки не прочитать, а звонить «на всякий случай» нельзя.
    if (!m_chat || !m_chat->notify())
        return false;
    if (windowActive())
        return false;
    present(title, body);
    return true;
}

void Notifier::present(const QString &title, const QString &body)
{
    if (m_presenter) {
        m_presenter(title, body);
        return;
    }
#ifdef CHUI_HAVE_DBUS
    if (dbusPresent(title, body))
        return;
#endif
    if (!m_tray) {
        m_tray = new QSystemTrayIcon(QApplication::windowIcon(), this);
        m_tray->setToolTip(QStringLiteral("chui_iDE"));
        // Клик по самой иконке и по уведомлению — один и тот же повод вернуться
        // в окно (см. main.cpp).
        connect(m_tray, &QSystemTrayIcon::messageClicked, this, &Notifier::clicked);
        connect(m_tray, &QSystemTrayIcon::activated, this,
                [this](QSystemTrayIcon::ActivationReason reason) {
                    if (reason == QSystemTrayIcon::Trigger)
                        emit clicked();
                });
    }
    // Ни трея, ни уведомлений: молчим, а не пишем в лог на каждый ход.
    if (!QSystemTrayIcon::isSystemTrayAvailable())
        return;
    m_tray->show();
    m_tray->showMessage(title, body, QSystemTrayIcon::Information, 5000);
}

void Notifier::handleAction(uint id, const QString &key)
{
    Q_UNUSED(id)
    // Пустой ключ — клик по телу уведомления на части демонов.
    if (key.isEmpty() || key == QLatin1String("default"))
        emit clicked();
}
