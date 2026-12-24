#include "ai/BrowserTools.h"

#include "ai/WebTools.h"

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonValue>
#include <QStandardPaths>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif

namespace {
QString clip(QString text, int limit)
{
    text = text.simplified();
    if (text.size() <= limit)
        return text;
    return text.left(limit - 1) + QChar(0x2026);
}

// Программа, заданная окружением, — обычный исполняемый файл человека или
// системный (root). Ссылка на чужой файл тоже отказ: запуск идёт от нашего uid
// и с нашим профилем, а ссылку можно подложить в каталог пошире.
bool isRunnableProgram(const QString &path)
{
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile() || !info.isExecutable())
        return false;
#ifndef Q_OS_WIN
    if (info.isSymLink())
        return false;
    const uint owner = info.ownerId();
    return owner == ::geteuid() || owner == 0;
#else
    return true;
#endif
}
} // namespace

namespace BrowserTools {

int startupMs()
{
    // CHUI_BROWSER_START_MS: холодный старт Chrome под санитайзерами и на
    // медленной машине дольше штатных 25 с. Число меньше секунды и мусор —
    // не «быстрее», а опечатка: остаётся штатный таймаут.
    bool ok = false;
    const int value = qEnvironmentVariable("CHUI_BROWSER_START_MS").trimmed().toInt(&ok);
    if (!ok || value < 1000)
        return kStartupMs;
    return qMin(value, 600000);
}

QStringList actions()
{
    return {QStringLiteral("open"), QStringLiteral("snapshot"), QStringLiteral("click"),
            QStringLiteral("type"), QStringLiteral("read"),     QStringLiteral("close")};
}

QString checkAction(const QString &action)
{
    const QString value = action.trimmed().toLower();
    if (value.isEmpty())
        return QStringLiteral("пустой action: нужен один из %1")
            .arg(actions().join(QLatin1String(", ")));
    if (!actions().contains(value)) {
        return QStringLiteral("неизвестный action «%1»: нужен один из %2")
            .arg(value, actions().join(QLatin1String(", ")));
    }
    return QString();
}

QString checkPageUrl(const QString &url, QString *normalized)
{
    // Своих правил у браузера нет и быть не должно: адрес уходит в сеть тем же
    // путём, что web_fetch, и «в браузере можно чуть больше» — это дыра,
    // а не удобство (file://, localhost, метаданные облака).
    return WebTools::checkUrl(url, normalized);
}

QString checkSessionUrl(const QString &url, QString *normalized)
{
    const QString trimmed = url.trimmed();
    if (qEnvironmentVariableIntValue("CHUI_BROWSER_TEST_URLS") == 1) {
        const QUrl parsed(trimmed);
        const QString scheme = parsed.scheme();
        if (scheme == QLatin1String("file")) {
            // file:// — только из временного каталога: тестовая страница лежит
            // рядом с QTemporaryDir, а ссылка на /etc/passwd или домашний файл
            // через флаг открывать ничего не должна.
            const QString path = QDir::cleanPath(parsed.toLocalFile());
            const QString temp = QDir::cleanPath(QDir::tempPath());
            if (!path.startsWith(temp + QLatin1Char('/'))) {
                return QStringLiteral("file:// разрешён только из временного каталога: %1")
                    .arg(path);
            }
            if (normalized)
                *normalized = trimmed;
            return QString();
        }
        if (scheme == QLatin1String("data") || trimmed == QLatin1String("about:blank")) {
            if (normalized)
                *normalized = trimmed;
            return QString();
        }
        return checkPageUrl(trimmed, normalized);
    }
    return checkPageUrl(trimmed, normalized);
}

QString chromeProgram()
{
    const QString configured = qEnvironmentVariable("CHUI_BROWSER_BIN").trimmed();
    if (!configured.isEmpty()) {
        if (!isRunnableProgram(configured)) {
            qWarning("CHUI_BROWSER_BIN %s: нужен обычный исполняемый файл владельца",
                     qUtf8Printable(configured));
            return QString();
        }
        return configured;
    }
    // Порядок — от обычного к запасному: в большинстве дистрибутивов это
    // google-chrome или chromium, на macOS — Chrome.app, на Windows — chrome.exe.
    const QStringList candidates{
        QStringLiteral("google-chrome"), QStringLiteral("google-chrome-stable"),
        QStringLiteral("chromium"), QStringLiteral("chromium-browser"),
        QStringLiteral("chrome"),
        QStringLiteral("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"),
        QStringLiteral("C:/Program Files/Google/Chrome/Application/chrome.exe"),
    };
    for (const QString &candidate : candidates) {
        const QString found = QStandardPaths::findExecutable(candidate);
        if (!found.isEmpty())
            return found;
    }
    return QString();
}

QStringList launchArguments(const QString &profileDir, int port)
{
    QStringList args;
    // --headless=new: окна нет, но работает всё, что нужно CDP. Старый
    // --headless отдавал урезанную страницу, и снимок врал бы.
    args << QStringLiteral("--headless=new");
    args << QStringLiteral("--remote-debugging-port=%1").arg(port);
    // Свой профиль — обязательно: без него Chrome возьмёт профиль человека,
    // а с ним придут его куки, его сессии и его пароли. Профиль временный и
    // лежит в каталоге, который IDE потом удаляет.
    args << QStringLiteral("--user-data-dir=%1").arg(profileDir);
    args << QStringLiteral("--no-first-run") << QStringLiteral("--no-default-browser-check");
    // GPU и /dev/shm в headless не нужны, а в контейнере /dev/shm мал до
    // падений вкладки.
    args << QStringLiteral("--disable-gpu") << QStringLiteral("--disable-dev-shm-usage");
    // Расширения и синхронизация — это чужие скрипты в нашей вкладке и наши
    // данные в чужом облаке. Агент работает в чистом браузере.
    args << QStringLiteral("--disable-extensions") << QStringLiteral("--disable-sync")
         << QStringLiteral("--disable-background-networking")
         << QStringLiteral("--disable-default-apps") << QStringLiteral("--mute-audio");
    // Песочница Chrome по умолчанию включена, и это правильное умолчание:
    // страница — чужой код. В контейнере без user namespaces она не поднимется,
    // и тогда её снимают руками: CHUI_BROWSER_NO_SANDBOX=1.
    if (qEnvironmentVariableIntValue("CHUI_BROWSER_NO_SANDBOX") == 1)
        args << QStringLiteral("--no-sandbox");
    // about:blank: первая вкладка создаётся сразу, иначе Target.createTarget
    // в свежем браузере иногда отвечает «no target».
    args << QStringLiteral("about:blank");
    return args;
}

bool devToolsUrl(const QByteArray &line, QUrl *url)
{
    static const QByteArray marker = QByteArrayLiteral("DevTools listening on ");
    const int at = line.indexOf(marker);
    if (at < 0)
        return false;
    const QByteArray rest = line.mid(at + marker.size()).trimmed();
    const QUrl parsed(QString::fromUtf8(rest));
    if (!parsed.isValid() || parsed.scheme() != QLatin1String("ws") || parsed.host().isEmpty())
        return false;
    if (url)
        *url = parsed;
    return true;
}

QString snapshotScript(int elements, int textLimit)
{
    // Скрипт возвращает обычный объект: returnByValue отдаёт его нам JSON-ом,
    // поэтому отдельный DOM.getDocument не нужен — он принёс бы мегабайты
    // разметки, из которых модели нужна пара строк.
    // Внимание: ни одного знака «%» в этом тексте быть не должно — QString::arg
    // съел бы его как подстановку.
    static const char *const script = R"JS(
(() => {
  const LIMIT = %1, TEXT = %2, LABEL = %3;
  const marks = ['a[href]', 'area[href]', 'button', 'input', 'select', 'textarea',
                 'summary', '[role=button]', '[role=link]', '[role=checkbox]',
                 '[role=radio]', '[role=tab]', '[role=menuitem]',
                 '[contenteditable=""]', '[contenteditable=true]'].join(',');
  document.querySelectorAll('[data-chui-i]').forEach((el) => el.removeAttribute('data-chui-i'));
  const elements = [];
  for (const el of Array.from(document.querySelectorAll(marks))) {
    if (elements.length >= LIMIT) break;
    const rect = el.getBoundingClientRect();
    const style = window.getComputedStyle(el);
    if (style.display === 'none' || style.visibility === 'hidden') continue;
    if (rect.width < 1 || rect.height < 1) continue;
    const index = elements.length;
    el.setAttribute('data-chui-i', String(index));
    const raw = el.innerText || el.value || el.getAttribute('aria-label') ||
                el.getAttribute('placeholder') || el.getAttribute('title') ||
                el.getAttribute('name') || '';
    elements.push({
      index: index,
      tag: el.tagName.toLowerCase(),
      label: String(raw).replace(/\s+/g, ' ').trim().slice(0, LABEL),
      href: el.href ? String(el.href).slice(0, 200) : '',
      value: el.value === undefined || el.value === null ? '' : String(el.value).slice(0, LABEL),
      checked: el.checked === true
    });
  }
  const body = document.body;
  const text = body ? String(body.innerText || '').replace(/\n{3,}/g, '\n\n').trim() : '';
  return {
    title: document.title || '',
    url: location.href,
    ready: document.readyState,
    text: text.slice(0, TEXT),
    elements: elements
  };
})()
)JS";
    return QString::fromUtf8(script).arg(elements).arg(textLimit).arg(kLabelLimit);
}

