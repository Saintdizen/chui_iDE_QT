// Файловые инструменты и run_command: запуск, вывод, отказ,
// завершение и отмена.
//
// Часть ChatController: см. src/ai/ChatControllerPrivate.h и ChatController.h.

#include "ai/ChatController.h"

#include "ai/ChatControllerPrivate.h"

using namespace chui::ai::chatdetail;

// Файловые инструменты считаются в пуле потоков, а не в UI-потоке: search_text
// обходит тысячи файлов, read_file читает мегабайты — синхронный вызов замирал
// бы на всё это время. Шаговый цикл продолжается из finished, как и у run_command.
void ChatController::startFileTool(const QJsonObject &call, const QString &name,
                                   const QJsonObject &arguments)
{
    // Снимок контекста: рабочий поток не имеет права читать поля контроллера.
    // Журнал чтения идёт копией: по нему edit_file/write_file отличают свежее
    // чтение от устаревшего (файл могла изменить команда run_command).
    FileTools::Context context{m_projectRoot, m_settings.access};
    context.readStamps = m_readStamps;
    // Журнал диапазонов — чтобы повторное чтение того же куска файла в этом
    // ходе отвечало шапкой «без изменений», а не текстом заново.
    context.readCovers = m_readCovers;
    const quint64 seq = ++m_toolSeq;

    // Автопроверка правки: сколько ошибок было в файле до записи. Снимаем
    // здесь, в UI-потоке и до пула: после записи сервер придёт с новым срезом,
    // а прежнего уже не спросишь. -1 — снимать было нечего.
    m_editBaseline = -1;
    if (m_diagnostics &&
        (name == QLatin1String("edit_file") || name == QLatin1String("write_file"))) {
        bool inside = false;
        const QString target = FileTools::resolveInProject(
            m_projectRoot, arguments.value(QStringLiteral("path")).toString().trimmed(), &inside);
        if (inside)
            m_editBaseline = m_diagnostics->errorCountFor(target);
    }

    auto *watcher = new QFutureWatcher<FileToolOutcome>(this);
    connect(watcher, &QFutureWatcher<FileToolOutcome>::finished, this, [this, watcher, seq, call] {
        const FileToolOutcome outcome = watcher->result();
        watcher->deleteLater();

        // Журнал чтения обновляем до проверки номера: запись на диск могла
        // состояться даже у вызова, чей результат уже не нужен, и следующая
        // правка обязана это знать.
        QHash<QString, QString> stamps = outcome.stamps;
        if (!outcome.stampPath.isEmpty())
            stamps.insert(outcome.stampPath, outcome.stamp);
        mergeReadStamps(stamps, !stamps.isEmpty());
        // Правка агента прошла мимо редактора: говорим серверу, а не ждём,
        // что он заметит файл сам (правка заголовка меняет диагностику .cpp).
        notifyLspFilesChanged(outcome.writtenPaths);
        // Правка легла на диск — редактор показывает её обзором прямо в файле:
        // тот же снимок, что помнит карточка ленты. Здесь, до проверки номера
        // хода: запись уже состоялась, и файл правлен даже у отменённого шага.
        if (outcome.ok && !outcome.snapshotId.isEmpty() && !outcome.stampPath.isEmpty()) {
            const QString editedName = call.value(QStringLiteral("function"))
                                           .toObject()
                                           .value(QStringLiteral("name"))
                                           .toString();
            if (editedName == QLatin1String("edit_file") ||
                editedName == QLatin1String("write_file"))
                emit fileEdited(outcome.stampPath, outcome.snapshotId);
        }

        // Пока задача считалась, мог наступить «стоп» или новый ход: результат
        // устаревшего запуска в чужой шаг не пишем. Сравнение по номеру, а не по
        // указателю — брошенные задачи доживают свой век в пуле потоков.
        if (seq != m_toolSeq)
            return;

        const int elapsedMs = int(m_toolClock.elapsed());
        const QString toolName = call.value(QStringLiteral("function"))
                                     .toObject()
                                     .value(QStringLiteral("name"))
                                     .toString();
        // Тот же журнал, что у SEQ: видно, что инструмент отработал в фоне и
        // сколько занял, — без него асинхронную ветку не проверить из консоли.
        qInfo("[INFO] TOOL %s ok=%d %dms", qUtf8Printable(toolName), int(outcome.ok), elapsedMs);
        if (!m_busy) {
            // Гонка с «стоп»: шаг уже не наш, но карточка остаётся — иначе в ленте
            // был бы вызов без вывода (так же поступает убитая run_command).
            ToolFeed stopped;
            stopped.text = QStringLiteral("```\n[остановлено]\n```");
            stopped.blocks = Markdown::blocks(stopped.text);
            appendToolCard(toolName.isEmpty() ? QStringLiteral("tool") : toolName, stopped,
                           elapsedMs, false);
            return;
        }
        // Снимок прежнего текста есть только у правок файла (FileHistory), и
        // путь у него тот же, что у журнала чтения: относительно корня.
        UndoInfo undo;
        if (outcome.ok && !outcome.snapshotId.isEmpty()) {
            undo.path = outcome.stampPath;
            undo.snapshot = outcome.snapshotId;
            undo.stamp = outcome.stamp;
        }
        // Успешная правка — повод выровнять тронутые строки сервером (если он
        // это умеет): после чужого форматтера дословный find в следующем
        // edit_file перестал бы совпадать. Вызов тогда завершается из
        // finishFormat, а не здесь.
        if ((toolName == QLatin1String("edit_file") || toolName == QLatin1String("write_file")) &&
            outcome.ok &&
            startFormatAfterEdit(call, outcome.output, outcome.stampPath, outcome.changeStartLine,
                                 outcome.changeEndLine, undo)) {
            return;
        }
        // Автопроверка правки: ошибки файла — в том же ответе, а не отдельным
        // `diagnostics` (TASKS.md). Тогда вызов завершится из
        // completePostEditCheck, и шаг продолжится оттуда же.
        if ((toolName == QLatin1String("edit_file") || toolName == QLatin1String("write_file")) &&
            outcome.ok &&
            startPostEditCheck(call, outcome.output, elapsedMs, outcome.ok, undo,
                               QDir(m_projectRoot).absoluteFilePath(outcome.stampPath))) {
            return;
        }
        // Журнал прочитанных диапазонов — только здесь: вывод этого вызова
        // действительно уходит в диалог шага, а дедуп обещает «этот текст уже
        // выше». Брошенный (стоп) и отменённый вызов его не пишет.
        if (outcome.ok && outcome.readFirst > 0 && !outcome.stampPath.isEmpty()) {
            m_readCovers.insert(outcome.stampPath,
                                FileTools::coverMerge(m_readCovers.value(outcome.stampPath),
                                                      outcome.stamp, outcome.readFirst,
                                                      outcome.readLast));
        }
        completeCall(call, outcome.output, outcome.feed, elapsedMs, outcome.ok, undo);
        runNextCall();
    });

    // Свой пул агента, а не глобальный: долгий search_text не отнимает потоки
    // у остального приложения и не встаёт в очередь за чужими задачами.
    watcher->setFuture(QtConcurrent::run(m_agentPool, runFileTool, context, name, arguments));
}

