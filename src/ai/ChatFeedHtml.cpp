#include "ai/ChatFeedHtml.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVariantMap>

namespace {

// Роли приходят из модели как «номер → имя», а искать их удобнее по имени:
// строк ленты много, и на каждой роль спрашивается по три-четыре раза.
QHash<QByteArray, int> invertedRoles(const QAbstractItemModel *model)
{
    QHash<QByteArray, int> out;
    if (!model)
        return out;
    const QHash<int, QByteArray> names = model->roleNames();
    for (auto it = names.cbegin(); it != names.cend(); ++it)
        out.insert(it.value(), it.key());
    return out;
}

// Экранирование одно на всю разметку: html блоков уже собран Markdown.cpp и
// приходит готовым, а текст, имена инструментов, пути и подписи кнопок —
// данные, и тегом стать не должны.
QString esc(const QString &text)
{
    return text.toHtmlEscaped();
}

// Тот же вид, что у ChatPanel::formatMs: до секунды — миллисекунды, дальше —
// секунды с одним знаком и запятой.
QString msText(int ms)
{
    if (ms <= 0)
        return QString();
    if (ms < 1000)
        return QString::number(ms) + QStringLiteral(" мс");
    return QString::number(ms / 1000.0, 'f', 1).replace(QLatin1Char('.'), QLatin1Char(',')) +
           QStringLiteral(" с");
}

QString attr(const QString &name, const QString &value)
{
    return QStringLiteral(" ") + name + QStringLiteral("=\"") + esc(value) + QStringLiteral("\"");
}

// Кнопка-действие: мост (ChatWebFeed.qml) ловит клик по data-act и зовёт
// метод контроллера. row — номер строки контроллера (sourceRow), не модели:
// лента перевёрнута и группируется, а контроллер адресует записи по своим.
QString actButton(const QString &act, int row, const QString &inner,
                  const QString &extraClass = QString(), const QString &data = QString())
{
    QString out = QStringLiteral("<button class=\"act");
    if (!extraClass.isEmpty())
        out += QLatin1Char(' ') + extraClass;
    out += QStringLiteral("\" data-act=\"") + act + QStringLiteral("\" data-row=\"") +
           QString::number(row) + QLatin1Char('"');
    if (!data.isEmpty())
        out += data;
    out += QLatin1Char('>') + inner + QStringLiteral("</button>");
    return out;
}

// Дифф приходит строками «+ добавлено / - удалено / @@ хунк». Красим построчно:
// в моноширинном блоке цвет читается быстрее, чем значок в начале строки.
QString diffHtml(const QString &diff)
{
    QString out;
    const QStringList lines = diff.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString cls = line.startsWith(QLatin1Char('+'))      ? QStringLiteral("add")
                            : line.startsWith(QLatin1Char('-'))    ? QStringLiteral("del")
                            : line.startsWith(QLatin1String("@@")) ? QStringLiteral("hunk")
                                                                   : QStringLiteral("ctx");
        out += QStringLiteral("<span class=\"d-") + cls + QStringLiteral("\">") + esc(line) +
               QStringLiteral("</span>\n");
    }
    return out;
}

} // namespace

ChatFeedHtml::ChatFeedHtml(QObject *parent) : QObject(parent)
{
    // Токены ответа приходят чаще, чем нужно перерисовывать страницу: копим их
    // и отдаём одним пакетом. Задержка на глаз не видна, а сборка строк за тик
    // — одна, а не тридцать.
    m_timer.setSingleShot(true);
    m_timer.setInterval(33);
    connect(&m_timer, &QTimer::timeout, this, &ChatFeedHtml::flush);
}

void ChatFeedHtml::setSource(QAbstractItemModel *source)
{
    if (m_source == source)
        return;
    if (m_source)
        m_source->disconnect(this);
    m_source = source;
    if (m_source) {
        connect(m_source, &QAbstractItemModel::rowsInserted, this, [this] { schedule(); });
        connect(m_source, &QAbstractItemModel::rowsRemoved, this, [this] { schedule(); });
        connect(m_source, &QAbstractItemModel::modelReset, this, [this] { schedule(); });
        connect(m_source, &QAbstractItemModel::dataChanged, this, [this] { schedule(); });
        connect(m_source, &QAbstractItemModel::layoutChanged, this, [this] { schedule(); });
    }
    emit sourceChanged();
    schedule();
}

void ChatFeedHtml::setDensity(const QString &density)
{
    if (m_density == density)
        return;
    m_density = density;
    emit densityChanged();
}

void ChatFeedHtml::schedule()
{
    if (!m_source)
        return;
    if (!m_timer.isActive())
        m_timer.start();
}

void ChatFeedHtml::pageReloaded()
{
    // Документ собирался раньше, чем страница догрузилась: строки, приехавшие
    // за время загрузки, в него не попали, а их sync страница не слышала.
    // Поэтому «показано ничего» — и следующий flush пришлёт всё разом.
    m_sent.clear();
    m_order.clear();
    flush();
}

QVariant ChatFeedHtml::role(const QModelIndex &index, const QHash<QByteArray, int> &roles,
                            const char *name)
{
    const int id = roles.value(QByteArray(name), -1);
    if (id < 0)
        return QVariant();
    return index.data(id);
}

QString ChatFeedHtml::rowId(const QModelIndex &index, const QHash<QByteArray, int> &roles) const
{
    return QStringLiteral("r") + QString::number(role(index, roles, "sourceRow").toInt());
}