QString elementScript(int index)
{
    static const char *const script = R"JS(
(() => {
  const INDEX = %1, LIMIT = %2, LABEL = %3;
  const el = document.querySelector('[data-chui-i="' + INDEX + '"]');
  if (!el) {
    return {ok: false, index: INDEX,
            error: 'элемента ' + INDEX + ' нет: сделай новый снимок (action snapshot) — ' +
                   'номера живут до перезагрузки страницы'};
  }
  const text = el.innerText === undefined || el.innerText === null ? '' : String(el.innerText);
  const value = el.value === undefined || el.value === null ? '' : String(el.value);
  const label = String(el.getAttribute('aria-label') || el.getAttribute('title') ||
                       el.getAttribute('placeholder') || '');
  return {
    ok: true,
    index: INDEX,
    tag: el.tagName.toLowerCase(),
    text: text.trim().slice(0, LIMIT),
    value: value.slice(0, LIMIT),
    label: label.trim().slice(0, LABEL),
    href: el.href ? String(el.href) : '',
    checked: el.checked === true
  };
})()
)JS";
    return QString::fromUtf8(script).arg(index).arg(kElementTextLimit).arg(kLabelLimit);
}

QString elementBoxScript(int index)
{
    static const char *const script = R"JS(
(() => {
  const INDEX = %1, LABEL = %2;
  const el = document.querySelector('[data-chui-i="' + INDEX + '"]');
  if (!el) {
    return {ok: false, index: INDEX, error: 'элемента ' + INDEX + ' нет: сделай новый снимок'};
  }
  el.scrollIntoView({block: 'center', inline: 'center'});
  const rect = el.getBoundingClientRect();
  if (rect.width < 1 || rect.height < 1) {
    return {ok: false, index: INDEX, error: 'у элемента ' + INDEX + ' нет видимого размера'};
  }
  const raw = el.innerText || el.value || el.getAttribute('aria-label') || el.tagName;
  return {
    ok: true,
    index: INDEX,
    x: Math.round(rect.left + rect.width / 2),
    y: Math.round(rect.top + rect.height / 2),
    label: String(raw).replace(/\s+/g, ' ').trim().slice(0, LABEL)
  };
})()
)JS";
    return QString::fromUtf8(script).arg(index).arg(kLabelLimit);
}