// Пустая строка — команду запускать можно, иначе причина отказа. Отказ уходит
// модели текстом: она поправит вызов, а пользователь увидит, почему нельзя.
QString ChatController::commandRefusal(const QString &command, bool trusted) const
{
    const QString trimmed = command.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("пустая команда");
    // trusted — команда собрана инструментом (git_diff), а не моделью: запрет
    // «Спрашивать» существует потому, что run_command исполняет чужой текст,
    // а у git_diff текст свой и фиксированный. Иначе инструмент был бы
    // объявлен доступным в этом режиме и всегда отказывал. Режим подтверждения
    // сюда доходит уже разрешённым на конкретный вызов (см. runNextCall).
    if (!trusted && m_settings.access == QLatin1String("ask"))
        return QStringLiteral("запуск команд запрещён: доступ «Спрашивать». "
                              "Предложи команду текстом.");
    // Повышение прав — единственная проверка, которая не про политику доступа,
    // а про безопасность машины: sudo в неинтерактивном процессе всё равно
    // повиснет на запросе пароля.
    static const QRegularExpression elevated(
        QStringLiteral("(^|[\\s;&|])(sudo|su|doas|pkexec)([\\s;&|]|$)"));
    if (elevated.match(trimmed).hasMatch())
        return QStringLiteral("команды с повышением прав (sudo/su/doas/pkexec) агент не "
                              "выполняет: покажи её текстом, пользователь запустит сам");
    return {};
}

