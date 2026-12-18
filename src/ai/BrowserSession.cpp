#include "ai/BrowserSession.h"

#include "ai/BrowserTools.h"
#include "ai/WebSocket.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>

#ifdef Q_OS_UNIX
#include <signal.h>
#include <unistd.h>
#endif

namespace {
// Сколько последних строк stderr Chrome показываем в отказе: «не запустился»
// без причины — это отписка, а в этих строках обычно и ответ (нет прав,
// занятый профиль, нет библиотеки).
constexpr int kTailLines = 6;
} // namespace

BrowserSession::BrowserSession(QObject *parent) : QObject(parent)
{
    m_startTimer = new QTimer(this);
    m_startTimer->setSingleShot(true);
    connect(m_startTimer, &QTimer::timeout, this, [this] {
        const QString tail = m_tail.join(QStringLiteral(" | "));
        shutdown();
        const QString error = QStringLiteral("браузер не поднялся за %1 с%2")
                                  .arg(BrowserTools::startupMs() / 1000)
                                  .arg(tail.isEmpty() ? QString() : QStringLiteral(": ") + tail);
        if (m_readyReply) {
            takeReady(error);
            return;
        }
        if (busy())
            fail(error);
    });

    m_callTimer = new QTimer(this);
    m_callTimer->setSingleShot(true);
    connect(m_callTimer, &QTimer::timeout, this, [this] {
        if (m_pendingId == 0)
            return;
        const QString method = m_pendingMethod;
        m_pendingId = 0;
        m_pendingReply = nullptr;
        fail(QStringLiteral("браузер не ответил на %1 за %2 с (страница зависла?)")
                 .arg(method)
                 .arg(BrowserTools::kCommandMs / 1000));
    });

    // Переход: ждём loadEventFired, но не бесконечно. Одностраничные
    // приложения грузят содержимое скриптом и после load, поэтому по таймауту
    // снимок всё равно делается — модель увидит то, что уже отрисовано.
    m_navTimer = new QTimer(this);
    m_navTimer->setSingleShot(true);
    connect(m_navTimer, &QTimer::timeout, this, [this] {
        if (!busy() || m_navDone)
            return;
        m_navDone = true;
        emit phase(QStringLiteral("браузер: страница не догрузилась, снимаю как есть"));
        stepSnapshot();
    });

    m_idleTimer = new QTimer(this);
    m_idleTimer->setSingleShot(true);
    m_idleTimer->setInterval(kIdleShutdownMs);
    connect(m_idleTimer, &QTimer::timeout, this, [this] {
        if (busy())
            return;
        qInfo("[INFO] BROWSER idle shutdown");
        shutdown();
    });
}

BrowserSession::~BrowserSession()
{
    shutdown();
}

void BrowserSession::run(const QString &action, const QJsonObject &arguments)
{
    if (busy()) {
        // Очередь держит ChatController, поэтому это защита, а не сценарий.
        emit finished(QStringLiteral("прошлый вызов браузера ещё не закончен"), false);
        return;
    }
    ++m_seq;
    m_action = action.trimmed().toLower();
    m_arguments = arguments;
    m_navDone = true;
    m_clickLabel.clear();
    m_idleTimer->stop();
    m_clock.start();
    emit phase(
        QStringLiteral("браузер: %1").arg(BrowserTools::describeAction(m_action, arguments)));

    if (m_action == QLatin1String("close")) {
        shutdown();
        finish(QStringLiteral("браузер закрыт"), true);
        return;
    }

    const quint64 seq = m_seq;
    ensureReady([this, seq](const QString &error) {
        if (seq != m_seq)
            return;
        if (!error.isEmpty()) {
            fail(error);
            return;
        }
        startAction();
    });
}

void BrowserSession::ensureReady(ReadyReply done)
{
    if (m_socket && m_socket->isOpen() && !m_sessionId.isEmpty()) {
        done(QString());
        return;
    }
    // Готовность одна на сессию: вызовы идут по очереди, и второй ожидающий
    // появиться не может.
    m_readyReply = done;
    if (!m_process)
        startProcess();
}