QString focusScript(int index)
{
    static const char *const script = R"JS(
(() => {
  const INDEX = %1;
  const el = document.querySelector('[data-chui-i="' + INDEX + '"]');
  if (!el) {
    return {ok: false, index: INDEX, error: 'элемента ' + INDEX + ' нет: сделай новый снимок'};
  }
  el.focus();
  if (typeof el.setSelectionRange === 'function' && typeof el.value === 'string') {
    try { el.setSelectionRange(el.value.length, el.value.length); } catch (e) {}
  }
  return {ok: true, index: INDEX, tag: el.tagName.toLowerCase()};
})()
)JS";
    return QString::fromUtf8(script).arg(index);
}

QString formatSnapshot(const QJsonObject &value)
{
    const QString title = value.value(QStringLiteral("title")).toString().simplified();
    const QString url = value.value(QStringLiteral("url")).toString();
    const QString text = value.value(QStringLiteral("text")).toString().trimmed();
    const QJsonArray elements = value.value(QStringLiteral("elements")).toArray();
    const QString ready = value.value(QStringLiteral("ready")).toString();

    QString out;
    out += QStringLiteral("Страница: %1\n")
               .arg(title.isEmpty() ? QStringLiteral("(без заголовка)") : title);
    out += QStringLiteral("Адрес: %1\n").arg(url);
    if (!ready.isEmpty() && ready != QLatin1String("complete"))
        out += QStringLiteral("Готовность: %1 (страница ещё грузится)\n").arg(ready);
    if (text.isEmpty()) {
        out += QStringLiteral("\nТекст: пустой — страница без текста или ещё не отрисована\n");
    } else {
        out += QStringLiteral("\nТекст:\n%1\n").arg(text);
    }

    if (elements.isEmpty()) {
        out += QStringLiteral("\nЭлементы: ни одной ссылки, кнопки или поля — кликать нечего\n");
    } else {
        out += QStringLiteral("\nЭлементы (%1):\n").arg(elements.size());
        for (const QJsonValue &item : elements) {
            const QJsonObject element = item.toObject();
            QString line = QStringLiteral("[%1] %2")
                               .arg(element.value(QStringLiteral("index")).toInt())
                               .arg(element.value(QStringLiteral("tag")).toString());
            const QString label = clip(element.value(QStringLiteral("label")).toString(), kLabelLimit);
            if (!label.isEmpty())
                line += QStringLiteral(" «%1»").arg(label);
            const QString fieldValue = clip(element.value(QStringLiteral("value")).toString(), kLabelLimit);
            if (!fieldValue.isEmpty())
                line += QStringLiteral(" = «%1»").arg(fieldValue);
            if (element.value(QStringLiteral("checked")).toBool())
                line += QStringLiteral(" [отмечен]");
            const QString href = element.value(QStringLiteral("href")).toString();
            if (!href.isEmpty())
                line += QStringLiteral(" → %1").arg(href);
            out += line + QLatin1Char('\n');
        }
        out += QStringLiteral("Клик и ввод — по номеру из этого списка; после перехода номера "
                              "меняются, снимок надо повторить.\n");
    }
    while (out.endsWith(QLatin1Char('\n')))
        out.chop(1);
    return out;
}