// Подпись содержимого строки: дешёвая (без сборки html) сводка того, что
// видно на странице. Совпала — пересобирать разметку не надо. Блоки ответа
// уже посчитаны моделью (ChatController держит их в записи), поэтому в подписи
// только их число: текст абзаца меняется каждый токен и ловится хешем текста.
QString ChatFeedHtml::rowSignature(const QModelIndex &index,
                                   const QHash<QByteArray, int> &roles) const
{
    const QString kind = role(index, roles, "kind").toString();
    const QString text = role(index, roles, "text").toString();
    QString sig = kind + QLatin1Char('|') + QString::number(text.size()) + QLatin1Char(':') +
                  QString::number(qHash(text, 0));
    sig += QLatin1Char('|') + QString::number(role(index, roles, "pending").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "truncated").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "blocks").toList().size());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "attachments").toList().size());

    if (kind == QLatin1String("prompt")) {
        sig += QLatin1Char('|') + role(index, roles, "promptAnswer").toString();
        sig += QLatin1Char('|') + QString::number(role(index, roles, "promptAnswered").toBool());
        sig += QLatin1Char('|') + QString::number(role(index, roles, "promptApproval").toBool());
        sig += QLatin1Char('|') + QString::number(role(index, roles, "promptCountdown").toInt());
        sig +=
            QLatin1Char('|') + QString::number(role(index, roles, "promptOptions").toList().size());
        return sig;
    }

    // Шаг рисуется лестницей ступеней (роль stepModel), поэтому в подписи —
    // подписи всех его строк.
    if (kind == QLatin1String("tool") || kind == QLatin1String("thinking")) {
        if (QAbstractItemModel *step = qobject_cast<QAbstractItemModel *>(
                role(index, roles, "stepModel").value<QObject *>())) {
            const QHash<QByteArray, int> stepRoles = invertedRoles(step);
            sig += QLatin1Char('#') + QString::number(step->rowCount());
            sig += QLatin1Char('|') + QString::number(role(index, roles, "stepQuiet").toBool());
            for (int row = 0; row < step->rowCount(); ++row)
                sig += QLatin1Char(';') + rowSignature(step->index(row, 0), stepRoles);
            return sig;
        }
    }

    // Карточка вызова: шапка, раскрытость, дифф и цели — всё, что рисуется.
    const QString diff = role(index, roles, "toolDiff").toString();
    sig += QLatin1Char('|') + role(index, roles, "toolName").toString();
    sig += QLatin1Char('|') + role(index, roles, "toolSummary").toString();
    sig += QLatin1Char('|') + QString::number(role(index, roles, "toolMs").toInt());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "toolOk").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "toolExpanded").toBool());
    sig += QLatin1Char('|') + role(index, roles, "toolUndo").toString();
    sig += QLatin1Char('|') + QString::number(diff.size()) + QLatin1Char(':') +
           QString::number(qHash(diff, 0));
    sig += QLatin1Char('|') + QString::number(role(index, roles, "toolTargets").toList().size());
    const QString thinking = role(index, roles, "thinking").toString();
    sig += QLatin1Char('|') + QString::number(thinking.size()) + QLatin1Char(':') +
           QString::number(qHash(thinking, 0));
    sig += QLatin1Char('|') + QString::number(role(index, roles, "thinkingMs").toInt());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "thinkingExpanded").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "groupSize").toInt());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "groupFirst").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "groupExpanded").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "groupOk").toBool());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "groupMs").toInt());
    sig += QLatin1Char('|') + QString::number(role(index, roles, "groupPending").toBool());
    return sig;
}

QString ChatFeedHtml::attachmentsHtml(const QVariantList &chips) const
{
    if (chips.isEmpty())
        return QString();
    QString out = QStringLiteral("<div class=\"chips\">");
    for (const QVariant &value : chips) {
        const QVariantMap chip = value.toMap();
        const QString label = chip.value(QStringLiteral("label")).toString();
        const QString url = chip.value(QStringLiteral("previewUrl")).toString();
        if (url.isEmpty()) {
            out += QStringLiteral("<span class=\"chip\">") + esc(label) + QStringLiteral("</span>");
            continue;
        }
        // Картинка открывается превью панели: сама страница файлов не читает,
        // поэтому кнопка несёт готовый url, а не путь.
        out += actButton(QStringLiteral("preview"), 0, esc(label), QStringLiteral("chip"),
                         attr(QStringLiteral("data-url"), url));
    }
    out += QStringLiteral("</div>");
    return out;
}

QString ChatFeedHtml::blocksHtml(const QVariantList &blocks) const
{
    QString out;
    for (const QVariant &value : blocks) {
        const QVariantMap block = value.toMap();
        const QString kind = block.value(QStringLiteral("kind")).toString();
        const QString html = block.value(QStringLiteral("html")).toString();

        if (kind == QLatin1String("text")) {
            out += QStringLiteral("<p class=\"p\">") + html + QStringLiteral("</p>");
        } else if (kind == QLatin1String("heading")) {
            const int level = qBound(1, block.value(QStringLiteral("level")).toInt(), 6);
            out += QStringLiteral("<h%1 class=\"h\">%2</h%1>").arg(level).arg(html);
        } else if (kind == QLatin1String("quote")) {
            out += QStringLiteral("<blockquote class=\"quote\">") + html +
                   QStringLiteral("</blockquote>");
        } else if (kind == QLatin1String("rule")) {
            out += QStringLiteral("<hr class=\"rule\">");
        } else if (kind == QLatin1String("code")) {
            const QString lang = block.value(QStringLiteral("lang")).toString();
            out += QStringLiteral("<div class=\"code\">");
            if (!lang.isEmpty())
                out +=
                    QStringLiteral("<span class=\"lang\">") + esc(lang) + QStringLiteral("</span>");
            out +=
                QStringLiteral("<button class=\"act copy\" data-act=\"copy\">копировать</button>");
            out += QStringLiteral("<pre>") + html + QStringLiteral("</pre></div>");
        } else if (kind == QLatin1String("item")) {
            const int depth = block.value(QStringLiteral("depth")).toInt();
            out += QStringLiteral("<div class=\"item\" style=\"margin-left:") +
                   QString::number(depth * 12) + QStringLiteral("px\">");
            out += QStringLiteral("<span class=\"marker\">") +
                   esc(block.value(QStringLiteral("marker")).toString()) +
                   QStringLiteral("</span>");
            out += QStringLiteral("<span class=\"it\">") + html + QStringLiteral("</span></div>");
        } else if (kind == QLatin1String("table")) {
            const QVariantList header = block.value(QStringLiteral("header")).toList();
            const QVariantList rows = block.value(QStringLiteral("rows")).toList();
            out += QStringLiteral("<div class=\"tableWrap\"><table class=\"md\">");
            if (!header.isEmpty()) {
                out += QStringLiteral("<thead><tr>");
                for (const QVariant &cell : header)
                    out += QStringLiteral("<th>") + cell.toString() + QStringLiteral("</th>");
                out += QStringLiteral("</tr></thead>");
            }
            out += QStringLiteral("<tbody>");
            for (const QVariant &rowValue : rows) {
                out += QStringLiteral("<tr>");
                for (const QVariant &cell : rowValue.toList())
                    out += QStringLiteral("<td>") + cell.toString() + QStringLiteral("</td>");
                out += QStringLiteral("</tr>");
            }
            out += QStringLiteral("</tbody></table></div>");
        }
    }
    return out;
}