void BrowserSession::takeReady(const QString &error)
{
    const ReadyReply reply = m_readyReply;
    m_readyReply = nullptr;
    if (reply)
        reply(error);
}

void BrowserSession::startProcess()
{
    const QString program = BrowserTools::chromeProgram();
    if (program.isEmpty()) {
        takeReady(QStringLiteral("браузер не найден: поставь google-chrome или chromium "
                                 "или укажи путь в CHUI_BROWSER_BIN"));
        return;
    }

    // Профиль — свой и временный. Чужой профиль означал бы куки, пароли и
    // сессии человека в браузере, которым управляет модель.
    const QString chosen = qEnvironmentVariable("CHUI_BROWSER_PROFILE").trimmed();
    if (!chosen.isEmpty()) {
        // Каталог от человека: берём, только если это обычный каталог того же
        // пользователя (не ссылка на чужой) и не удаляем его при закрытии.
        const QFileInfo info(chosen);
        if (info.exists() && (!info.isDir() || info.isSymLink())) {
            takeReady(QStringLiteral("CHUI_BROWSER_PROFILE не каталог: %1").arg(chosen));
            return;
        }
#ifdef Q_OS_UNIX
        if (info.exists() && info.ownerId() != ::geteuid()) {
            takeReady(QStringLiteral("CHUI_BROWSER_PROFILE чужой: %1").arg(chosen));
            return;
        }
#endif
        if (!info.exists() && !QDir().mkpath(chosen)) {
            takeReady(QStringLiteral("нет каталога для профиля браузера: %1").arg(chosen));
            return;
        }
        m_profileDir = chosen;
    } else {
        // Свой временный профиль: mkdtemp даёт непредсказуемое имя и права
        // 0700 — чужой каталог в /tmp подсунуть нельзя.
        delete m_tempProfile;
        m_tempProfile =
            new QTemporaryDir(QDir::tempPath() + QStringLiteral("/chui-browser-XXXXXX"));
        if (!m_tempProfile->isValid()) {
            const QString error = m_tempProfile->errorString();
            delete m_tempProfile;
            m_tempProfile = nullptr;
            takeReady(
                QStringLiteral("нет временного каталога для профиля браузера: %1").arg(error));
            return;
        }
        m_profileDir = m_tempProfile->path();
    }
    m_log.clear();
    m_tail.clear();

    m_process = new QProcess(this);
    // stdout и stderr в один поток: «DevTools listening on …» Chrome пишет в
    // stderr, а остальное нам нужно только как причина отказа.
    m_process->setProcessChannelMode(QProcess::MergedChannels);
#ifdef Q_OS_UNIX
    // Своя группа процессов: Chrome поднимает zygote, renderer и gpu, и
    // одиночный kill() оставил бы их жить после «стоп».
    m_process->setChildProcessModifier([] { ::setsid(); });
    connect(m_process, &QProcess::started, this, [this] {
        if (m_process)
            m_processPid = qint64(m_process->processId());
    });
#endif
    connect(m_process, &QProcess::readyRead, this, &BrowserSession::readProcessLog);
    connect(m_process, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus) {
        readProcessLog();
        const QString tail = m_tail.join(QStringLiteral(" | "));
        killProcess();
        const QString error = QStringLiteral("браузер закрылся (код %1)%2")
                                  .arg(exitCode)
                                  .arg(tail.isEmpty() ? QString() : QStringLiteral(": ") + tail);
        if (m_readyReply) {
            takeReady(error);
            return;
        }
        if (busy())
            fail(error);
    });
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || !m_process)
            return;
        const QString reason = m_process->errorString();
        killProcess();
        const QString text = QStringLiteral("браузер не запустился: %1").arg(reason);
        if (m_readyReply) {
            takeReady(text);
            return;
        }
        if (busy())
            fail(text);
    });

    emit phase(QStringLiteral("браузер: запускается"));
    m_process->start(program, BrowserTools::launchArguments(m_profileDir, 0));
    m_startTimer->start(BrowserTools::startupMs());
}