void ChatController::startCommand(const QString &command, const QJsonObject &call, int timeoutMs,
                                  bool trusted)
{
    const QString refusal = commandRefusal(command, trusted);
    if (!refusal.isEmpty()) {
        qInfo("[INFO] COMMAND refused: %s", qUtf8Printable(refusal.left(60)));
        completeCallAsync(call, refusal, 0, false);
        return;
    }

    m_commandCall = call;
    m_commandText = command;
    m_commandOutput.clear();
    m_commandTruncated = false;
    m_commandTimedOut = false;
    m_commandTimeoutMs = timeoutMs;

    m_command = new QProcess(this);
    m_commandPid = 0;
    m_command->setWorkingDirectory(m_projectRoot);
    m_command->setProcessEnvironment(commandEnvironment());
    // stdout и stderr в один поток: модели важен порядок, а не канал.
    m_command->setProcessChannelMode(QProcess::MergedChannels);
#ifdef Q_OS_UNIX
    // Своя группа процессов: «стоп» и таймаут убивают и потомков — make → gcc
    // не должны доживать до конца сборки после того, как пользователь ушёл.
    m_command->setChildProcessModifier([] { ::setsid(); });
    // pid — он же pgid: setsid сделал ребёнка лидером группы, и kill(-pid)
    // гасит именно её (см. abortCommand).
    connect(m_command, &QProcess::started, this, [this] {
        if (m_command)
            m_commandPid = qint64(m_command->processId());
    });
#endif
    connect(m_command, &QProcess::readyRead, this, &ChatController::drainCommand);
    connect(m_command, &QProcess::finished, this,
            [this](int exitCode, QProcess::ExitStatus status) {
                // Вывод после finished дочитываем: хвост мог прийти вместе с ним.
                drainCommand();
                finishCommand(exitCode, status == QProcess::CrashExit, QString());
            });
    connect(m_command, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || !m_command)
            return;
        const QString reason = m_command->errorString();
        finishCommand(-1, false, reason);
    });

    if (!m_commandTimeout) {
        m_commandTimeout = new QTimer(this);
        m_commandTimeout->setSingleShot(true);
        connect(m_commandTimeout, &QTimer::timeout, this, [this] {
            if (!m_command)
                return;
            qInfo("[INFO] COMMAND timeout %dms", m_commandTimeoutMs);
            // Гасим процесс и закрываем вызов сами: после SIGKILL группе
            // finished может уже не прийти, а карточка с «таймаут» нужна.
            abortCommand();
            finishCommand(-1, true, QString());
        });
    }
    m_commandTimeout->start(timeoutMs);
    m_command->start(shellProgram(), shellArguments(command));
}

// Чтение порциями: `yes` или `cat` мегабайтного лога не должны съесть память.
// Потолок — kMaxCommandBytes, о срезе честно пишем в карточке.
void ChatController::drainCommand()
{
    if (!m_command)
        return;
    m_commandOutput += m_command->readAllStandardOutput();
    if (m_commandOutput.size() <= kMaxCommandBytes)
        return;
    m_commandOutput.truncate(kMaxCommandBytes);
    m_commandTruncated = true;
}

void ChatController::finishCommand(int exitCode, bool timedOut, const QString &startError)
{
    if (m_commandTimeout)
        m_commandTimeout->stop();
    if (m_command) {
        QProcess *process = m_command;
        m_command = nullptr;
        m_commandPid = 0;
        process->disconnect(this);
        process->deleteLater();
    }

    const QJsonObject call = m_commandCall;
    m_commandCall = QJsonObject();
    const int elapsedMs = int(m_toolClock.elapsed());

    QString output = QString::fromUtf8(m_commandOutput);
    if (m_commandTruncated)
        output += QStringLiteral("\n… вывод обрезан");
    if (!startError.isEmpty())
        output = QStringLiteral("не запустилось: %1").arg(startError);
    else if (timedOut)
        output = QStringLiteral("таймаут %1 с").arg(qMax(1, m_commandTimeoutMs / 1000));

    const bool ok = startError.isEmpty() && !timedOut && exitCode == 0;
    qInfo("[INFO] COMMAND exit=%d ok=%d %dms", exitCode, int(ok), elapsedMs);
    // Команда могла создать, удалить или переименовать файлы (git checkout,
    // генераторы, сборка) — индекс search_text обязан это заметить.
    ProjectIndex::invalidate(m_projectRoot);
    completeCallAsync(call, output, elapsedMs, ok);
}

// Убивает команду вместе с её группой процессов (таймаут, «стоп», новый ход).
void ChatController::abortCommand()
{
    if (m_commandTimeout)
        m_commandTimeout->stop();
    if (!m_command)
        return;
    QProcess *process = m_command;
    m_command = nullptr;
    process->disconnect(this);
#ifdef Q_OS_UNIX
    // Группа целиком: setsid сделал sh её лидером, поэтому -pid — это и есть
    // make со всеми его gcc. Одиночный kill() гасил только sh, а потомки
    // продолжали сборку после «стоп».
    if (m_commandPid > 0)
        ::kill(-pid_t(m_commandPid), SIGKILL);
#endif
    m_commandPid = 0;
    process->kill();
    process->deleteLater();
}