// Карточка вопроса агента: текст, готовые варианты, ответ или «ждёт ответа».
QString ChatFeedHtml::promptHtml(const QModelIndex &index,
                                 const QHash<QByteArray, int> &roles) const
{
    const QString question = role(index, roles, "text").toString();
    const QStringList options = role(index, roles, "promptOptions").toStringList();
    const bool answered = role(index, roles, "promptAnswered").toBool();
    const QString answer = role(index, roles, "promptAnswer").toString();
    const bool approval = role(index, roles, "promptApproval").toBool();
    const int countdown = role(index, roles, "promptCountdown").toInt();
    const int row = role(index, roles, "sourceRow").toInt();

    QString out = QStringLiteral("<div class=\"card prompt");
    if (answered)
        out += QStringLiteral(" answered");
    out += QStringLiteral("\"><div class=\"cardHead\"><span class=\"title\">Вопрос</span>");
    if (countdown > 0 && !answered)
        out += QStringLiteral("<span class=\"meta\">") + QString::number(countdown) +
               QStringLiteral(" с</span>");
    out += QStringLiteral("</div><div class=\"cardBody\"><p class=\"p\">") + esc(question) +
           QStringLiteral("</p>");
    if (answered) {
        out += QStringLiteral("<p class=\"line\">→ ") +
               esc(answer.isEmpty() ? QStringLiteral("без ответа") : answer) +
               QStringLiteral("</p>");
    } else if (!options.isEmpty()) {
        out += QStringLiteral("<div class=\"options\">");
        for (const QString &option : options)
            out += actButton(QStringLiteral("answer"), row, esc(option), QStringLiteral("option"),
                             attr(QStringLiteral("data-value"), option));
        out += QStringLiteral("</div>");
    } else {
        out += QStringLiteral("<p class=\"line\">Ответьте в поле ввода.</p>");
    }
    if (approval && !answered)
        out += QStringLiteral("<p class=\"line\">Нужно подтверждение.</p>");
    out += QStringLiteral("</div></div>");
    return out;
}