void BrowserSession::readProcessLog()
{
    if (!m_process)
        return;
    m_log += m_process->readAllStandardOutput();
    int newline = m_log.indexOf('\n');
    while (newline >= 0) {
        const QByteArray line = m_log.left(newline);
        m_log.remove(0, newline + 1);

        QUrl url;
        if (m_startTimer->isActive() && BrowserTools::devToolsUrl(line, &url)) {
            m_startTimer->stop();
            openSocket(url);
            newline = m_log.indexOf('\n');
            continue;
        }
        const QByteArray trimmed = line.trimmed();
        if (!trimmed.isEmpty() && !trimmed.contains("DevTools listening on")) {
            m_tail.append(QString::fromUtf8(trimmed));
            while (m_tail.size() > kTailLines)
                m_tail.removeFirst();
        }
        newline = m_log.indexOf('\n');
    }
    // Строка без перевода строки не должна расти без предела: у Chrome бывает
    // шум вроде бесконечного предупреждения.
    if (m_log.size() > 64 * 1024)
        m_log = m_log.right(4096);
}

void BrowserSession::openSocket(const QUrl &url)
{
    // Сокет прошлой сессии (если был) уже закрыт вместе с процессом.
    if (m_socket) {
        m_socket->deleteLater();
        m_socket = nullptr;
    }
    m_socket = new WebSocketClient(this);
    connect(m_socket, &WebSocketClient::opened, this, &BrowserSession::onSocketOpened);
    connect(m_socket, &WebSocketClient::textMessage, this, &BrowserSession::onSocketText);
    connect(m_socket, &WebSocketClient::failed, this, [this](const QString &error) {
        const QString text = QStringLiteral("соединение с браузером: %1").arg(error);
        if (m_readyReply) {
            takeReady(text);
            return;
        }
        if (busy())
            fail(text);
    });
    connect(m_socket, &WebSocketClient::closed, this, [this] {
        m_sessionId.clear();
        m_targetId.clear();
        if (m_readyReply) {
            takeReady(QStringLiteral("браузер закрыл соединение"));
            return;
        }
        if (busy())
            fail(QStringLiteral("соединение с браузером закрыто"));
    });
    emit phase(QStringLiteral("браузер: подключается"));
    m_socket->open(url);
}

void BrowserSession::onSocketOpened()
{
    const quint64 seq = m_seq;
    // Браузер готов, но говорить пока не с кем: команды страницы идут в
    // сессию вкладки. Вкладку создаём сами — свою, чистую.
    send(
        QStringLiteral("Target.createTarget"),
        QJsonObject{{QStringLiteral("url"), QStringLiteral("about:blank")}},
        [this, seq](const QJsonObject &result, const QString &error) {
            if (seq != m_seq)
                return;
            if (!error.isEmpty()) {
                takeReady(QStringLiteral("браузер не создал вкладку: %1").arg(error));
                return;
            }
            m_targetId = result.value(QStringLiteral("targetId")).toString();
            if (m_targetId.isEmpty()) {
                takeReady(QStringLiteral("браузер не создал вкладку: пустой targetId"));
                return;
            }
            send(
                QStringLiteral("Target.attachToTarget"),
                QJsonObject{{QStringLiteral("targetId"), m_targetId},
                            {QStringLiteral("flatten"), true}},
                [this, seq](const QJsonObject &attached, const QString &attachError) {
                    if (seq != m_seq)
                        return;
                    if (!attachError.isEmpty()) {
                        takeReady(QStringLiteral("браузер не дал вкладку: %1").arg(attachError));
                        return;
                    }
                    m_sessionId = attached.value(QStringLiteral("sessionId")).toString();
                    if (m_sessionId.isEmpty()) {
                        takeReady(QStringLiteral("браузер не дал сессию вкладки"));
                        return;
                    }
                    // Page.enable нужен ради loadEventFired (ждать переход),
                    // Runtime.enable — ради наших скриптов: без него
                    // Runtime.evaluate отвечает «domain not enabled». Оба
                    // домена — вкладки, то есть с sessionId: на уровне
                    // браузера таких доменов нет.
                    send(QStringLiteral("Page.enable"), QJsonObject(),
                         [this, seq](const QJsonObject &, const QString &pageError) {
                             if (seq != m_seq)
                                 return;
                             if (!pageError.isEmpty()) {
                                 takeReady(pageError);
                                 return;
                             }
                             send(QStringLiteral("Runtime.enable"), QJsonObject(),
                                  [this, seq](const QJsonObject &, const QString &runError) {
                                      if (seq != m_seq)
                                          return;
                                      takeReady(runError);
                                  });
                         });
                },
                false);
        },
        false);
}

