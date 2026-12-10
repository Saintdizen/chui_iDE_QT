#pragma once

// Notifier — системное уведомление о ходе агента: тихий сигнал, когда окно не
// в фокусе. Единственным признаком конца хода был статусбар, а он виден только
// в открытом окне; длинный ход иначе ждут глазами (TASKS.md, «Уведомление
// о конце хода и о вопросе ask_user»).
//
// Класс ничего не знает про QML: он слушает два сигнала ChatController
// (busyChanged, promptPendingChanged) и решает, звонить ли. Решение — здесь,
// а не в main.cpp, потому что оно проверяется тестом без окна и рабочего стола:
// показ вынесен в подменяемую функцию (setPresenter).
#include <QObject>
#include <QString>

#include <functional>

class ChatController;
class QSystemTrayIcon;

class Notifier : public QObject
{
    Q_OBJECT

public:
    explicit Notifier(QObject *parent = nullptr);
    ~Notifier() override;

    // Следить за ходом агента. nullptr — отписаться. Выключатель уведомлений
    // спрашивается у самого контроллера (ChatController::notify): настройка
    // живёт в ai.ini рядом с пилюлями, второй её копии здесь быть не должно.
    void attach(ChatController *chat);
    ChatController *chat() const { return m_chat; }

    // Подмена показа: тест проверяет правила, а не рабочий стол.
    // Пустая функция — системный путь (трей / org.freedesktop.Notifications).
    void setPresenter(std::function<void(const QString &title, const QString &body)> presenter);

    // Показать уведомление, если это уместно: включено в настройках AI и окно
    // сейчас не в фокусе. Возвращает true, если показ состоялся.
    bool notify(const QString &title, const QString &body);

signals:
    // Человек кликнул по уведомлению: окно пора поднять (см. main.cpp).
    void clicked();

private:
    // Системный путь: без него уведомлений нет вовсе.
    void present(const QString &title, const QString &body);
    // Окно в фокусе — человек и так всё видит, сигнал только отвлекал бы.
    // Окон может не быть совсем (тесты, смоук) — тогда не «в фокусе».
    static bool windowActive();

    ChatController *m_chat = nullptr;
    // Ход был занят: конец хода — это переход busy true -> false, а не просто
    // «busy = false» (пауза ask_user гасит busy, но ход жив).
    bool m_turnWasBusy = false;
    std::function<void(const QString &, const QString &)> m_presenter;
    QSystemTrayIcon *m_tray = nullptr;

private slots:
    // Клик по уведомлению от D-Bus (org.freedesktop.Notifications).
    void handleAction(uint id, const QString &key);
};