// Одна ступень шага: карточка размышлений, карточка вызова или сводка группы.
QString ChatFeedHtml::stepRowHtml(const QModelIndex &index,
                                  const QHash<QByteArray, int> &roles) const
{
    const QString kind = role(index, roles, "kind").toString();
    const int row = role(index, roles, "sourceRow").toInt();
    const int groupSize = role(index, roles, "groupSize").toInt();
    const bool groupFirst = role(index, roles, "groupFirst").toBool();
    const bool groupExpanded = role(index, roles, "groupExpanded").toBool();
    const bool groupOk = role(index, roles, "groupOk").toBool();
    const int groupMs = role(index, roles, "groupMs").toInt();
    const bool groupPending = role(index, roles, "groupPending").toBool();

    // Группа вызовов (TASKS.md, P6): подряд идущие вызовы — одна сводка,
    // раскрытая показывает под собой свои карточки.
    if (groupSize > 1) {
        if (!groupFirst)
            return QString(); // остальных членов группы рисует голова
        // Номера строк всей группы: поиск по переписке находит совпадение
        // в любой из них, а карточка одна — обводка ляжет на неё.
        QString srcRows = QString::number(row);
        const int groupKey = role(index, roles, "groupKey").toInt();
        for (int i = index.row() + 1; i < index.model()->rowCount(); ++i) {
            const QModelIndex sibling = index.model()->index(i, 0);
            if (role(sibling, roles, "groupKey").toInt() != groupKey)
                break;
            srcRows +=
                QLatin1Char(' ') + QString::number(role(sibling, roles, "sourceRow").toInt());
        }
        QString out = QStringLiteral("<div class=\"group\"><div class=\"card groupCard");
        if (groupExpanded)
            out += QStringLiteral(" expanded");
        out += QStringLiteral("\" data-src=\"") + srcRows + QStringLiteral("\">");
        QString head = QStringLiteral("<span class=\"chevron\"></span><span class=\"status");
        if (groupPending)
            head += QStringLiteral(" pending");
        else if (!groupOk)
            head += QStringLiteral(" fail");
        head += QStringLiteral("\"></span><span class=\"name\">") + QString::number(groupSize) +
                QStringLiteral(" вызовов</span><span class=\"meta\">") + esc(msText(groupMs)) +
                QStringLiteral("</span>");
        out += actButton(QStringLiteral("group"), row, head, QStringLiteral("head"));
        out += QStringLiteral("</div>");
        if (groupExpanded) {
            // Члены группы — соседние строки шага с тем же ключом: ключ и есть
            // sourceRow головы (ChatFeedModel::GroupKeyRole).
            const QAbstractItemModel *model = index.model();
            out += QStringLiteral("<div class=\"groupBody\">");
            for (int i = index.row() + 1; i < model->rowCount(); ++i) {
                const QModelIndex sibling = model->index(i, 0);
                if (role(sibling, roles, "groupKey").toInt() != groupKey)
                    break;
                out += stepRowHtml(sibling, roles);
            }
            out += QStringLiteral("</div>");
        }
        out += QStringLiteral("</div>");
        return out;
    }

    if (kind == QLatin1String("thinking")) {
        const bool expanded = role(index, roles, "thinkingExpanded").toBool();
        QString out = QStringLiteral("<div class=\"card thinkCard");
        if (expanded)
            out += QStringLiteral(" expanded");
        out += QStringLiteral("\" data-src=\"") + QString::number(row) + QStringLiteral("\">");
        QString head = QStringLiteral("<span class=\"chevron\"></span>"
                                      "<span class=\"name\">Размышления</span>");
        const QString ms = msText(role(index, roles, "thinkingMs").toInt());
        if (!ms.isEmpty())
            head += QStringLiteral("<span class=\"meta\">") + esc(ms) + QStringLiteral("</span>");
        out += actButton(QStringLiteral("thinking"), row, head, QStringLiteral("head"));
        if (expanded) {
            const QString thinking = role(index, roles, "thinking").toString();
            out += QStringLiteral("<div class=\"cardBody\"><pre class=\"think\">") + esc(thinking) +
                   QStringLiteral("</pre></div>");
        }
        out += QStringLiteral("</div>");
        return out;
    }

    // Карточка вызова инструмента.
    const bool expanded = role(index, roles, "toolExpanded").toBool();
    const bool ok = role(index, roles, "toolOk").toBool();
    const bool pending = role(index, roles, "pending").toBool();
    const QString name = role(index, roles, "toolName").toString();
    const QString summary = role(index, roles, "toolSummary").toString();
    const QString undo = role(index, roles, "toolUndo").toString();
    const QString diff = role(index, roles, "toolDiff").toString();
    const QVariantList targets = role(index, roles, "toolTargets").toList();

    QString out = QStringLiteral("<div class=\"card toolCard");
    if (expanded)
        out += QStringLiteral(" expanded");
    out += QStringLiteral("\" data-src=\"") + QString::number(row) + QStringLiteral("\">");
    QString head = QStringLiteral("<span class=\"chevron\"></span><span class=\"status");
    if (pending)
        head += QStringLiteral(" pending");
    else if (!ok)
        head += QStringLiteral(" fail");
    head += QStringLiteral("\"></span><span class=\"name\">") +
            esc(name.isEmpty() ? QStringLiteral("инструмент") : name) + QStringLiteral("</span>");
    if (!summary.isEmpty())
        head +=
            QStringLiteral("<span class=\"summary\">") + esc(summary) + QStringLiteral("</span>");
    const QString ms = msText(role(index, roles, "toolMs").toInt());
    if (!ms.isEmpty())
        head += QStringLiteral("<span class=\"meta\">") + esc(ms) + QStringLiteral("</span>");
    out += actButton(QStringLiteral("tool"), row, head, QStringLiteral("head"));

    if (expanded) {
        out += QStringLiteral("<div class=\"cardBody\">");
        const QString text = role(index, roles, "text").toString();
        const QVariantList blocks = role(index, roles, "blocks").toList();
        if (!blocks.isEmpty())
            out += QStringLiteral("<div class=\"mdBody\">") + blocksHtml(blocks) +
                   QStringLiteral("</div>");
        else if (!text.isEmpty())
            out += QStringLiteral("<pre class=\"out\">") + esc(text) + QStringLiteral("</pre>");
        if (!diff.isEmpty())
            out +=
                QStringLiteral("<pre class=\"diff\">") + diffHtml(diff) + QStringLiteral("</pre>");
        if (!targets.isEmpty()) {
            out += QStringLiteral("<div class=\"targets\">");
            for (const QVariant &value : targets) {
                const QVariantMap target = value.toMap();
                const QString path = target.value(QStringLiteral("path")).toString();
                const QString label = target.value(QStringLiteral("label")).toString();
                const int line = target.value(QStringLiteral("line")).toInt();
                out += actButton(QStringLiteral("open"), row, esc(label), QStringLiteral("target"),
                                 attr(QStringLiteral("data-path"), path) +
                                     attr(QStringLiteral("data-line"), QString::number(line)));
            }
            out += QStringLiteral("</div>");
        }
        if (!undo.isEmpty()) {
            out += QStringLiteral("<div class=\"actions\">");
            out += actButton(QStringLiteral("accept"), row, QStringLiteral("Оставить"),
                             QStringLiteral("pill"));
            out += actButton(QStringLiteral("revert"), row, QStringLiteral("Вернуть как было"),
                             QStringLiteral("pill danger"));
            out += QStringLiteral("</div>");
        }
        out += QStringLiteral("</div>");
    }
    out += QStringLiteral("</div>");
    return out;
}

// Строка-шаг: у ChatFeedModel подряд идущие вызовы и размышления свёрнуты в
// одну строку с прокси-моделью ступеней (роль stepModel).
QString ChatFeedHtml::stepHtml(QAbstractItemModel *step) const
{
    const QHash<QByteArray, int> roles = invertedRoles(step);
    QString out = QStringLiteral("<div class=\"step\">");
    for (int row = 0; row < step->rowCount(); ++row)
        out += stepRowHtml(step->index(row, 0), roles);
    out += QStringLiteral("</div>");
    return out;
}