void BrowserSession::onSocketText(const QByteArray &payload)
{
    const QJsonObject message = QJsonDocument::fromJson(payload).object();
    if (message.contains(QStringLiteral("id"))) {
        const qint64 id = qint64(message.value(QStringLiteral("id")).toDouble());
        if (id != m_pendingId)
            return; // ответ на команду, которую мы уже не ждём
        const Reply reply = m_pendingReply;
        m_pendingId = 0;
        m_pendingReply = nullptr;
        m_pendingMethod.clear();
        m_callTimer->stop();
        if (message.contains(QStringLiteral("error"))) {
            const QJsonObject error = message.value(QStringLiteral("error")).toObject();
            QString text = error.value(QStringLiteral("message")).toString();
            if (text.isEmpty())
                text = QStringLiteral("ошибка CDP без описания");
            if (reply)
                reply(QJsonObject(), text);
            return;
        }
        if (reply)
            reply(message.value(QStringLiteral("result")).toObject(), QString());
        return;
    }

    const QString method = message.value(QStringLiteral("method")).toString();
    if (method == QLatin1String("Page.loadEventFired"))
        onLoad();
}

void BrowserSession::onLoad()
{
    if (!busy() || m_navDone)
        return;
    m_navDone = true;
    m_navTimer->stop();
    // Ответ на вызов — не «нажалось», а «вот что стало»: модель иначе
    // выдумывает результат клика. Снимок делает шаг действия.
    stepSnapshot();
}

void BrowserSession::send(const QString &method, const QJsonObject &params, Reply done,
                          bool pageLevel)
{
    if (!m_socket || !m_socket->isOpen()) {
        if (done)
            done(QJsonObject(), QStringLiteral("нет соединения с браузером"));
        return;
    }
    if (pageLevel && m_sessionId.isEmpty()) {
        if (done)
            done(QJsonObject(), QStringLiteral("нет сессии вкладки"));
        return;
    }
    if (m_pendingId != 0) {
        if (done)
            done(QJsonObject(), QStringLiteral("браузер ещё считает прошлую команду"));
        return;
    }

    const qint64 id = ++m_nextId;
    QJsonObject message{{QStringLiteral("id"), double(id)},
                        {QStringLiteral("method"), method},
                        {QStringLiteral("params"), params}};
    if (pageLevel)
        message.insert(QStringLiteral("sessionId"), m_sessionId);

    m_pendingId = id;
    m_pendingMethod = method;
    m_pendingReply = done;
    m_callTimer->start(BrowserTools::kCommandMs);
    m_socket->sendText(QJsonDocument(message).toJson(QJsonDocument::Compact));
}

void BrowserSession::evaluate(const QString &expression, ValueReply done)
{
    const quint64 seq = m_seq;
    const QJsonObject params{{QStringLiteral("expression"), expression},
                             {QStringLiteral("returnByValue"), true},
                             {QStringLiteral("awaitPromise"), false},
                             // userGesture: без активации страница вправе
                             // отказать в фокусе и клике — а мы и есть
                             // пользователь, который нажал.
                             {QStringLiteral("userGesture"), true}};
    send(QStringLiteral("Runtime.evaluate"), params,
         [done, seq, this](const QJsonObject &result, const QString &error) {
             if (seq != m_seq)
                 return;
             if (!error.isEmpty()) {
                 done(QJsonObject(), error);
                 return;
             }
             const QJsonObject details =
                 result.value(QStringLiteral("exceptionDetails")).toObject();
             if (!details.isEmpty()) {
                 QString text = details.value(QStringLiteral("text")).toString();
                 const QJsonObject exception =
                     details.value(QStringLiteral("exception")).toObject();
                 if (exception.contains(QStringLiteral("description")))
                     text = exception.value(QStringLiteral("description")).toString();
                 if (text.isEmpty())
                     text = QStringLiteral("без описания");
                 done(QJsonObject(), QStringLiteral("скрипт на странице упал: %1").arg(text));
                 return;
             }
             const QJsonObject remote = result.value(QStringLiteral("result")).toObject();
             if (remote.value(QStringLiteral("subtype")).toString() == QLatin1String("error")) {
                 done(QJsonObject(),
                      QStringLiteral("страница вернула ошибку: %1")
                          .arg(remote.value(QStringLiteral("description")).toString()));
                 return;
             }
             done(remote.value(QStringLiteral("value")).toObject(), QString());
         });
}

