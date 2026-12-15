#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>

class QLocalServer;
class QLocalSocket;
class QQuickWindow;

// Драйвер окна: локальный сокет, через который окно управляется как человеком
// и осматривается без глаз. Одна JSON-команда — одна строка запроса, один
// ответ `{ok, value, error}` (см. execute: список команд там же).
//
// Зачем: живой взгляд «проверено глазами» человеком не повторяется, а в
// offscreen мышью и клавиатурой не потыкать. Здесь — действия (click,
// doubleclick, rightclick, key, type, drag, wheel, wait, waitFor, set),
// состояние без окружения (open — хук корня QML, seed — лента/разговор/
// правило/подмена ответа модели, chat — вопрос через композер, как у
// человека) и осмотр (expect, dump, find, overlaps, fits, shot, inspect) над
// настоящим окном; адресация — по objectName (и по contentItem попапа, если
// имя на нём) или координатами сцены. Клиент — тонкий: tools/drive-client.py.
//
// Собирается только в chui_smoke (и в тесты): в продукте chui_ide отладочных
// входов нет вовсе — сокет, повелевающий окном, там был бы дырой.
//
// Что остаётся снаружи: раскладка ОС и drag из настоящего проводника — это
// Xvfb + xdotool, окно Qt такого не видит.
class WindowDriver : public QObject
{
    Q_OBJECT

public:
    explicit WindowDriver(QQuickWindow *window, QObject *parent = nullptr);
    ~WindowDriver() override;

    // Слушать локальный сокет по пути (Unix: файл сокета; старый от прошлого
    // прогона удаляется). false — причина в errorString().
    bool listen(const QString &socketPath);
    QString socketPath() const { return m_socketPath; }
    QString errorString() const { return m_error; }

    // Выполнить одну команду и получить полный ответ. Отдельным методом, а не
    // только из сокета: тесты зовут то же самое без клиента и без сокета.
    QJsonObject execute(const QJsonObject &request);

    // Модель чата для команд seed/chat. nullptr (по умолчанию) — ищем
    // QML-синглтон ChuiIde/ChatController у движка окна; тесты, у которых окно
    // без движка, подставляют объект своим (у него те же Q_INVOKABLE-методы).
    void setChatObject(QObject *chat) { m_chat = chat; }

signals:
    // Пришла команда quit. Приложение выходит (main слушает сигнал и гасит
    // окно с задержкой — ответ должен уйти в сокет), тест оставляет как есть:
    // это событие, а не выход из процесса.
    void quitRequested();

private:
    QJsonObject dispatch(const QJsonObject &request);

    void onNewConnection();
    void readLines(QLocalSocket *socket);
    void handleLine(QLocalSocket *socket, const QByteArray &line);

    // Дождаться кадра: делегаты ListView и содержимое попапа рождаются на
    // кадре раскладки, а в offscreen без отрисовки кадра может не быть вовсе.
    void render();

    QQuickWindow *m_window = nullptr;
    QObject *m_chat = nullptr;
    QLocalServer *m_server = nullptr;
    QString m_socketPath;
    QString m_error;
    QHash<QLocalSocket *, QByteArray> m_buffers;
};