QString ChatFeedHtml::rowHtml(const QModelIndex &index, const QHash<QByteArray, int> &roles) const
{
    // Шаг (лестница вызовов и размышлений) — это строки вида tool/thinking:
    // ступени лежат в отдельной прокси-модели (роль stepModel). У всех прочих
    // строк роль stepModel тоже есть — в ней та же запись одна, — поэтому
    // смотрим сперва на вид.
    const QString kind = role(index, roles, "kind").toString();
    if (kind == QLatin1String("tool") || kind == QLatin1String("thinking")) {
        if (QAbstractItemModel *step = qobject_cast<QAbstractItemModel *>(
                role(index, roles, "stepModel").value<QObject *>()))
            return stepHtml(step);
    }
    if (kind == QLatin1String("prompt"))
        return promptHtml(index, roles);

    const int row = role(index, roles, "sourceRow").toInt();
    const QString text = role(index, roles, "text").toString();
    const QVariantList blocks = role(index, roles, "blocks").toList();
    const QVariantList chips = role(index, roles, "attachments").toList();
    const bool pending = role(index, roles, "pending").toBool();
    const bool truncated = role(index, roles, "truncated").toBool();

    QString body;
    if (!blocks.isEmpty())
        body = blocksHtml(blocks);
    else if (!text.isEmpty())
        body = QStringLiteral("<p class=\"p\">") +
               esc(text).replace(QLatin1Char('\n'), QStringLiteral("<br>")) +
               QStringLiteral("</p>");

    if (kind == QLatin1String("user")) {
        // Свой вопрос — облачко у правого края (Theme.chatBubble).
        QString out = QStringLiteral("<div class=\"wrap own\"><div class=\"bubble\">") + body +
                      attachmentsHtml(chips) + QStringLiteral("</div>");
        // Строка действий под пузырём (QuestionActions): копировать, править,
        // ещё раз — те же три, что были у делегата.
        out += QStringLiteral("<div class=\"actions\">");
        out += actButton(QStringLiteral("copyQuestion"), row, QStringLiteral("копировать"));
        out += actButton(QStringLiteral("edit"), row, QStringLiteral("править"));
        out += actButton(QStringLiteral("retry"), row, QStringLiteral("ещё раз"));
        out += QStringLiteral("</div></div>");
        return out;
    }

    QString cls;
    if (kind == QLatin1String("notice"))
        cls = QStringLiteral(" line");
    else if (kind == QLatin1String("error"))
        cls = QStringLiteral(" line error");
    else if (kind == QLatin1String("usage"))
        cls = QStringLiteral(" line usage");

    QString out = QStringLiteral("<div class=\"wrap\"><div class=\"body") + cls +
                  QStringLiteral("\">") + body + attachmentsHtml(chips);
    if (kind == QLatin1String("assistant") && pending)
        out += QStringLiteral("<span class=\"cursor\"></span>");
    if (kind == QLatin1String("assistant") && truncated)
        out += actButton(QStringLiteral("continue"), row, QStringLiteral("продолжить"),
                         QStringLiteral("more"));
    // Копирование готового ответа — тем же действием, что было в пилюле
    // действий под ответом (FeedAnswerRow).
    if (kind == QLatin1String("assistant") && !body.isEmpty())
        out += QStringLiteral("<div class=\"actions\">") +
               actButton(QStringLiteral("copyAnswer"), row, QStringLiteral("копировать")) +
               QStringLiteral("</div>");
    out += QStringLiteral("</div></div>");
    return out;
}

QString ChatFeedHtml::document()
{
    // Кэш разметки (m_html/m_signature) и то, что уже показано странице
    // (m_sent), ведёт flush: документ собирается по свежим данным, а после
    // загрузки страница просит всё заново через pageReloaded.
    const QHash<QByteArray, int> roles = invertedRoles(m_source);
    QString rows;

    if (m_source) {
        const int count = m_source->rowCount();
        for (int row = 0; row < count; ++row) {
            const QModelIndex index = m_source->index(row, 0);
            const QString id = rowId(index, roles);
            const QString html = rowHtml(index, roles);
            // Страница показывает свежее снизу, хотя модель отдаёт свежее
            // сверху: порядок разворачивается здесь, чтобы DOM совпадал с
            // чтением глазами и прокрутка оставалась обычной.
            QString cls = QStringLiteral("row row-") + role(index, roles, "kind").toString();
            if (role(index, roles, "stepQuiet").toBool())
                cls += QStringLiteral(" quiet");
            rows.prepend(QStringLiteral("<div class=\"") + cls + QStringLiteral("\" data-id=\"") +
                         esc(id) + QStringLiteral("\">") + html + QStringLiteral("</div>"));
        }
    }

    QString doc;
    doc += QStringLiteral("<!doctype html><html><head><meta charset=\"utf-8\">");
    doc += QStringLiteral("<meta name=\"color-scheme\" content=\"dark\">");
    doc += QStringLiteral("<style>") + pageCss() + QStringLiteral("</style></head>");
    doc += QStringLiteral("<body class=\"density-") + esc(m_density) + QStringLiteral("\">");
    doc += QStringLiteral("<div id=\"feed\">") + rows + QStringLiteral("</div>");
    doc += QStringLiteral("<script>") + pageJs() + QStringLiteral("</script>");
    doc += QStringLiteral("</body></html>");
    // CHUI_DEBUG_FEED_HTML=/путь — сбросить документ в файл: разметка живёт в
    // WebEngine, и в дереве QML её не посмотреть (как CHUI_DEBUG_* в main.cpp).
    const QString dumpPath = qEnvironmentVariable("CHUI_DEBUG_FEED_HTML");
    if (!dumpPath.isEmpty()) {
        QFile file(dumpPath);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            file.write(doc.toUtf8());
    }
    return doc;
}

void ChatFeedHtml::flush()
{
    if (!m_source)
        return;

    const QHash<QByteArray, int> roles = invertedRoles(m_source);
    QVector<QString> order;
    QHash<QString, QString> html;
    QHash<QString, QString> signature;
    QVariantList changed;

    const int count = m_source->rowCount();
    order.reserve(count);
    for (int row = 0; row < count; ++row) {
        const QModelIndex index = m_source->index(row, 0);
        const QString id = rowId(index, roles);
        const QString sig = rowSignature(index, roles);
        order.append(id);
        QString built;
        if (m_signature.value(id) == sig && m_html.contains(id)) {
            // Строка не менялась — разметку не пересобираем.
            built = m_html.value(id);
        } else {
            built = rowHtml(index, roles);
        }
        html.insert(id, built);
        signature.insert(id, sig);
        // На страницу уходит только то, чего она ещё не видела: сравниваем
        // не с кэшем сборки, а с тем, что реально доехало (m_sent).
        if (m_sent.value(id) != built) {
            QVariantMap item;
            item.insert(QStringLiteral("id"), id);
            item.insert(QStringLiteral("kind"), role(index, roles, "kind").toString());
            item.insert(QStringLiteral("quiet"), role(index, roles, "stepQuiet").toBool());
            item.insert(QStringLiteral("html"), built);
            changed.append(item);
        }
    }

    QStringList removed;
    for (auto it = m_sent.constBegin(); it != m_sent.constEnd(); ++it) {
        if (!html.contains(it.key()))
            removed.append(it.key());
    }
    // Порядок строк тоже меняется (новый шаг сверху, смена треда) — тогда
    // странице нужен весь список id, даже если разметка строк прежняя.
    const bool orderChanged = (order != m_order);
    m_html = html;
    m_signature = signature;
    // Что теперь показывает страница — по этому и считаем отличия дальше.
    m_sent = html;
    m_order = order;
    if (changed.isEmpty() && removed.isEmpty() && !orderChanged)
        return;

    QVariantList ids;
    ids.reserve(order.size());
    for (const QString &id : order)
        ids.append(id);

    emit sync(ids, changed, removed);
}