void BrowserSession::startAction()
{
    if (m_action == QLatin1String("open")) {
        stepOpen();
        return;
    }
    if (m_action == QLatin1String("snapshot")) {
        stepSnapshot();
        return;
    }
    if (m_action == QLatin1String("click")) {
        stepClick();
        return;
    }
    if (m_action == QLatin1String("type")) {
        stepType();
        return;
    }
    if (m_action == QLatin1String("read")) {
        stepRead();
        return;
    }
    fail(QStringLiteral("неизвестный action «%1»").arg(m_action));
}

void BrowserSession::stepOpen()
{
    const quint64 seq = m_seq;
    const QString raw = m_arguments.value(QStringLiteral("url")).toString();
    QString normalized;
    // Адрес проверяется ещё раз, хотя ChatController уже проверил: здесь он
    // уходит в браузер, и второго шанса отклонить его не будет. Разница только
    // в живой тест: CHUI_BROWSER_TEST_URLS разрешает file:// из временного
    // каталога — в инструменте этот флаг никто не ставит.
    const QString refusal = BrowserTools::checkSessionUrl(raw, &normalized);
    if (!refusal.isEmpty()) {
        fail(refusal);
        return;
    }

    m_navDone = false;
    m_navTimer->start(BrowserTools::kNavigateMs);
    emit phase(QStringLiteral("браузер: открывает %1").arg(normalized));
    send(QStringLiteral("Page.navigate"), QJsonObject{{QStringLiteral("url"), normalized}},
         [this, seq, normalized](const QJsonObject &result, const QString &error) {
             if (seq != m_seq)
                 return;
             if (!error.isEmpty()) {
                 fail(QStringLiteral("страница %1 не открылась: %2").arg(normalized, error));
                 return;
             }
             const QString errorText = result.value(QStringLiteral("errorText")).toString();
             if (!errorText.isEmpty()) {
                 fail(QStringLiteral("страница %1 не открылась: %2").arg(normalized, errorText));
                 return;
             }
             // Дальше ждём loadEventFired (или таймаут m_navTimer): снимок
             // делает onLoad.
         });
}

void BrowserSession::stepSnapshot()
{
    const quint64 seq = m_seq;
    evaluate(BrowserTools::snapshotScript(),
             [this, seq](const QJsonObject &value, const QString &error) {
                 if (seq != m_seq)
                     return;
                 if (!error.isEmpty()) {
                     fail(error);
                     return;
                 }
                 QString output = BrowserTools::formatSnapshot(value);
                 if (!m_clickLabel.isEmpty())
                     output = QStringLiteral("Клик по «%1»\n\n").arg(m_clickLabel) + output;
                 finish(output, true);
             });
}

