#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QUrl>

// Инструмент browser: правила, аргументы запуска Chrome и разбор снимка
// страницы — без процесса, без сокета и без QObject. Отдельный юнит намеренно:
// проверять «куда можно ходить», набор флагов запуска и формат снимка тестами
// дешевле, чем живым браузером, а живой браузер в тестах — это ещё и минута
// ожидания на каждый прогон.
//
// Транспорт живёт в BrowserSession (процесс + CDP по WebSocket), а решение
// «можно ли вообще» — в ChatController, как у web_fetch: доступ, бюджет хода и
// подтверждение там же, где у остальных пишущих наружу инструментов.
namespace BrowserTools {

// Сколько ждём запуск Chrome. Холодный старт на медленном диске — это секунды,
// но не минута: дольше — значит браузер не поднялся, и шаг агента не должен
// висеть на этом.
constexpr int kStartupMs = 25000;
// Тот же таймаут с поправкой на окружение: CHUI_BROWSER_START_MS (мс, от 1000
// до 600000). Холодный старт Chrome под санитайзерами длиннее штатных 25 с, а
// таймаут — не то, из-за чего шаг агента должен падать на чужой машине.
// Мусор и число меньше секунды — штатные kStartupMs.
int startupMs();
// Потолок одной CDP-команды: страница может не ответить (тяжёлый DOM, чужой
// скрипт в вечном цикле), а шаг агента ждать не обязан.
constexpr int kCommandMs = 20000;
// Сколько ждём loadEventFired после перехода. Одностраничные приложения грузят
// содержимое скриптом и после load, поэтому по таймауту снимок всё равно
// делается — с пометкой «страница ещё грузится».
constexpr int kNavigateMs = 15000;
// Сколько ждём после клика, если перехода не было. Клик вправо-влево меняет
// текст без единого события загрузки, и держать шаг агента пятнадцать секунд
// на каждый такой клик — это простой на пустом месте.
constexpr int kClickWaitMs = 2000;
// Сколько вызовов браузера отпущено на один ход. Один подъём Chrome дороже
// одного web_fetch, а «open → снимок → клик → снимок» — это уже четыре.
constexpr int kCallsPerTurn = 6;
// Секунды на ход: браузер живёт между вызовами, и цена хода — это его жизнь,
// а не число вызовов. Ноль — без предела.
constexpr int kSecondsPerTurn = 120;
// Сколько элементов размечаем в снимке. Больше сотни ссылок и кнопок модель
// всё равно не разберёт, а снимок станет дороже страницы.
constexpr int kSnapshotElements = 120;
// Текст страницы модели: тот же потолок, что у web_fetch (12 КБ ≈ 3 тыс.
// токенов ASCII) — цена одного шага, которую ещё можно платить несколько раз.
constexpr int kPageTextLimit = 12000;
// Элемент, снятый в контекст промпта: у него цель уже, чем у страницы.
constexpr int kElementTextLimit = 6000;
// Подпись элемента в снимке: одна строка, чтобы снимок читался таблицей.
constexpr int kLabelLimit = 120;

// Пустая строка — действие известно, иначе причина отказа текстом (её увидят
// и модель, и человек).
QString checkAction(const QString &action);
QStringList actions();

// Адрес страницы. Правила ровно те же, что у web_fetch: только публичный
// http(s). Агент не должен уметь ни открыть localhost (там панели
// управления), ни облачные метаданные — браузер для этого удобнее curl.
QString checkPageUrl(const QString &url, QString *normalized = nullptr);

// Адрес, который открывает сама сессия. Для инструмента годится только
// публичный http(s) (checkPageUrl выше), но живому тесту вкладки сеть не
// нужна: страницу кладут во временный каталог и открывают file://. Поэтому
// здесь — то же правило плюс file:/data:/about:blank, но только при
// CHUI_BROWSER_TEST_URLS=1. Окружение, а не аргумент инструмента: аргументы
// приходят от модели, а окружение ставит тот, кто запустил IDE.
QString checkSessionUrl(const QString &url, QString *normalized = nullptr);

// Путь к Chrome или пустая строка, если его нет. CHUI_BROWSER_BIN перекрывает
// поиск: у кого браузер лежит не в PATH, тому нечего объяснять в коде.
QString chromeProgram();

// Флаги запуска. Список — часть инструмента, а не настроек: он определяет,
// что именно умеет браузер агента (headless, свой профиль во временном
// каталоге, никаких расширений и синхронизации с живым профилем человека).
// port = 0 — свободный порт: фактический приходит в строке «DevTools
// listening on ws://…», и в занятом диапазоне ничего не ломается.
QStringList launchArguments(const QString &profileDir, int port);

// «DevTools listening on ws://127.0.0.1:PORT/devtools/browser/UUID» из stderr
// Chrome. false — строка не про это (в stderr браузера шума хватает).
bool devToolsUrl(const QByteArray &line, QUrl *url);

// Скрипты CDP. Снимок размечает видимые ссылки, кнопки и поля атрибутом
// data-chui-i: по этим номерам потом приходят click/type/read, и номер из
// снимка остаётся верным до следующего снимка — отдельный список элементов на
// стороне IDE не нужен (переживёт перезагрузку страницы он всё равно не смог бы).
QString snapshotScript(int elements = kSnapshotElements, int textLimit = kPageTextLimit);
QString elementScript(int index);
QString elementBoxScript(int index);
QString focusScript(int index);

// Снимок в текст для модели и карточки. Вход — value из Runtime.evaluate, то
// есть ровно то, что вернул snapshotScript.
QString formatSnapshot(const QJsonObject &value);
QString formatElement(const QJsonObject &value);

// Что именно разрешают в карточке подтверждения: действие и его цель одной
// строкой, как approvalText у остальных инструментов. Без цели «Разрешить
// вызов?» ничего не говорит.
QString describeAction(const QString &action, const QJsonObject &arguments);

} // namespace BrowserTools