QString ChatFeedHtml::pageCss()
{
    return QStringLiteral(R"CSS(
:root {
    --bg: #1e1e1e;
    --fg: #d4d4d4;
    --dim: #9d9d9d;
    --faint: #8a8a8a;
    --bubble: #3a3a3f;
    --card: #232326;
    --popup: #2d2d30;
    --border: #383838;
    --code: #1b1b1d;
    --accent: #4a9eff;
    --ok: #7fd18b;
    --warn: #d29922;
    --err: #f48771;
    --errFill: #2a1719;
    --gap: 8px;
}
* { box-sizing: border-box; }
html, body { margin: 0; padding: 0; background: var(--bg); color: var(--fg); }
/* Полоса прокрутки зарезервирована, прокруткой управляем сами: без этого
   появление и исчезновение полосы на 10 px меняло ширину текста, строки
   перекомпоновывались, а высота снова менялась — правый край ленты дрожал
   на каждом шаге перетаскивания ручки панели. overflow-anchor: none снимает
   попутную правку scrollTop самим браузером при перекомпоновке. */
html {
    overflow-y: scroll;
    scrollbar-gutter: stable;
    overflow-anchor: none;
}
body { overflow-anchor: none; }
body {
    font-family: "Inter", "Noto Sans", system-ui, sans-serif;
    font-size: 12px; line-height: 1.45;
    padding: 6px 6px 12px;
    overflow-x: hidden;
    word-wrap: break-word;
}
/* Вид ленты (ai.ini): плотная прячет служебные строки и ужимает шаг,
   подробная — раздвигает строки. */
body.density-compact { --gap: 6px; }
body.density-compact .row.row-usage,
body.density-compact .row.quiet { display: none; }
body.density-detailed { --gap: 12px; }
/* Обводка строки, к которой прыгнул поиск по переписке. */
.hit { outline: 1px solid var(--accent); outline-offset: 2px; border-radius: 8px; }
/* Свежая строка въезжает снизу и проявляется — как у прежнего делегата. */
.row.fresh { animation: freshIn 220ms ease-out both; }
@keyframes freshIn { from { opacity: 0; transform: translateY(6px); } }
::-webkit-scrollbar { width: 10px; height: 10px; }
::-webkit-scrollbar-thumb { background: #4a4a4f; border-radius: 5px; }
::-webkit-scrollbar-track { background: transparent; }

#feed { display: flex; flex-direction: column; gap: var(--gap); }
.row { display: block; }

.wrap { display: flex; flex-direction: column; align-items: flex-start; }
.wrap.own { align-items: flex-end; }
.bubble {
    background: var(--bubble); border-radius: 6px;
    padding: 6px 10px; max-width: 82%;
}
.body { width: 100%; }
.body.line { color: var(--dim); font-size: 11px; }
.body.usage { color: var(--faint); font-size: 11px; }
.body.error {
    color: var(--err); background: var(--errFill);
    border-radius: 8px; padding: 6px 10px;
}
.p { margin: 0 0 6px; }
.p:last-child { margin-bottom: 0; }
.h { margin: 8px 0 4px; font-size: 13px; font-weight: 600; }
.h:first-child { margin-top: 0; }
.quote { margin: 0 0 6px; padding: 2px 0 2px 10px; border-left: 3px solid var(--border); color: var(--dim); }
.rule { border: none; border-top: 1px solid var(--border); margin: 8px 0; }
.item { display: flex; gap: 6px; margin: 0 0 4px; }
.item .marker { color: var(--faint); flex: none; }
.item .it { flex: 1 1 auto; }

.code { position: relative; background: var(--code); border-radius: 6px; margin: 0 0 6px; }
.code .lang {
    display: block; padding: 4px 10px 0; color: var(--faint);
    font-size: 10px; text-transform: uppercase; letter-spacing: .4px;
}
.code pre, pre.out, pre.think, pre.diff {
    margin: 0; padding: 8px 10px; background: transparent;
    font-family: "JetBrains Mono", ui-monospace, monospace;
    font-size: 11.5px; line-height: 1.5; white-space: normal;
    overflow-x: auto;
}
pre.out, pre.think, pre.diff { background: var(--code); border-radius: 6px; }
pre.think, pre.out { white-space: pre-wrap; color: var(--dim); }
.code .copy { position: absolute; top: 4px; right: 6px; color: var(--faint); font-size: 10px; }

.d-add { color: var(--ok); }
.d-del { color: var(--err); }
.d-hunk { color: var(--accent); }
.d-ctx { color: var(--dim); }

.tableWrap { overflow-x: auto; margin: 0 0 6px; }
table.md { border-collapse: collapse; }
table.md th, table.md td {
    border: 1px solid var(--border); padding: 4px 8px;
    text-align: left; vertical-align: top;
}
table.md th { background: var(--popup); font-weight: 600; }

.card {
    width: 100%; background: var(--card); border: 1px solid var(--border);
    border-radius: 8px; margin: 0 0 6px; overflow: hidden;
}
.card:last-child { margin-bottom: 0; }
.act { background: none; border: none; color: inherit; font: inherit; cursor: pointer; padding: 0; }
.act.head {
    display: flex; align-items: center; gap: 8px;
    width: 100%; padding: 7px 10px; text-align: left;
}
.act.head:hover { background: rgba(255, 255, 255, .04); }
.chevron {
    flex: none; width: 0; height: 0;
    border-left: 4px solid var(--faint);
    border-top: 4px solid transparent; border-bottom: 4px solid transparent;
    transition: transform 120ms ease-out;
}
.card.expanded .chevron { transform: rotate(90deg); }
.status { flex: none; width: 7px; height: 7px; border-radius: 50%; background: var(--ok); }
.status.fail { background: var(--err); }
.status.pending { background: var(--warn); }
.name { flex: none; font-weight: 600; }
.summary {
    flex: 1 1 auto; color: var(--dim);
    overflow: hidden; text-overflow: ellipsis; white-space: nowrap;
}
.meta { flex: none; margin-left: auto; color: var(--faint); font-size: 11px; }
.cardHead { display: flex; align-items: center; gap: 8px; padding: 7px 10px 0; }
.cardBody { padding: 0 10px 10px; display: flex; flex-direction: column; gap: 6px; }
.groupBody { padding: 6px 8px 8px; display: flex; flex-direction: column; gap: 6px; }
.chips { display: flex; flex-wrap: wrap; gap: 6px; margin-top: 6px; }
.chip {
    padding: 2px 8px; border-radius: 9px; background: var(--popup);
    border: 1px solid var(--border); color: var(--dim); font-size: 11px;
}
.options { display: flex; flex-wrap: wrap; gap: 6px; }
.option, .pill, .target, .act.more {
    padding: 3px 10px; border-radius: 9px; background: var(--popup);
    border: 1px solid var(--border); color: var(--fg);
}
.option:hover, .pill:hover, .target:hover, .act.more:hover { border-color: var(--accent); }
.pill.danger { color: var(--err); }
.actions, .targets { display: flex; flex-wrap: wrap; gap: 6px; }
.act.more { align-self: flex-start; margin-top: 6px; }
.title { font-weight: 600; }
.card.answered .options { display: none; }
.cursor {
    display: inline-block; width: 6px; height: 12px; margin-left: 2px;
    background: var(--accent); animation: blink 900ms steps(2, start) infinite;
}
@keyframes blink { to { visibility: hidden; } }
)CSS");
}

QString ChatFeedHtml::pageJs()
{
    return QStringLiteral(R"JS(
(function () {
    var feed = document.getElementById('feed');
    var nodes = new Map();
    var order = [];
    var stuck = true;
    var slack = 32;
    var bridge = null;
    var reportQueued = false;
    // До какого времени scroll после смены ширины считается вёрсткой, а не
    // человеком (см. watchResize и обработчик scroll).
    var resizeGuard = 0;

    function scroller() {
        return document.scrollingElement || document.documentElement;
    }
    function distToBottom() {
        var el = scroller();
        return el.scrollHeight - el.scrollTop - el.clientHeight;
    }
    // Отчёт страницы в QML: без requestAnimationFrame — кадров под
    // offscreen может не быть вовсе, и тогда счётчик строк не доехал бы.
    function report() {
        if (!bridge || reportQueued)
            return;
        reportQueued = true;
        setTimeout(function () {
            reportQueued = false;
            if (!bridge)
                return;
            bridge.report(stuck, Math.round(scroller().scrollTop), nodes.size);
        }, 0);
    }
    function stick() {
        var el = scroller();
        el.scrollTop = el.scrollHeight;
    }
    // Ширина окна меняется, пока тянут ручку панели: страница переливает
    // текст, и низ приклеенной ленты уезжает на каждом шаге. Наблюдатель
    // зовётся после расчёта вёрстки, но до отрисовки кадра — дожать низ здесь
    // значит попасть в тот же кадр, без мигания. Второй узел — сама лента:
    // она растёт на каждой новой строке.
    function watchResize() {
        if (typeof ResizeObserver === 'undefined')
            return;
        var observer = new ResizeObserver(function () {
            // Перекомпоновка сама двигает scrollTop и шлёт scroll: это не
            // человек отлип от низа, и «прилипание» по такому событию
            // перекидывало бы ленту в конец.
            resizeGuard = Date.now() + 250;
            if (stuck)
                stick();
            report();
        });
        observer.observe(document.documentElement);
        observer.observe(feed);
    }
    function makeRow(item) {
        var el = document.createElement('div');
        el.className = 'row row-' + (item.kind || '');
        if (item.quiet)
            el.className += ' quiet';
        el.dataset.id = item.id;
        el.innerHTML = item.html || '';
        return el;
    }
    function reconcile(payload) {
        var removed = payload.removed || [];
        var rows = payload.rows || [];
        var next = payload.order || [];
        removed.forEach(function (id) {
            var node = nodes.get(id);
            if (node) { node.remove(); nodes.delete(id); }
        });
        rows.forEach(function (item) {
            var el = makeRow(item);
            var old = nodes.get(item.id);
            if (old) {
                old.replaceWith(el);
            } else {
                feed.appendChild(el);
            }
            nodes.set(item.id, el);
        });
        // Модель отдаёт свежее сверху, глазами читаем снизу вверх: в DOM
        // порядок обратный, поэтому прокрутка остаётся обычной (низ — конец).
        var want = next.slice().reverse();
        // Порядок сверяем по самому DOM: к ленте чаще всего просто дописывают
        // строку снизу, и она уже стоит на месте (см. appendChild выше).
        // Перекладывать ради неё весь документ нельзя — перенос узлов
        // сбрасывает выделение и дёргает прокрутку.
        var inOrder = feed.children.length === want.length
            && want.every(function (id, i) {
                var child = feed.children[i];
                return child && child.dataset.id === id;
            });
        if (!inOrder) {
            want.forEach(function (id) {
                var node = nodes.get(id);
                if (node)
                    feed.appendChild(node);
            });
        }
        order = want;
        if (stuck)
            stick();
        // Контент короче окна — прокрутки нет, и кадр сам не обновляется:
        // под offscreen (и на медленном софт-рендере) вставленная строка
        // оставалась невидимой до первого скролла. Пере-mount #feed будит
        // перерисовку, но годится только когда прокрутки нет: свернуть
        // документ с прокруткой — значит схлопнуть его и обнулить scrollTop,
        // то есть уехать в начало ленты вместо новых сообщений.
        var sc = scroller();
        if (sc.scrollHeight <= sc.clientHeight + 1) {
            feed.style.display = 'none';
            void feed.offsetHeight;
            feed.style.display = '';
            if (stuck)
                stick();
        }
        report();
    }

    window.chui = {
        sync: function (payload) { reconcile(payload); },
        setDensity: function (value) { document.body.className = 'density-' + value; },
        setStick: function (value) { stuck = !!value; if (stuck) stick(); report(); },
        scrollToBottom: function () { stuck = true; stick(); report(); },
        scrollToTop: function () {
            stuck = false;
            scroller().scrollTop = 0;
            report();
        },
        // Поиск по переписке: обводка строки, к которой прыгнули. Совпадение
        // может лежать в любой ступени шага (data-src), поэтому ищем и её.
        setSearchHit: function (sourceRow) {
            var marked = document.querySelectorAll('.hit');
            for (var i = 0; i < marked.length; ++i)
                marked[i].classList.remove('hit');
            var row = Number(sourceRow);
            if (!(row >= 0))
                return;
            var box = null;
            var cards = document.querySelectorAll('[data-src]');
            for (var j = 0; j < cards.length; ++j) {
                if ((' ' + cards[j].dataset.src + ' ').indexOf(' ' + row + ' ') >= 0) {
                    box = cards[j];
                    break;
                }
            }
            if (!box) {
                var node = nodes.get('r' + row);
                if (!node)
                    return;
                box = node.querySelector('.wrap') || node;
            }
            box.classList.add('hit');
            report();
        },
        // Свежая строка (дописанная в конец) въезжает снизу и проявляется.
        setFresh: function (on) {
            var marked = document.querySelectorAll('.row.fresh');
            for (var i = 0; i < marked.length; ++i)
                marked[i].classList.remove('fresh');
            if (!on)
                return;
            var rows = feed.querySelectorAll('.row');
            for (var j = rows.length - 1; j >= 0; --j) {
                if (rows[j].offsetParent === null)
                    continue;
                void rows[j].offsetWidth;
                rows[j].classList.add('fresh');
                break;
            }
        },
        // Нажатие по разметке из драйвера окна: тот же щелчок, что и у мыши.
        act: function (act, row, value) {
            var sel = '[data-act="' + act + '"]';
            if (row >= 0)
                sel += '[data-row="' + row + '"]';
            var el = document.querySelector(sel);
            if (!el)
                return false;
            if (value)
                el.dataset.value = value;
            el.click();
            return true;
        },
        scrollToRow: function (sourceRow) {
            var node = nodes.get('r' + sourceRow);
            if (node) {
                node.scrollIntoView({ block: 'center' });
                stuck = distToBottom() <= slack;
            }
            report();
        },
        // Прокрутка к строке модели (0 — свежая, она же нижняя на странице):
        // в DOM порядок обратный, поэтому индекс разворачивается. Это
        // positionViewAtIndex панели — переход к найденному сообщению.
        scrollToModelRow: function (row) {
            var node = nodes.get(order[order.length - 1 - Number(row)]);
            if (node)
                node.scrollIntoView({ block: 'center' });
            stuck = distToBottom() <= slack;
            report();
        },
        // Прокрутка на место, которое помнит панель (ListView.contentY).
        scrollTo: function (y) {
            stuck = false;
            scroller().scrollTop = Number(y) || 0;
            report();
        }
    };

    window.addEventListener('scroll', function () {
        // Пока страница переливается под новую ширину, scrollTop двигает сама
        // вёрстка: отлипшей ленте это не повод считаться прилипшей, иначе
        // после перетаскивания ручки она прыгала бы в конец переписки.
        if (!stuck && Date.now() < resizeGuard) {
            report();
            return;
        }
        stuck = distToBottom() <= slack;
        report();
    }, { passive: true });

    document.addEventListener('click', function (ev) {
        var el = ev.target.closest ? ev.target.closest('[data-act]') : null;
        if (!el || !bridge)
            return;
        ev.preventDefault();
        var act = el.dataset.act;
        var row = parseInt(el.dataset.row || '0', 10);
        switch (act) {
        case 'copy': {
            var pre = el.parentElement ? el.parentElement.querySelector('pre') : null;
            bridge.copyCode(pre ? pre.textContent : '');
            var was = el.textContent;
            el.textContent = 'скопировано';
            setTimeout(function () { el.textContent = was; }, 900);
            break;
        }
        case 'copyAnswer': {
            var body = el.closest('.wrap') ? el.closest('.wrap').querySelector('.body') : null;
            bridge.copyCode(body ? body.innerText.trim() : '');
            var label = el.textContent;
            el.textContent = 'скопировано';
            setTimeout(function () { el.textContent = label; }, 900);
            break;
        }
        case 'copyQuestion': {
            var own = el.closest('.wrap') ? el.closest('.wrap').querySelector('.bubble') : null;
            bridge.copyCode(own ? own.innerText.trim() : '');
            break;
        }
        case 'edit': bridge.editQuestion(row); break;
        case 'retry': bridge.retryQuestion(row); break;
        case 'tool': bridge.toggleTool(row); break;
        case 'thinking': bridge.toggleThinking(row); break;
        case 'group': bridge.toggleGroup(row); break;
        case 'diff': bridge.toggleDiff(row); break;
        case 'accept': bridge.acceptWrite(row); break;
        case 'revert': bridge.revertWrite(row); break;
        case 'continue': bridge.continueAnswer(row); break;
        case 'answer': bridge.answerPrompt(row, el.dataset.value || ''); break;
        case 'open': bridge.openPath(el.dataset.path || '', parseInt(el.dataset.line || '0', 10)); break;
        case 'preview': bridge.previewImage(el.dataset.url || ''); break;
        default: break;
        }
    });

    // Строки, уже нарисованные документом: страница получает их готовым
    // html, и без усыновления карта узлов осталась бы пустой до первого
    // изменения — счётчик строк и прокрутка к строке врали бы.
    function adopt() {
        nodes.clear();
        order = [];
        var list = feed.querySelectorAll('.row[data-id]');
        for (var i = 0; i < list.length; ++i) {
            var el = list[i];
            nodes.set(el.dataset.id, el);
            order.push(el.dataset.id);
        }
    }

    function connect() {
        if (typeof QWebChannel === 'undefined' || !window.qt || !qt.webChannelTransport)
            return;
        new QWebChannel(qt.webChannelTransport, function (channel) {
            bridge = channel.objects.bridge;
            adopt();
            watchResize();
            // Свежая запись — внизу: документ приходит уже со всеми строками,
            // и первым делом лента встаёт на нижнюю кромку.
            stuck = true;
            stick();
            report();
        });
    }
    if (document.readyState === 'loading')
        document.addEventListener('DOMContentLoaded', connect);
    else
        connect();
})();
)JS");
}