void BrowserSession::stepClick()
{
    const quint64 seq = m_seq;
    const int index = m_arguments.value(QStringLiteral("element")).toInt(-1);
    if (index < 0) {
        fail(QStringLiteral("для click нужен element — номер из снимка (начни с action snapshot)"));
        return;
    }
    evaluate(BrowserTools::elementBoxScript(index), [this, seq](const QJsonObject &box,
                                                                const QString &error) {
        if (seq != m_seq)
            return;
        if (!error.isEmpty()) {
            fail(error);
            return;
        }
        if (!box.value(QStringLiteral("ok")).toBool()) {
            fail(box.value(QStringLiteral("error")).toString());
            return;
        }
        m_clickLabel = box.value(QStringLiteral("label")).toString().simplified();
        m_navDone = false;
        // После клика ждём меньше, чем после open: чаще всего перехода
        // нет, и пятнадцать секунд простоя на каждый клик — это ход,
        // который ничего не делает.
        m_navTimer->start(BrowserTools::kClickWaitMs);
        press(box.value(QStringLiteral("x")).toDouble(), box.value(QStringLiteral("y")).toDouble(),
              [this, seq](const QString &pressError) {
                  if (seq != m_seq)
                      return;
                  if (!pressError.isEmpty()) {
                      fail(pressError);
                      return;
                  }
                  // Клик мог не вызвать перехода: тогда loadEventFired
                  // не придёт и снимок сделает m_navTimer. Клик,
                  // который ничего не изменил, — тоже ответ, а не
                  // повод молчать.
              });
    });
}

void BrowserSession::press(double x, double y, std::function<void(const QString &)> done)
{
    const quint64 seq = m_seq;
    const QJsonObject base{{QStringLiteral("x"), x},
                           {QStringLiteral("y"), y},
                           {QStringLiteral("button"), QStringLiteral("left")},
                           {QStringLiteral("clickCount"), 1}};
    QJsonObject down = base;
    down.insert(QStringLiteral("type"), QStringLiteral("mousePressed"));
    QJsonObject up = base;
    up.insert(QStringLiteral("type"), QStringLiteral("mouseReleased"));
    // Настоящие события мыши, а не el.click(): половина сайтов слушает
    // mousedown/mouseup и координаты, и «программный» клик у них не работает.
    send(QStringLiteral("Input.dispatchMouseEvent"), down,
         [this, seq, up, done](const QJsonObject &, const QString &error) {
             if (seq != m_seq)
                 return;
             if (!error.isEmpty()) {
                 done(error);
                 return;
             }
             send(QStringLiteral("Input.dispatchMouseEvent"), up,
                  [done](const QJsonObject &, const QString &releaseError) { done(releaseError); });
         });
}

void BrowserSession::stepType()
{
    const quint64 seq = m_seq;
    const int index = m_arguments.value(QStringLiteral("element")).toInt(-1);
    if (index < 0) {
        fail(QStringLiteral("для type нужен element — номер поля из снимка"));
        return;
    }
    const QString text = m_arguments.value(QStringLiteral("text")).toString();
    if (text.isEmpty()) {
        fail(QStringLiteral("для type нужен text: пустая строка ничего не набирает"));
        return;
    }
    evaluate(BrowserTools::focusScript(index), [this, seq, index, text](const QJsonObject &focused,
                                                                        const QString &error) {
        if (seq != m_seq)
            return;
        if (!error.isEmpty()) {
            fail(error);
            return;
        }
        if (!focused.value(QStringLiteral("ok")).toBool()) {
            fail(focused.value(QStringLiteral("error")).toString());
            return;
        }
        // Input.insertText, а не el.value = …: управляемые поля
        // (React и подобные) значение мимо событий ввода не принимают.
        send(QStringLiteral("Input.insertText"), QJsonObject{{QStringLiteral("text"), text}},
             [this, seq, index](const QJsonObject &, const QString &insertError) {
                 if (seq != m_seq)
                     return;
                 if (!insertError.isEmpty()) {
                     fail(insertError);
                     return;
                 }
                 evaluate(BrowserTools::elementScript(index),
                          [this, seq, index](const QJsonObject &element, const QString &readError) {
                              if (seq != m_seq)
                                  return;
                              if (!readError.isEmpty()) {
                                  fail(readError);
                                  return;
                              }
                              finish(QStringLiteral("набрано в элемент %1\n%2")
                                         .arg(index)
                                         .arg(BrowserTools::formatElement(element)),
                                     true);
                          });
             });
    });
}