QString formatElement(const QJsonObject &value)
{
    if (!value.value(QStringLiteral("ok")).toBool()) {
        // Причина отказа уже сформулирована скриптом: модели нужно ровно то,
        // что случилось, а не «ошибка инструмента».
        return value.value(QStringLiteral("error")).toString();
    }
    const int index = value.value(QStringLiteral("index")).toInt();
    const QString tag = value.value(QStringLiteral("tag")).toString();
    const QString label = clip(value.value(QStringLiteral("label")).toString(), kLabelLimit);
    const QString href = value.value(QStringLiteral("href")).toString();
    const QString text = value.value(QStringLiteral("text")).toString().trimmed();
    const QString fieldValue = value.value(QStringLiteral("value")).toString();

    QString head = QStringLiteral("[%1] %2").arg(index).arg(tag);
    if (!label.isEmpty())
        head += QStringLiteral(" «%1»").arg(label);
    if (value.value(QStringLiteral("checked")).toBool())
        head += QStringLiteral(" [отмечен]");
    if (!href.isEmpty())
        head += QStringLiteral(" → %1").arg(href);

    QString body = text;
    // У полей ввода текст пустой, а содержимое — в value: без этого «read» по
    // полю отвечал бы пустой строкой.
    if (body.isEmpty() && !fieldValue.isEmpty())
        body = QStringLiteral("значение: %1").arg(fieldValue);
    if (body.isEmpty())
        body = QStringLiteral("(элемент без текста)");
    return head + QLatin1Char('\n') + body;
}

QString describeAction(const QString &action, const QJsonObject &arguments)
{
    const QString value = action.trimmed().toLower();
    if (value == QLatin1String("open")) {
        const QString url = arguments.value(QStringLiteral("url")).toString().simplified();
        return url.isEmpty() ? value : value + QStringLiteral(" · ") + clip(url, 160);
    }
    if (value == QLatin1String("click") || value == QLatin1String("type")
        || value == QLatin1String("read")) {
        const int index = arguments.value(QStringLiteral("element")).toInt(-1);
        QString target = index < 0 ? QStringLiteral("элемент не назван")
                                   : QStringLiteral("элемент %1").arg(index);
        if (value == QLatin1String("type")) {
            const QString text = arguments.value(QStringLiteral("text")).toString().simplified();
            if (!text.isEmpty())
                target += QStringLiteral(": «%1»").arg(clip(text, 80));
        }
        return value + QStringLiteral(" · ") + target;
    }
    return value;
}

} // namespace BrowserTools