void BrowserSession::stepRead()
{
    const quint64 seq = m_seq;
    const int index = m_arguments.value(QStringLiteral("element")).toInt(-1);
    if (index < 0) {
        fail(QStringLiteral("для read нужен element — номер из снимка"));
        return;
    }
    evaluate(BrowserTools::elementScript(index),
             [this, seq](const QJsonObject &element, const QString &error) {
                 if (seq != m_seq)
                     return;
                 if (!error.isEmpty()) {
                     fail(error);
                     return;
                 }
                 if (!element.value(QStringLiteral("ok")).toBool()) {
                     fail(element.value(QStringLiteral("error")).toString());
                     return;
                 }
                 finish(BrowserTools::formatElement(element), true);
             });
}

void BrowserSession::finish(const QString &output, bool ok)
{
    m_action.clear();
    m_arguments = QJsonObject();
    m_navTimer->stop();
    m_callTimer->stop();
    m_startTimer->stop();
    m_pendingId = 0;
    m_pendingReply = nullptr;
    m_readyReply = nullptr;
    m_pendingMethod.clear();
    m_clickLabel.clear();
    const int elapsedMs = int(m_clock.elapsed());
    qInfo("[INFO] BROWSER ok=%d %dms", int(ok), elapsedMs);
    // Браузер живёт ещё минуту: в одном ходе за open идут клики и новые
    // снимки, и поднимать Chrome заново на каждый вызов — это секунды.
    if (m_process && !m_idleTimer->isActive())
        m_idleTimer->start(kIdleShutdownMs);
    emit finished(output, ok);
}

void BrowserSession::fail(const QString &error)
{
    finish(error, false);
}

void BrowserSession::abort()
{
    // Поколение вперёд: ответы брошенного вызова уже не наши.
    ++m_seq;
    m_action.clear();
    m_arguments = QJsonObject();
    m_pendingId = 0;
    m_pendingReply = nullptr;
    m_readyReply = nullptr;
    m_pendingMethod.clear();
    m_clickLabel.clear();
    m_callTimer->stop();
    m_navTimer->stop();
    m_startTimer->stop();
    m_idleTimer->stop();
    shutdown();
}

void BrowserSession::shutdown()
{
    m_idleTimer->stop();
    if (m_socket) {
        WebSocketClient *socket = m_socket;
        m_socket = nullptr;
        socket->disconnect(this);
        socket->close();
        socket->deleteLater();
    }
    m_sessionId.clear();
    m_targetId.clear();
    if (m_process) {
        QProcess *process = m_process;
        m_process = nullptr;
        process->disconnect(this);
        // SIGTERM группе: Chrome успевает убрать за собой профиль, а не
        // оставляет полусостояние в каталоге.
        process->terminate();
        if (!process->waitForFinished(3000)) {
            process->kill();
            process->waitForFinished(2000);
        }
        process->deleteLater();
    }
#ifdef Q_OS_UNIX
    // Дети Chrome (renderer, gpu, zygote) живут в одной группе с ним:
    // terminate() им не достаётся, поэтому группу гасим отдельно.
    if (m_processPid > 0)
        ::kill(-pid_t(m_processPid), SIGKILL);
#endif
    m_processPid = 0;
    // Профиль — временный каталог: без удаления каждый ход оставлял бы в /tmp
    // десятки мегабайт чужого кеша. CHUI_BROWSER_KEEP_PROFILE=1 оставляет его
    // для разбора (что именно увидел агент).
    if (m_tempProfile) {
        // Убираем только то, что создали сами (mkdtemp, 0700): каталог из
        // CHUI_BROWSER_PROFILE принадлежит человеку, его не трогаем.
        if (qEnvironmentVariableIntValue("CHUI_BROWSER_KEEP_PROFILE") == 1)
            m_tempProfile->setAutoRemove(false);
        delete m_tempProfile;
        m_tempProfile = nullptr;
    }
    m_profileDir.clear();
}

void BrowserSession::killProcess()
{
    if (!m_process)
        return;
    QProcess *process = m_process;
    m_process = nullptr;
    process->disconnect(this);
#ifdef Q_OS_UNIX
    if (m_processPid > 0)
        ::kill(-pid_t(m_processPid), SIGKILL);
#endif
    m_processPid = 0;
    process->kill();
    process->deleteLater();
}
