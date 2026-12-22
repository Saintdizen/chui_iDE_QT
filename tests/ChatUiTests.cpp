// Чат глазами QML, но без глаз человека: карточка вопроса, карточка вызова
// инструмента, строка вопроса, пилюля доступа, таблица в ленте, разметка
// ответа и поиск по переписке — на тех же qml-файлах, что в приложении,
// в настоящем окне offscreen.
//
// Помощников из TestSupport.h тут нет: вёрстка проверяется экземплярами
// компонентов, а не файлами на диске.

#include "TestCommon.h"

// ── ask_user: вёрстка карточки вопроса ───────────────────────────────────────
// Пиксельных тестов в проекте нет, поэтому карточка проверяется живьём:
// qml/chat/PromptCard.qml собирается в модуль ChuiIde (см. tests/CMakeLists.txt),
// поднимается QML-движком без окна — и тест смотрит то, что иначе видно только
// на снимке CHUI_DEBUG_SHOT: шапку с остатком времени, нумерацию вариантов,
// поле ответа, подпись после ответа и то, что клик уходит сигналом.
class TestPromptCard : public QObject
{
    Q_OBJECT

private slots:
    void pendingShowsQuestionOptionsAndCountdown();
    void answeredHidesControlsAndShowsAnswer();
    void answerAndSkipGoBySignals();
    void optionsStayInsideCard();
};

namespace {
// Карточка из того же файла, что и в приложении: если вёрстка уедет,
// тест это заметит — копии файла в тестах нет.
struct Card
{
    QQmlEngine engine;
    std::unique_ptr<QObject> object;
    QQuickItem *item = nullptr;

    bool open(const QVariantMap &props = QVariantMap())
    {
        // Тип берётся из модуля ChuiIde (qmldir собирается из qml/ приложения),
        // а не по пути к файлу: так тест ловит и то, что карточка забыта в
        // QML_FILES, и то, что она переименована.
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral("import ChuiIde\nPromptCard {}"), QUrl());
        object.reset(component.create());
        if (!object) {
            qWarning("PromptCard: %s", qUtf8Printable(component.errorString()));
            return false;
        }
        item = qobject_cast<QQuickItem *>(object.get());
        if (!item) {
            qWarning("PromptCard: корень не Item (QQuickItem)");
            return false;
        }
        object->setProperty("autoFocus", false); // окна нет — фокус некуда
        object->setProperty("width", 480);       // раскладка как в ленте
        for (auto it = props.cbegin(); it != props.cend(); ++it)
            object->setProperty(it.key().toUtf8().constData(), it.value());
        return true;
    }

    QObject *child(const char *name) const
    {
        return item ? item->findChild<QObject *>(QString::fromLatin1(name)) : nullptr;
    }

    QString text(const char *name) const
    {
        QObject *obj = child(name);
        return obj ? obj->property("text").toString() : QString();
    }

    bool visibleOf(const char *name) const
    {
        QObject *obj = child(name);
        return obj ? obj->property("visible").toBool() : false;
    }

    // Варианты создаёт Repeater: у делегатов QObject-родитель — сам Repeater,
    // поэтому findChild по карточке их не видит, а itemAt(count) — видит.
    QObject *optionsRepeater() const { return child("promptOptions"); }

    int optionCount() const
    {
        QObject *repeater = optionsRepeater();
        return repeater ? repeater->property("count").toInt() : -1;
    }

    QObject *optionAt(int index) const
    {
        QObject *repeater = optionsRepeater();
        QQuickItem *button = nullptr;
        if (!repeater ||
            !QMetaObject::invokeMethod(repeater, "itemAt", Q_RETURN_ARG(QQuickItem *, button),
                                       Q_ARG(int, index)))
            return nullptr;
        return button;
    }
};
} // namespace

// Открытая карточка: вопрос, нумерованные варианты, поле и обе кнопки,
// а в шапке — пауза хода и остаток времени из модели.
void TestPromptCard::pendingShowsQuestionOptionsAndCountdown()
{
    Card card;
    QVERIFY(card.open(
        {{QStringLiteral("question"), QStringLiteral("Править?")},
         {QStringLiteral("options"),
          QStringList{QStringLiteral("да"), QStringLiteral("нет"), QStringLiteral("покажи план")}},
         {QStringLiteral("countdown"), QStringLiteral("осталось 14:59")}}));

    QCOMPARE(card.text("promptQuestion"), QStringLiteral("Править?"));
    QCOMPARE(card.text("promptHeader"),
             QStringLiteral("вопрос агента · ждёт ответа · осталось 14:59"));

    QCOMPARE(card.optionCount(), 3);
    QObject *first = card.optionAt(0);
    QObject *third = card.optionAt(2);
    QVERIFY(first && third);
    QCOMPARE(first->property("text").toString(), QStringLiteral("1. да"));
    QCOMPARE(third->property("text").toString(), QStringLiteral("3. покажи план"));

    // Свой ответ: поле и кнопки видны, подписи — как в карточке.
    QVERIFY(card.visibleOf("promptOptionsFlow"));
    QVERIFY(card.visibleOf("promptInputRow"));
    QVERIFY(card.child("promptAnswer"));
    QCOMPARE(card.text("promptSubmit"), QStringLiteral("Ответить"));
    QCOMPARE(card.text("promptSkip"), QStringLiteral("Пропустить"));
    // Подписи ответа у открытого вопроса нет.
    QVERIFY(!card.visibleOf("promptAnswerLabel"));

    // Без таймаута в шапке нет счётчика, но пауза названа.
    Card noTimeout;
    QVERIFY(noTimeout.open({{QStringLiteral("question"), QStringLiteral("Править?")}}));
    QCOMPARE(noTimeout.text("promptHeader"), QStringLiteral("вопрос агента · ждёт ответа"));
}

// Закрытая карточка: кнопки и поле убраны, вместо них — что выбрали.
void TestPromptCard::answeredHidesControlsAndShowsAnswer()
{
    Card card;
    QVERIFY(card.open({{QStringLiteral("question"), QStringLiteral("Править?")},
                       {QStringLiteral("options"), QStringList{QStringLiteral("да")}},
                       {QStringLiteral("answered"), true},
                       {QStringLiteral("answer"), QStringLiteral("нет")},
                       {QStringLiteral("countdown"), QStringLiteral("осталось 14:59")}}));

    QCOMPARE(card.text("promptHeader"), QStringLiteral("вопрос агента"));
    QVERIFY(!card.visibleOf("promptOptionsFlow"));
    QVERIFY(!card.visibleOf("promptInputRow"));
    QVERIFY(card.visibleOf("promptAnswerLabel"));
    QCOMPARE(card.text("promptAnswerLabel"), QStringLiteral("→ нет"));

    // Пропуск без ответа так и подписан: карточка не врёт о решении.
    Card skipped;
    QVERIFY(skipped.open({{QStringLiteral("answered"), true}}));
    QCOMPARE(skipped.text("promptAnswerLabel"), QStringLiteral("→ без ответа"));
}

// Решение уходит сигналами: пустое поле не отправляется, вариант и «Ответить»
// дают chosen, «Пропустить» — skipped. Сама карточка ничего не знает о модели.
void TestPromptCard::answerAndSkipGoBySignals()
{
    Card card;
    QVERIFY(card.open(
        {{QStringLiteral("question"), QStringLiteral("Править?")},
         {QStringLiteral("options"), QStringList{QStringLiteral("да"), QStringLiteral("нет")}}}));
    QSignalSpy chosen(card.object.get(), SIGNAL(chosen(QString)));
    QSignalSpy skipped(card.object.get(), SIGNAL(skipped()));
    QVERIFY(chosen.isValid());
    QVERIFY(skipped.isValid());

    // Пустое поле — не ответ: для него есть «Пропустить».
    QMetaObject::invokeMethod(card.object.get(), "submit");
    QCOMPARE(chosen.count(), 0);

    card.child("promptAnswer")->setProperty("text", QStringLiteral("  свой ответ \n"));
    QMetaObject::invokeMethod(card.object.get(), "submit");
    QCOMPARE(chosen.count(), 1);
    QCOMPARE(chosen.at(0).at(0).toString(), QStringLiteral("свой ответ"));
    // Поле очищено: тот же текст не отправится дважды.
    QCOMPARE(card.child("promptAnswer")->property("text").toString(), QString());

    // Клик по варианту — тоже ответ, и уходит текстом варианта.
    QObject *second = card.optionAt(1);
    QVERIFY(second);
    QMetaObject::invokeMethod(second, "clicked");
    QCOMPARE(chosen.count(), 2);
    QCOMPARE(chosen.at(1).at(0).toString(), QStringLiteral("нет"));

    QMetaObject::invokeMethod(card.object.get(), "skip");
    QCOMPARE(skipped.count(), 1);
    QCOMPARE(chosen.count(), 2); // пропуск — не ответ
}

void TestPromptCard::optionsStayInsideCard()
{
    Card card;
    QVERIFY(card.open(
        {{QStringLiteral("question"), QStringLiteral("Править файл?")},
         {QStringLiteral("options"),
          QStringList{
              QStringLiteral("Первый вариант, довольно длинная фраза про правку файла целиком"),
              QStringLiteral("да"),
              QStringLiteral(
                  "Третий тоже длинный вариант ответа, чтобы переносился по строкам")}}}));

    // Вариант не шире колонки карточки: длинная фраза переносится по строкам,
    // а не уезжает за край. Ширину даёт колонка карточки, а не подпись кнопки.
    const qreal maxWidth = card.item->width() - 16;
    for (int i = 0; i < card.optionCount(); ++i) {
        QQuickItem *option = qobject_cast<QQuickItem *>(card.optionAt(i));
        QVERIFY(option);
        QVERIFY2(option->width() <= maxWidth,
                 qPrintable(QStringLiteral("вариант %1: ширина %2 при карточке %3")
                                .arg(i)
                                .arg(option->width())
                                .arg(maxWidth)));
        // Длинная подпись перенеслась: кнопка выше одной строки (28).
        if (option->implicitWidth() > maxWidth)
            QVERIFY(option->height() > 28);
    }
}
// ── пилюля композера: подпись, placeholder и доступность выбора ──────────────
// Пилюля — единственный контрол, который показывает состояние и раскрывает
// меню вариантов. Проверяем то, чего не видно на снимке: подпись
// «подпись: значение», placeholder вместо значения, когда выбирать нечего,
// и то, что без вариантов (или при selectable = false) меню не открывается.
class TestPill : public QObject
{
    Q_OBJECT

private slots:
    void labelShowsCaptionAndValue();
    void noChoiceStaysLabel();
    void iconComesFromOption();
    void labelCanBeHidden();
};

namespace {
struct Pill
{
    QQmlEngine engine;
    std::unique_ptr<QObject> object;
    QQuickItem *item = nullptr;

    bool open(const QVariantMap &props = QVariantMap())
    {
        // Тип берётся из модуля ChuiIde — того же, что в приложении: копии файла нет.
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral("import ChuiIde\nPill {}"), QUrl());
        object.reset(component.create());
        if (!object) {
            qWarning("Pill: %s", qUtf8Printable(component.errorString()));
            return false;
        }
        item = qobject_cast<QQuickItem *>(object.get());
        if (!item) {
            qWarning("Pill: корень не Item (QQuickItem)");
            return false;
        }
        for (auto it = props.cbegin(); it != props.cend(); ++it)
            object->setProperty(it.key().toUtf8().constData(), it.value());
        return true;
    }

    QString stringOf(const char *name) const
    {
        return object ? object->property(name).toString() : QString();
    }

    bool boolOf(const char *name) const { return object && object->property(name).toBool(); }

    QColor colorOf(const char *name) const
    {
        return object ? object->property(name).value<QColor>() : QColor();
    }
};
} // namespace

// Подпись пилюли — «подпись: значение», а не голый ключ: в композере четыре
// пилюли подряд, и по одному «Авто» не понять, о чём оно.
void TestPill::labelShowsCaptionAndValue()
{
    Pill pill;
    QVERIFY(pill.open(
        {// подпись и варианты — как в композере
         {QStringLiteral("caption"), QStringLiteral("Размышления")},
         {QStringLiteral("currentKey"), QStringLiteral("high")},
         {QStringLiteral("options"),
          QVariantList{QVariantMap{{QStringLiteral("key"), QStringLiteral("auto")},
                                   {QStringLiteral("title"), QStringLiteral("Авто")}},
                       QVariantMap{{QStringLiteral("key"), QStringLiteral("high")},
                                   {QStringLiteral("title"), QStringLiteral("Высокая")}}}}}));
    QCOMPARE(pill.stringOf("label"), QStringLiteral("Размышления: Высокая"));
    QVERIFY(pill.boolOf("clickable"));

    // Ключа нет среди вариантов (модель пропала из /models) — показываем сам
    // ключ, а не прочерк: человек должен видеть, что именно выбрано.
    Pill unknown;
    QVERIFY(unknown.open({{QStringLiteral("currentKey"), QStringLiteral("test-model")}}));
    QCOMPARE(unknown.stringOf("label"), QStringLiteral("test-model"));
    QVERIFY(!unknown.boolOf("clickable"));
}

// У провайдера нет думающей модели — выбирать нечего: пилюля остаётся
// подписью с placeholder, а меню не открывается.
void TestPill::noChoiceStaysLabel()
{
    Pill pill;
    QVERIFY(pill.open({{QStringLiteral("caption"), QStringLiteral("Размышления")},
                       {QStringLiteral("currentKey"), QStringLiteral("auto")},
                       {QStringLiteral("selectable"), false},
                       {QStringLiteral("placeholder"), QStringLiteral("нет модели")}}));
    QCOMPARE(pill.stringOf("label"), QStringLiteral("Размышления: нет модели"));
    QVERIFY(!pill.boolOf("clickable"));
}

// Значок берётся из выбранного варианта: у «Размышлений» лампочка одна, а цвет
// по уровню разный, поэтому рисунок и краска живут в options, а не в пилюле.
void TestPill::iconComesFromOption()
{
    auto option = [](const QString &key, const QString &title, const QString &tint) {
        return QVariantMap{{QStringLiteral("key"), key},
                           {QStringLiteral("title"), title},
                           {QStringLiteral("icon"), QStringLiteral("bulb")},
                           {QStringLiteral("tint"), tint}};
    };
    Pill pill;
    QVERIFY(pill.open({{QStringLiteral("caption"), QStringLiteral("Размышления")},
                       {QStringLiteral("currentKey"), QStringLiteral("high")},
                       {QStringLiteral("options"),
                        QVariantList{option(QStringLiteral("auto"), QStringLiteral("Авто"),
                                            QStringLiteral("#8a8a8a")),
                                     option(QStringLiteral("high"), QStringLiteral("Высокая"),
                                            QStringLiteral("#db34f2"))}}}));
    QCOMPARE(pill.stringOf("iconKind"), QStringLiteral("bulb"));
    QCOMPARE(pill.colorOf("iconColor"), QColor(QStringLiteral("#db34f2")));

    // Выбора нет — остаётся значок самой пилюли, но тусклый: подпись
    // «нет модели» без картинки выпадала бы из ряда соседних пилюль.
    Pill dead;
    QVERIFY(dead.open({{QStringLiteral("icon"), QStringLiteral("bulb")},
                       {QStringLiteral("selectable"), false},
                       {QStringLiteral("currentKey"), QStringLiteral("auto")}}));
    QCOMPARE(dead.stringOf("iconKind"), QStringLiteral("bulb"));
    QVERIFY(dead.colorOf("iconColor").alpha() > 0);
    QVERIFY(dead.colorOf("iconColor").alpha() < 255);
}

// Пилюля доступа живёт без подписи — только замок: «Спрашивать» и «Полный
// доступ» длиной с три соседние пилюли, а состояние читается по дужке.
// Значок и меню вариантов при этом никуда не деваются, а если значка нет,
// подпись остаётся: пустое пятно вместо пилюли ничего не сказало бы.
void TestPill::labelCanBeHidden()
{
    const QVariantList locks{QVariantMap{{QStringLiteral("key"), QStringLiteral("ask")},
                                         {QStringLiteral("title"), QStringLiteral("Спрашивать")},
                                         {QStringLiteral("icon"), QStringLiteral("lock")}},
                             QVariantMap{{QStringLiteral("key"), QStringLiteral("full")},
                                         {QStringLiteral("title"), QStringLiteral("Полный доступ")},
                                         {QStringLiteral("icon"), QStringLiteral("lockOpen")}}};

    Pill pill;
    QVERIFY(pill.open({{QStringLiteral("currentKey"), QStringLiteral("full")},
                       {QStringLiteral("options"), locks}}));
    QVERIFY(pill.boolOf("labelVisible"));

    Pill iconOnly;
    QVERIFY(iconOnly.open({{QStringLiteral("currentKey"), QStringLiteral("full")},
                           {QStringLiteral("options"), locks},
                           {QStringLiteral("showLabel"), false}}));
    QVERIFY(!iconOnly.boolOf("labelVisible"));
    QCOMPARE(iconOnly.stringOf("iconKind"), QStringLiteral("lockOpen"));
    QVERIFY(iconOnly.boolOf("clickable")); // меню вариантов остаётся

    // Значка нет — прятать нечего: подпись остаётся, пилюля не пустеет.
    Pill bare;
    QVERIFY(bare.open({{QStringLiteral("currentKey"), QStringLiteral("full")},
                       {QStringLiteral("showLabel"), false}}));
    QVERIFY(bare.boolOf("labelVisible"));
    QCOMPARE(bare.stringOf("label"), QStringLiteral("full"));
}

// Вёрстка ответа модели: блоки разбираются здесь, поэтому таблицы, списки
// и код проверяются без QML — по картам, которые получит делегат ленты.
class TestMarkdown : public QObject
{
    Q_OBJECT

private slots:
    void tableBecomesCellBlock();
    void tableKeepsCodeSpanIntact();
    void pipesWithoutDelimiterStayText();
    void ruleAfterParagraphStaysRule();
    void indentedLineContinuesItem();
};

void TestMarkdown::tableBecomesCellBlock()
{
    const QVariantList blocks = Markdown::blocks(QStringLiteral("| имя | тип | значение |\n"
                                                                "| :--- | :---: | ---: |\n"
                                                                "| `a` | int | 1 |\n"
                                                                "| **b** | строка | 22 |\n"));
    QCOMPARE(blocks.size(), 1);

    const QVariantMap table = blocks.first().toMap();
    QCOMPARE(table.value(QStringLiteral("kind")).toString(), QStringLiteral("table"));

    const QVariantList header = table.value(QStringLiteral("header")).toList();
    QCOMPARE(header.size(), 3);
    QCOMPARE(header.at(0).toString(), QStringLiteral("имя"));
    // Ячейка — готовый html: инлайн-код и жирный рисует делегат.
    QVERIFY(header.at(2).toString().contains(QStringLiteral("значение")));

    const QVariantList rows = table.value(QStringLiteral("rows")).toList();
    QCOMPARE(rows.size(), 2);
    const QVariantList first = rows.at(0).toList();
    QCOMPARE(first.size(), 3);
    QVERIFY(first.at(0).toString().contains(QStringLiteral("font-family")));
    QCOMPARE(first.at(2).toString(), QStringLiteral("1"));
    QVERIFY(rows.at(1).toList().at(0).toString().contains(QStringLiteral("<b>b</b>")));

    // Выравнивание — из двоеточий разделителя.
    const QVariantList aligns = table.value(QStringLiteral("aligns")).toList();
    QCOMPARE(aligns.size(), 3);
    QCOMPARE(aligns.at(0).toInt(), 0);
    QCOMPARE(aligns.at(1).toInt(), 1);
    QCOMPARE(aligns.at(2).toInt(), 2);

    // Ширины — относительные веса: у всех колонок есть ненулевой вес.
    const QVariantList widths = table.value(QStringLiteral("widths")).toList();
    QCOMPARE(widths.size(), 3);
    for (const QVariant &weight : widths)
        QVERIFY(weight.toInt() > 0);
}

void TestMarkdown::tableKeepsCodeSpanIntact()
{
    // Палка внутри `кода` границей колонки не считается — иначе разъехались бы
    // ячейки с куском кода.
    const QVariantList blocks =
        Markdown::blocks(QStringLiteral("| а | б |\n| --- | --- |\n| `x|y` | 2 |\n"));
    QCOMPARE(blocks.size(), 1);
    const QVariantList row =
        blocks.first().toMap().value(QStringLiteral("rows")).toList().at(0).toList();
    QCOMPARE(row.size(), 2);
    QVERIFY(row.at(0).toString().contains(QStringLiteral("x|y")));
    QCOMPARE(row.at(1).toString(), QStringLiteral("2"));
}

void TestMarkdown::pipesWithoutDelimiterStayText()
{
    const QVariantList blocks = Markdown::blocks(QStringLiteral("a | b\nпросто текст | тоже"));
    QCOMPARE(blocks.size(), 1);
    QCOMPARE(blocks.first().toMap().value(QStringLiteral("kind")).toString(),
             QStringLiteral("text"));
    QVERIFY(
        blocks.first().toMap().value(QStringLiteral("html")).toString().contains(QLatin1Char('|')));
}

void TestMarkdown::ruleAfterParagraphStaysRule()
{
    // «a | b», за которым идёт «---», — это абзац и разделитель, а не таблица
    // из одной колонки: число ячеек разделителя не совпало с шапкой.
    const QVariantList blocks = Markdown::blocks(QStringLiteral("a | b\n---\n"));
    QCOMPARE(blocks.size(), 2);
    QCOMPARE(blocks.at(0).toMap().value(QStringLiteral("kind")).toString(), QStringLiteral("text"));
    QCOMPARE(blocks.at(1).toMap().value(QStringLiteral("kind")).toString(), QStringLiteral("rule"));
}

void TestMarkdown::indentedLineContinuesItem()
{
    // Строка с отступом — это ещё текст пункта, а не новый абзац у левого
    // края: иначе список разваливается на пункт и отдельный абзац.
    const QVariantList blocks = Markdown::blocks(QStringLiteral("1. первый пункт,\n"
                                                                "   его продолжение\n"
                                                                "2. второй пункт\n"
                                                                "\n"
                                                                "   текст после пустой строки"));
    QCOMPARE(blocks.size(), 3);

    const QVariantMap first = blocks.at(0).toMap();
    QCOMPARE(first.value(QStringLiteral("kind")).toString(), QStringLiteral("item"));
    QCOMPARE(first.value(QStringLiteral("html")).toString(),
             QStringLiteral("первый пункт, его продолжение"));

    // Второй пункт остался отдельным: строки с маркером — всегда новый пункт.
    const QVariantMap second = blocks.at(1).toMap();
    QCOMPARE(second.value(QStringLiteral("kind")).toString(), QStringLiteral("item"));
    QCOMPARE(second.value(QStringLiteral("html")).toString(), QStringLiteral("второй пункт"));

    // Пустая строка отрывает текст от пункта: это уже абзац.
    QCOMPARE(blocks.at(2).toMap().value(QStringLiteral("kind")).toString(), QStringLiteral("text"));
}

// Таблица в ленте: вёрстка проверяется живьём — компонент берётся из модуля
// ChuiIde, того же файла, что видит ChatPanel. Скриншот тут не нужен:
// ширины колонок и высота строк — геометрия, её видно из QQuickItem.
class TestChatTable : public QObject
{
    Q_OBJECT

private slots:
    void columnsSplitWidthByWeight();
    void headerIsBoldAndRowsAreSeparated();
};

namespace {
// Ячейки создаёт Repeater: у делегатов QObject-родитель — сам Repeater,
// поэтому ищем их через itemAt, а не findChild.
QQuickItem *repeaterItem(QQuickItem *from, const QString &name, int index)
{
    QObject *repeater = from ? from->findChild<QObject *>(name) : nullptr;
    QQuickItem *item = nullptr;
    if (!repeater || !QMetaObject::invokeMethod(
                         repeater, "itemAt", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, index)))
        return nullptr;
    return item;
}

// Ячейка шапки (row всегда 0) или тела: у тела делегат — строка, внутри неё
// свой Repeater с ячейками.
QQuickItem *cellAt(QQuickItem *table, bool header, int row, int col)
{
    if (header)
        return repeaterItem(table, QStringLiteral("tableHeader"), col);
    QQuickItem *rowItem = repeaterItem(table, QStringLiteral("tableBody"), row);
    return rowItem ? repeaterItem(rowItem, QStringLiteral("tableCells"), col) : nullptr;
}

struct TableHarness
{
    QQmlEngine engine;
    std::unique_ptr<QObject> object;
    std::unique_ptr<QQuickWindow> window;
    QQuickItem *item = nullptr;

    // Окно нужно не для пикселей, а для раскладки: без него QML не проходит
    // polish, и высоты строк остаются нулевыми (текст ещё не свёрстан).
    bool open(qreal width)
    {
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral("import ChuiIde\nChatTable {}"), QUrl());
        object.reset(component.create());
        if (!object) {
            qWarning("ChatTable: %s", qUtf8Printable(component.errorString()));
            return false;
        }
        item = qobject_cast<QQuickItem *>(object.get());
        if (!item) {
            qWarning("ChatTable: корень не Item (QQuickItem)");
            return false;
        }
        object->setProperty("width", width);

        window = std::make_unique<QQuickWindow>();
        window->resize(int(width) + 16, 600);
        item->setParentItem(window->contentItem());
        item->setPosition(QPointF(8, 8));
        window->show();
        return true;
    }

    void fill(const QStringList &header, const QVariantList &rows, const QVariantList &aligns,
              const QVariantList &weights)
    {
        object->setProperty("header", header);
        object->setProperty("rows", rows);
        object->setProperty("aligns", aligns);
        object->setProperty("weights", weights);
        QTest::qWait(30); // кадр раскладки: колонки и высоты строк пересчитаны
    }
};
} // namespace

// Колонки делят ширину ленты по весам: сумма — ровно width, поэтому шапка
// и строки сходятся по вертикалям.
void TestChatTable::columnsSplitWidthByWeight()
{
    TableHarness table;
    QVERIFY(table.open(400));
    table.fill({QStringLiteral("свойство"), QStringLiteral("цена")},
               {QVariantList{QStringLiteral("a"), QStringLiteral("1")}}, {0, 2}, {1, 3});

    QQuickItem *shortCell = cellAt(table.item, true, 0, 0);
    QQuickItem *longCell = cellAt(table.item, true, 0, 1);
    QVERIFY(shortCell && longCell);
    QCOMPARE(shortCell->width(), 100.0);
    QCOMPARE(longCell->width(), 300.0);

    // Вправо — из выравнивания колонки, а не из веса.
    QCOMPARE(longCell->property("horizontalAlignment").toInt(), int(Qt::AlignRight));
    QCOMPARE(shortCell->property("horizontalAlignment").toInt(), int(Qt::AlignLeft));
}

// Высоту таблица считает сама (Column по строкам), шапка — подложка карточки,
// строки разделены линией в 1 px.
void TestChatTable::headerIsBoldAndRowsAreSeparated()
{
    TableHarness table;
    QVERIFY(table.open(320));
    table.fill({QStringLiteral("имя")},
               {QVariantList{QStringLiteral("строка 1")}, QVariantList{QStringLiteral("строка 2")}},
               {0}, {1});

    QVERIFY(table.item->implicitHeight() > 0);
    QCOMPARE(table.object->property("rowCount").toInt(), 2);

    QQuickItem *head = cellAt(table.item, true, 0, 0);
    QVERIFY(head);
    QCOMPARE(head->property("text").toString(), QStringLiteral("имя"));
    // Жирный — ось wght переменного шрифта, а не font.bold: weight в ось Qt не
    // переносит, а с Bold доклеивает синтетическое утолщение (см. Theme.qml).
    QCOMPARE(head->property("font").value<QFont>().variableAxisValue(QFont::Tag("wght")),
             FontRendering::kBoldWeight);
    QQuickItem *first = cellAt(table.item, false, 0, 0);
    QQuickItem *second = cellAt(table.item, false, 1, 0);
    QVERIFY(first && second);
    QCOMPARE(first->property("text").toString(), QStringLiteral("строка 1"));
    QCOMPARE(second->property("text").toString(), QStringLiteral("строка 2"));
    // Ячейки — дети Row внутри строки, поэтому их y локальный: строки
    // сравниваем в координатах таблицы.
    QVERIFY(first->height() > 0);
    const qreal firstY = first->mapToItem(table.item, QPointF(0, 0)).y();
    const qreal secondY = second->mapToItem(table.item, QPointF(0, 0)).y();
    QVERIFY2(secondY > firstY, qPrintable(QStringLiteral("y: %1, %2").arg(firstY).arg(secondY)));
}

// Карточка вызова инструмента и строка вопроса — самостоятельные компоненты
// (qml/chat/ToolCallCard.qml, qml/chat/QuestionActions.qml), как карточка вопроса и
// таблица: берутся из модуля ChuiIde и поднимаются движком без сети и без
// ChatController. Состояние приходит свойствами, решения уходят сигналами —
// это и проверяется щелчками в настоящем (offscreen) окне.
class TestToolCallCard : public QObject
{
    Q_OBJECT

private slots:
    void headerShowsNameDurationAndTarget();
    void failureKeepsCardWidthAndTogglesFromHeader();
    void undoLinksKeepTheirHitboxes();
    void diffToggleAndActionsGoBySignals();
};

// Карточка-сводка группы вызовов шага (qml/chat/GroupCallCard.qml):
// сколько вызовов, их общее время и переключение группы кликом по шапке.
class TestGroupCallCard : public QObject
{
    Q_OBJECT

private slots:
    void summaryCountsCallsAndToggles();
};

class TestQuestionActions : public QObject
{
    Q_OBJECT

private slots:
    void editsAndRetriesGoBySignals();
};

// Тело ответа блоками markdown — тоже свой файл (qml/chat/MessageBody.qml).
// Блоки приходят готовыми от Markdown::blocks, поэтому проверяются начертания,
// обрезка кода и сигнал копирования, а не разбор markdown.
class TestMessageBody : public QObject
{
    Q_OBJECT

private slots:
    void blocksRenderAsHeadingParagraphListAndQuote();
    void codeBlockClipsInFoldedToolAndCopyGoesBySignal();
    void rawTextIsTheFallbackWhileThereAreNoBlocks();
};

// Поле ввода композера (qml/chat/ComposerInput.qml) и список подсказок «/» и «@»
// (qml/chat/ComposerSuggest.qml): клавиши разбирает поле, выбор несёт сигнал, поэтому
// проверяются настоящими нажатиями в offscreen-окне — без панели и без сети.
class TestComposerInput : public QObject
{
    Q_OBJECT

private slots:
    void enterSubmitsAndShiftEnterBreaksLine();
    void suggestionsTakeArrowsEnterAndEscape();
    void fileInClipboardTurnsCtrlVIntoAttachment();
    void heightGrowsToTenLines();
};

class TestComposerSuggest : public QObject
{
    Q_OBJECT

private slots:
    void heightCapsAtSixRowsAndTitlesCome();
    void pickedGoesBySignalAndHighlightFollowsIndex();
};

namespace {
// Общая обвязка для куска ленты: тип берётся из модуля ChuiIde (qmldir
// собирается из qml/ приложения), окно нужно не для пикселей, а для раскладки —
// без polish высоты остаются нулевыми, и обрезку с хитбоксами не проверить.
// без polish высоты остаются нулевыми, и обрезку с хитбоксами не проверить.
struct PartHarness
{
    QQmlEngine engine;
    std::unique_ptr<QObject> object;
    std::unique_ptr<QQuickWindow> window;
    QQuickItem *item = nullptr;

    bool open(const char *type, const QVariantMap &props = QVariantMap(), qreal width = 360)
    {
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral("import ChuiIde\n") + QByteArray(type) +
                              QByteArrayLiteral(" {}"),
                          QUrl());
        object.reset(component.create());
        if (!object) {
            qWarning("%s: %s", type, qUtf8Printable(component.errorString()));
            return false;
        }
        item = qobject_cast<QQuickItem *>(object.get());
        if (!item) {
            qWarning("%s: корень не Item (QQuickItem)", type);
            return false;
        }
        object->setProperty("width", width);
        for (auto it = props.cbegin(); it != props.cend(); ++it)
            object->setProperty(it.key().toUtf8().constData(), it.value());

        window = std::make_unique<QQuickWindow>();
        window->resize(int(width) + 16, 600);
        item->setParentItem(window->contentItem());
        item->setPosition(QPointF(8, 8));
        window->show();
        QTest::qWait(40); // кадр раскладки: ширины и высоты посчитаны
        return true;
    }

    QObject *child(const char *name) const
    {
        const QString wanted = QString::fromLatin1(name);
        if (!item)
            return nullptr;
        if (QObject *obj = item->findChild<QObject *>(wanted))
            return obj;
        // Делегаты Repeater с `pragma ComponentBehavior: Bound` живут в своём
        // контексте и в дереве QObject-детей корня не видны — их находит только
        // обход элементов вёрстки.
        return deepItem(item, wanted);
    }

    QString text(const char *name) const
    {
        QObject *obj = child(name);
        return obj ? obj->property("text").toString() : QString();
    }

    // Все элементы с одним именем: в теле ответа абзац, заголовок и цитата —
    // один и тот же Label, различаются только начертанием.
    QList<QObject *> all(const char *name) const
    {
        QList<QObject *> found;
        if (item)
            collectItems(item, QString::fromLatin1(name), &found);
        return found;
    }

    static QObject *deepItem(QQuickItem *root, const QString &wanted)
    {
        const QList<QQuickItem *> kids = root->childItems();
        for (QQuickItem *kid : kids) {
            if (kid->objectName() == wanted)
                return kid;
            if (QObject *found = deepItem(kid, wanted))
                return found;
        }
        return nullptr;
    }

    static void collectItems(QQuickItem *root, const QString &wanted, QList<QObject *> *out)
    {
        const QList<QQuickItem *> kids = root->childItems();
        for (QQuickItem *kid : kids) {
            if (kid->objectName() == wanted)
                out->append(kid);
            collectItems(kid, wanted, out);
        }
    }

    bool visibleOf(const char *name) const
    {
        QObject *obj = child(name);
        return obj ? obj->property("visible").toBool() : false;
    }

    // Щелчок по центру элемента: так проверяется и хитбокс подписи (у неё нет
    // своей кнопки — только MouseArea с полем в 3–4 px вокруг текста).
    void click(QObject *obj)
    {
        QQuickItem *target = qobject_cast<QQuickItem *>(obj);
        QVERIFY(target);
        const QPointF center =
            target->mapToScene(QPointF(target->width() / 2, target->height() / 2));
        QTest::mouseClick(window.get(), Qt::LeftButton, Qt::NoModifier, center.toPoint());
        QTest::qWait(20);
    }
};
} // namespace

// Шапка: имя, длительность и ссылка «перейти» — всё из свойств. Переход уходит
// сигналом: путь и строку знает Main, а не вёрстка. Галочки статуса и второй
// строки со сводкой в карточке нет: исход показывает цветная шина слева, а
// сводка дублировала вывод.
void TestToolCallCard::headerShowsNameDurationAndTarget()
{
    PartHarness card;
    QVERIFY(card.open(
        "ToolCallCard",
        {{QStringLiteral("name"), QStringLiteral("read_file")},
         {QStringLiteral("summary"), QStringLiteral("src/main.cpp")},
         {QStringLiteral("msText"), QStringLiteral("12 мс")},
         {QStringLiteral("targets"),
          QVariantList{QVariantMap{{QStringLiteral("path"), QStringLiteral("src/main.cpp")},
                                   {QStringLiteral("line"), 42},
                                   {QStringLiteral("label"), QStringLiteral("main.cpp:42")}}}}}));

    QCOMPARE(card.text("toolCardName"), QStringLiteral("read_file"));
    QCOMPARE(card.text("toolCardDuration"), QStringLiteral("12 мс"));
    // Ни галочки, ни второй строки: их имена не должны находиться вовсе.
    QVERIFY(!card.child("toolCardStatus"));
    QVERIFY(!card.child("toolCardSummary"));
    // В шапке — только имя файла: полный путь в узкой ленте не читался.
    QCOMPARE(card.text("toolGoto"), QStringLiteral("main.cpp:42"));
    QVERIFY(card.visibleOf("toolGoto"));
    // Пусто — значит, ссылок и кнопок отката нет: шапка показывает только то,
    // что есть у этой строки.
    QVERIFY(!card.visibleOf("toolUndo"));
    QVERIFY(!card.visibleOf("toolDiffToggle"));
    QVERIFY(card.item->implicitHeight() > 0);

    QSignalSpy gotoSpy(card.object.get(), SIGNAL(gotoRequested(QString, int)));
    QVERIFY(gotoSpy.isValid());
    card.click(card.child("toolGotoButton"));
    QCOMPARE(gotoSpy.count(), 1);
    const QList<QVariant> args = gotoSpy.at(0);
    QCOMPARE(args.at(0).toString(), QStringLiteral("src/main.cpp"));
    QCOMPARE(args.at(1).toInt(), 42);
}

// Галочки статуса нет — значит, шапка обязана оставаться кликабельной сама:
// раскрытие идёт щелчком по имени. Узкая карточка при этом не растягивается
// длинной сводкой (сценарий CHUI_DEBUG_UI=chat-tools, 401 px текста).
void TestToolCallCard::failureKeepsCardWidthAndTogglesFromHeader()
{
    PartHarness card;
    QVERIFY(
        card.open("ToolCallCard",
                  {{QStringLiteral("name"), QStringLiteral("search_text")},
                   {QStringLiteral("summary"),
                    QStringLiteral("src/ai/very/deeply/nested/directory/structure/with/a/rather/"
                                   "long/file_name_that_should_not_stretch_the_list.cpp:120")},
                   {QStringLiteral("ok"), false},
                   {QStringLiteral("msText"), QStringLiteral("1,2 с")}},
                  300));

    // Исход виден цветом шины, а не значком: галочки в шапке нет вовсе.
    QVERIFY(!card.child("toolCardStatus"));
    QVERIFY(card.item->property("ok").toBool() == false);
    QQuickItem *led = qobject_cast<QQuickItem *>(card.child("toolCardLed"));
    QVERIFY(led);
    QCOMPARE(led->property("color").value<QColor>(), QColor(QStringLiteral("#ff453a")));

    // Карточка не вышла за ленту: её ширина — ширина делегата.
    QCOMPARE(card.item->width(), 300.0);

    // Щелчок по имени раскрывает карточку: хитбокс лежит поверх всей шапки.
    QSignalSpy toggled(card.object.get(), SIGNAL(toggled()));
    QVERIFY(toggled.isValid());
    card.click(card.child("toolCardName"));
    QCOMPARE(toggled.count(), 1);
}

// Сводки в карточке больше нет: шапка — одна строка, и текст отступает от
// цветной шины, а не липнет к ней (шина занимает x = 1…3). Ссылки «дифф» и
// «вернуть как было» при этом живы: клик уходит сигналом, а не в хитбокс
// раскрытия (он лежит поверх карточки).
void TestToolCallCard::undoLinksKeepTheirHitboxes()
{
    PartHarness card;
    QVERIFY(card.open(
        "ToolCallCard",
        {{QStringLiteral("name"), QStringLiteral("edit_file")},
         {QStringLiteral("summary"),
          QStringLiteral("s.txt · возвращено как было · есть ещё шаг назад")},
         {QStringLiteral("msText"), QStringLiteral("13 мс")},
         {QStringLiteral("undo"), QStringLiteral("s.txt")},
         {QStringLiteral("targets"),
          QVariantList{QVariantMap{{QStringLiteral("path"), QStringLiteral("s.txt")},
                                   {QStringLiteral("line"), 1},
                                   {QStringLiteral("label"), QStringLiteral("s.txt:1")}}}}},
        304));

    // Второй строки с текстом нет: сводка из модели не рисуется вовсе.
    QVERIFY(!card.child("toolCardSummary"));

    // Текст отстоит от левого края карточки заметно дальше поля в 4 px:
    // иначе буквы наезжают на шину статуса.
    QQuickItem *name = qobject_cast<QQuickItem *>(card.child("toolCardName"));
    QVERIFY(name);
    const qreal nameLeft = name->mapToItem(card.item, QPointF(0, 0)).x();
    QVERIFY2(nameLeft >= 10,
             qPrintable(QStringLiteral("имя начинается в %1 px от края").arg(nameLeft)));

    QSignalSpy toggled(card.object.get(), SIGNAL(toggled()));
    QSignalSpy reverted(card.object.get(), SIGNAL(reverted()));
    QSignalSpy diffToggled(card.object.get(), SIGNAL(diffToggled()));
    QVERIFY(toggled.isValid() && reverted.isValid() && diffToggled.isValid());
    card.click(card.child("toolUndo"));
    QCOMPARE(reverted.count(), 1);
    QCOMPARE(toggled.count(), 0);
    card.click(card.child("toolDiffToggle"));
    QCOMPARE(diffToggled.count(), 1);
    QCOMPARE(toggled.count(), 0);
}

// Дифф правки: строки, кнопки «оставить» и «вернуть как было», а также
// переключатель «дифф» в шапке. Решения уходят сигналами — контроллер знает
// номер строки ленты, карточка нет.
void TestToolCallCard::diffToggleAndActionsGoBySignals()
{
    PartHarness card;
    QVERIFY(card.open(
        "ToolCallCard",
        {{QStringLiteral("name"), QStringLiteral("edit_file")},
         {QStringLiteral("summary"), QStringLiteral("src/main.cpp")},
         {QStringLiteral("msText"), QStringLiteral("8 мс")},
         {QStringLiteral("undo"), QStringLiteral("src/main.cpp")},
         {QStringLiteral("diff"), QStringLiteral("@@ -1,2 +1,2 @@\n-было\n+стало\n контекст")}}));

    // Дифф уже открыт (текст есть) — переключатель предлагает его скрыть.
    QCOMPARE(card.text("toolDiffToggleLabel"), QStringLiteral("скрыть дифф"));
    QCOMPARE(card.text("toolUndoLabel"), QStringLiteral("вернуть как было"));
    QVERIFY(card.visibleOf("toolDiffCard"));

    QObject *lines = card.child("toolDiffLines");
    QVERIFY(lines);
    QCOMPARE(lines->property("count").toInt(), 4);

    // Карточка диффа ниже шапки: высота всего компонента — обе части и зазор.
    QQuickItem *diffCard = qobject_cast<QQuickItem *>(card.child("toolDiffCard"));
    QVERIFY(diffCard);
    QVERIFY(diffCard->height() > 0);
    QVERIFY(card.item->implicitHeight() > diffCard->height());

    QSignalSpy diffToggled(card.object.get(), SIGNAL(diffToggled()));
    QSignalSpy accepted(card.object.get(), SIGNAL(accepted()));
    QSignalSpy reverted(card.object.get(), SIGNAL(reverted()));
    QVERIFY(diffToggled.isValid() && accepted.isValid() && reverted.isValid());

    card.click(card.child("toolDiffToggle"));
    QCOMPARE(diffToggled.count(), 1);
    card.click(card.child("toolDiffAccept"));
    QCOMPARE(accepted.count(), 1);
    card.click(card.child("toolDiffRevert"));
    QCOMPARE(reverted.count(), 1);
    card.click(card.child("toolUndo"));
    QCOMPARE(reverted.count(), 2);
}

// Группа вызовов: сводка вместо трёх карточек подряд (TASKS.md, P6).
void TestGroupCallCard::summaryCountsCallsAndToggles()
{
    PartHarness card;
    QVERIFY(card.open("GroupCallCard", {{QStringLiteral("count"), 3},
                                        {QStringLiteral("msText"), QStringLiteral("1,2 с")},
                                        {QStringLiteral("ok"), true}}));

    // Число вызовов и время — в шапке сводки, склонение русское.
    QCOMPARE(card.text("groupCardTitle"), QStringLiteral("3 вызова"));
    card.object->setProperty("count", 5);
    QTRY_COMPARE(card.text("groupCardTitle"), QStringLiteral("5 вызовов"));
    card.object->setProperty("count", 2);
    QTRY_COMPARE(card.text("groupCardTitle"), QStringLiteral("2 вызова"));

    // Клик по шапке — сигнал: раскрытость держит модель строки.
    QSignalSpy toggled(card.object.get(), SIGNAL(toggled()));
    QVERIFY(toggled.isValid());
    card.click(card.child("groupCardTitle"));
    QCOMPARE(toggled.count(), 1);
}

// Строка вопроса: копировать, править и ещё раз — и каждый уходит своим
// сигналом. Скрытая строка не держит высоту — у реплик агента её нет.
void TestQuestionActions::editsAndRetriesGoBySignals()
{
    PartHarness row;
    QVERIFY(row.open("QuestionActions", QVariantMap(), 240));

    QCOMPARE(row.text("questionCopy"), QStringLiteral("копировать"));
    QCOMPARE(row.text("questionEdit"), QStringLiteral("править"));
    QCOMPARE(row.text("questionRetry"), QStringLiteral("ещё раз"));
    QVERIFY(row.item->height() > 0);

    // «Копировать» — иконка: подпись есть (по ней кнопку находит драйвер), но
    // она прозрачная. Слева направо: копировать → править → ещё раз.
    QObject *copyLabel = row.child("questionCopy");
    QQuickItem *copyItem = qobject_cast<QQuickItem *>(copyLabel);
    QQuickItem *editItem = qobject_cast<QQuickItem *>(row.child("questionEdit"));
    QQuickItem *retryItem = qobject_cast<QQuickItem *>(row.child("questionRetry"));
    QVERIFY(copyItem && editItem && retryItem);
    QCOMPARE(copyLabel->property("opacity").toReal(), 0.0);
    QVERIFY2(copyItem->mapToItem(row.item, QPointF(0, 0)).x() <
                 editItem->mapToItem(row.item, QPointF(0, 0)).x(),
             "«копировать» уехало из головы строки");
    QVERIFY(editItem->mapToItem(row.item, QPointF(0, 0)).x() <
            retryItem->mapToItem(row.item, QPointF(0, 0)).x());

    QSignalSpy copied(row.object.get(), SIGNAL(copied()));
    QSignalSpy edited(row.object.get(), SIGNAL(edited()));
    QSignalSpy retried(row.object.get(), SIGNAL(retried()));
    QVERIFY(copied.isValid() && edited.isValid() && retried.isValid());

    row.click(copyLabel);
    QCOMPARE(copied.count(), 1);
    QCOMPARE(edited.count(), 0);
    row.click(row.child("questionEdit"));
    QCOMPARE(edited.count(), 1);
    QCOMPARE(retried.count(), 0);
    row.click(row.child("questionRetry"));
    QCOMPARE(retried.count(), 1);

    row.object->setProperty("visible", false);
    QTest::qWait(20);
    QCOMPARE(row.item->height(), 0.0);
}

// Блоки markdown: заголовок крупнее абзаца, цитата — курсивом, пункт списка —
// маркером и текстом в строку. Разметку разбирает Markdown::blocks (его
// проверяет TestMarkdown), поэтому здесь — начертания и раскладка.
void TestMessageBody::blocksRenderAsHeadingParagraphListAndQuote()
{
    PartHarness body;
    const QVariantList blocks{QVariantMap{{QStringLiteral("kind"), QStringLiteral("heading")},
                                          {QStringLiteral("level"), 1},
                                          {QStringLiteral("html"), QStringLiteral("Заголовок")}},
                              QVariantMap{{QStringLiteral("kind"), QStringLiteral("text")},
                                          {QStringLiteral("html"), QStringLiteral("Абзац ответа")}},
                              QVariantMap{{QStringLiteral("kind"), QStringLiteral("item")},
                                          {QStringLiteral("marker"), QStringLiteral("1.")},
                                          {QStringLiteral("html"), QStringLiteral("первый шаг")}},
                              QVariantMap{{QStringLiteral("kind"), QStringLiteral("quote")},
                                          {QStringLiteral("html"), QStringLiteral("цитата")}}};
    QVERIFY(body.open("MessageBody", {{QStringLiteral("blocks"), blocks}}));

    // Блоки дошли до вёрстки: у свойства-списка это не очевидно, а всё
    // остальное в проверке — уже про раскладку.
    QCOMPARE(body.object->property("blocks").toList().size(), 4);
    // Абзац, заголовок и цитата — один Label, поэтому их три. Четвёртый такой
    // Label есть у пункта списка — с visible false: текст пункта живёт
    // в строке с маркером.
    QList<QObject *> texts;
    for (QObject *obj : body.all("mdText")) {
        if (obj->property("visible").toBool())
            texts.append(obj);
    }
    QCOMPARE(texts.size(), 3);
    const QFont heading = texts.at(0)->property("font").value<QFont>();
    const QFont paragraph = texts.at(1)->property("font").value<QFont>();
    const QFont quote = texts.at(2)->property("font").value<QFont>();
    // Жирный заголовок — ось wght, обычный абзац — ось тела текста.
    QCOMPARE(heading.variableAxisValue(QFont::Tag("wght")), FontRendering::kBoldWeight);
    QCOMPARE(paragraph.variableAxisValue(QFont::Tag("wght")), FontRendering::kTextWeight);
    QCOMPARE(heading.pixelSize(), paragraph.pixelSize() + 4);
    QVERIFY(quote.italic());

    // Пункт списка: маркер в своей колонке, текст — за ним. Строка маркера
    // есть у каждого блока (её прячет visible), поэтому берём видимую.
    QObject *itemRow = nullptr;
    for (QObject *obj : body.all("mdItem")) {
        if (obj->property("visible").toBool())
            itemRow = obj;
    }
    QVERIFY(itemRow);
    QCOMPARE(itemRow->property("x").toReal(), 0.0);
    QString marker;
    for (QObject *obj : itemRow->findChildren<QObject *>()) {
        if (obj->objectName() == QLatin1String("mdMarker"))
            marker = obj->property("text").toString();
    }
    QCOMPARE(marker, QStringLiteral("1."));
    QVERIFY(body.item->implicitHeight() > 0);
    // Блоки не выходят за ленту: ширина делегата — их ширина.
    QCOMPARE(body.item->width(), 360.0);
}

// Код в свёрнутом выводе инструмента обрезается первыми строками (иначе вывод
// `read_file` закрывает собой ленту), а «копировать» отдаёт исходник целиком —
// подсветка и буфер обмена не связаны.
void TestMessageBody::codeBlockClipsInFoldedToolAndCopyGoesBySignal()
{
    QString code;
    for (int i = 1; i <= 30; ++i)
        code += QStringLiteral("line %1\n").arg(i);
    code.chop(1);

    PartHarness body;
    QVERIFY(body.open("MessageBody",
                      {{QStringLiteral("blocks"),
                        QVariantList{QVariantMap{{QStringLiteral("kind"), QStringLiteral("code")},
                                                 {QStringLiteral("text"), code},
                                                 {QStringLiteral("lang"), QStringLiteral("cpp")}}}},
                       {QStringLiteral("isTool"), true},
                       {QStringLiteral("toolExpanded"), false}}));

    QCOMPARE(body.text("mdCodeLang"), QStringLiteral("cpp"));
    QQuickItem *card = qobject_cast<QQuickItem *>(body.child("mdCode"));
    QQuickItem *codeText = qobject_cast<QQuickItem *>(body.child("mdCodeText"));
    QVERIFY(card && codeText);
    QVERIFY2(card->height() > 0, "карточка кода схлопнулась в нулевую высоту");
    QVERIFY2(card->height() < codeText->implicitHeight(),
             qPrintable(QStringLiteral("код не обрезан: %1 из %2 px")
                            .arg(card->height())
                            .arg(codeText->implicitHeight())));

    QSignalSpy copySpy(body.object.get(), SIGNAL(copyRequested(QString)));
    QVERIFY(copySpy.isValid());
    body.click(body.child("mdCopy"));
    QCOMPARE(copySpy.count(), 1);
    QCOMPARE(copySpy.at(0).at(0).toString(), code);
    QVERIFY2(body.visibleOf("mdCopied"), "нет подтверждения «скопировано»");

    // Развёрнутый вывод не обрезается: высота карточки — весь текст и шапка.
    body.object->setProperty("toolExpanded", true);
    QTest::qWait(20);
    QVERIFY(card->height() > codeText->implicitHeight());
}

// Пока парсер не выдал ни одного видимого блока, единственное, что есть, —
// сырой текст. Пустой текст не рисует ничего: «думает» теперь живёт анимацией
// на композере (composerShimmer в ChatPanel), а не строкой в ленте.
void TestMessageBody::rawTextIsTheFallbackWhileThereAreNoBlocks()
{
    PartHarness body;
    QVERIFY(body.open("MessageBody", {{QStringLiteral("text"), QStringLiteral("сырой ответ")},
                                      {QStringLiteral("blocks"), QVariantList{}}}));
    QVERIFY(body.visibleOf("mdRaw"));
    QCOMPARE(body.text("mdRaw"), QStringLiteral("сырой ответ"));
    QVERIFY2(!body.child("mdPending"), "строки «Думает» в теле быть не должно");

    body.object->setProperty("text", QString());
    body.object->setProperty("pending", true);
    QTest::qWait(20);
    QVERIFY2(!body.visibleOf("mdRaw"), "в mdRaw осталось старое «…»");
    QVERIFY2(!body.child("mdPending"), "строка «Думает» вернулась в тело");

    body.object->setProperty("pending", false);
    QTest::qWait(20);
    QVERIFY(!body.visibleOf("mdRaw"));
}

// Вспомогательный: текст в поле — управляемый извне alias, значит у панели
// есть куда подставить вопрос («Спросить об этом», правка вопроса).
static QQuickItem *composerTextArea(PartHarness &field)
{
    QQuickItem *input = qobject_cast<QQuickItem *>(field.child("chatInput"));
    if (!input)
        return nullptr;
    input->forceActiveFocus();
    return input->hasActiveFocus() ? input : nullptr;
}

// Enter отправляет, Shift+Enter ломает строку, Ctrl+Enter тоже: привычка из
// чатов, где Enter — новая строка. Решение уходит сигналом — панель не знает,
// как поле разобрало клавишу.
void TestComposerInput::enterSubmitsAndShiftEnterBreaksLine()
{
    PartHarness field;
    QVERIFY(field.open("ComposerInput"));
    QQuickItem *input = composerTextArea(field);
    QVERIFY2(input, "поле ввода не получило фокус");

    field.object->setProperty("text", QStringLiteral("вопрос"));
    QSignalSpy submitted(field.object.get(), SIGNAL(submitted()));
    QVERIFY(submitted.isValid());

    QTest::keyClick(field.window.get(), Qt::Key_Return);
    QCOMPARE(submitted.count(), 1);

    QTest::keyClick(field.window.get(), Qt::Key_Return, Qt::ShiftModifier);
    QCOMPARE(submitted.count(), 1);
    QVERIFY(field.object->property("text").toString().contains(QLatin1Char('\n')));

    QTest::keyClick(field.window.get(), Qt::Key_Return, Qt::ControlModifier);
    QCOMPARE(submitted.count(), 1);
}

// Открытые подсказки забирают стрелки, Enter и Esc. Границы списка знает
// владелец, поэтому поле сообщает, куда сдвинуть выбор, а не двигает его само.
void TestComposerInput::suggestionsTakeArrowsEnterAndEscape()
{
    PartHarness field;
    const QVariantList items{QVariantMap{{QStringLiteral("title"), QStringLiteral("/explain")},
                                         {QStringLiteral("hint"), QStringLiteral("объяснить")}},
                             QVariantMap{{QStringLiteral("title"), QStringLiteral("/rewrite")},
                                         {QStringLiteral("hint"), QStringLiteral("переписать")}}};
    QVERIFY(field.open("ComposerInput", {{QStringLiteral("suggestOpen"), true},
                                         {QStringLiteral("suggestItems"), items},
                                         {QStringLiteral("suggestIndex"), 1}}));
    QQuickItem *input = composerTextArea(field);
    QVERIFY2(input, "поле ввода не получило фокус");

    QSignalSpy moved(field.object.get(), SIGNAL(suggestionMoved(int)));
    QSignalSpy applied(field.object.get(), SIGNAL(suggestionApplied(int)));
    QSignalSpy dismissed(field.object.get(), SIGNAL(suggestionsDismissed()));
    QVERIFY(moved.isValid() && applied.isValid() && dismissed.isValid());

    QTest::keyClick(field.window.get(), Qt::Key_Down);
    QTest::keyClick(field.window.get(), Qt::Key_Up);
    QCOMPARE(moved.count(), 2);
    QCOMPARE(moved.at(0).at(0).toInt(), 1);
    QCOMPARE(moved.at(1).at(0).toInt(), -1);

    QTest::keyClick(field.window.get(), Qt::Key_Return);
    QCOMPARE(applied.count(), 1);
    QCOMPARE(applied.at(0).at(0).toInt(), 1);
    // Enter при открытых подсказках — выбор, а не отправка вопроса.
    QCOMPARE(field.object->property("text").toString(), QString());

    QTest::keyClick(field.window.get(), Qt::Key_Escape);
    QCOMPARE(dismissed.count(), 1);
}

// Ctrl+V с файлом в буфере — вложение, а не текст: картинку в поле не вставить,
// а путь файла — не вопрос. Alt — обходной путь «нужен текст» (Ctrl+Alt+V).
void TestComposerInput::fileInClipboardTurnsCtrlVIntoAttachment()
{
    PartHarness field;
    QVERIFY(field.open("ComposerInput", {{QStringLiteral("clipboardHasAttachment"), true}}));
    QQuickItem *input = composerTextArea(field);
    QVERIFY2(input, "поле ввода не получило фокус");

    QSignalSpy attached(field.object.get(), SIGNAL(attachFromClipboardRequested()));
    QVERIFY(attached.isValid());

    QTest::keyClick(field.window.get(), Qt::Key_V, Qt::ControlModifier);
    QCOMPARE(attached.count(), 1);

    // Тот же Ctrl+V, но «нужен текст»: сигнала нет, вставку делает само поле.
    QTest::keyClick(field.window.get(), Qt::Key_V, Qt::ControlModifier | Qt::AltModifier);
    QCOMPARE(attached.count(), 1);

    // В буфере ничего нет — Ctrl+V остаётся обычной вставкой текста.
    field.object->setProperty("clipboardHasAttachment", false);
    QTest::keyClick(field.window.get(), Qt::Key_V, Qt::ControlModifier);
    QCOMPARE(attached.count(), 1);
}

// Поле растёт от одной строки до десяти, дальше — скролл: композер не должен
// съедать ленту, а пустая строка в простое не держит лишнюю высоту.
void TestComposerInput::heightGrowsToTenLines()
{
    PartHarness field;
    QVERIFY(field.open("ComposerInput"));
    const qreal oneLine = field.item->implicitHeight();
    QVERIFY2(oneLine > 0, "пустое поле схлопнулось в нулевую высоту");

    field.object->setProperty("text", QStringLiteral("раз\nдва\nтри"));
    QTRY_VERIFY(field.item->implicitHeight() > oneLine);
    const qreal threeLines = field.item->implicitHeight();

    QString manyLines;
    for (int i = 0; i < 40; ++i)
        manyLines += QStringLiteral("строка %1\n").arg(i);
    field.object->setProperty("text", manyLines);
    QTRY_VERIFY(field.item->implicitHeight() > threeLines);

    const qreal lineHeight = field.item->property("lineHeight").toReal();
    QVERIFY(lineHeight > 0);
    QVERIFY2(field.item->implicitHeight() <= lineHeight * 10 + 1,
             qPrintable(QStringLiteral("поле выросло до %1 px при потолке %2 px")
                            .arg(field.item->implicitHeight())
                            .arg(lineHeight * 10)));
}

// Список подсказок: больше шести строк над карточкой всё равно не видно,
// поэтому высота упирается в шесть.
void TestComposerSuggest::heightCapsAtSixRowsAndTitlesCome()
{
    QVariantList items;
    for (int i = 0; i < 8; ++i) {
        items.append(QVariantMap{{QStringLiteral("title"), QStringLiteral("/команда%1").arg(i)},
                                 {QStringLiteral("hint"), QStringLiteral("подсказка %1").arg(i)}});
    }

    PartHarness popup;
    QVERIFY(popup.open("ComposerSuggest",
                       {{QStringLiteral("open"), true}, {QStringLiteral("items"), items}}));
    QCOMPARE(popup.item->height(), 6 * 26 + 8.0);

    // Первая строка — заголовок и подсказка из модели, а не пустой прямоугольник.
    const QList<QObject *> titles = popup.all("composerSuggestTitle");
    QVERIFY(!titles.isEmpty());
    QCOMPARE(titles.first()->property("text").toString(), QStringLiteral("/команда0"));

    // Две подсказки — высота по числу строк, а не по потолку.
    popup.object->setProperty("items", QVariantList{items.at(0), items.at(1)});
    QTest::qWait(20);
    QCOMPARE(popup.item->height(), 2 * 26 + 8.0);

    // Закрытый список места не держит.
    popup.object->setProperty("open", false);
    QTest::qWait(20);
    QVERIFY(!popup.visibleOf("composerSuggest"));
}

// Выбор уходит сигналом (стрелками управляет поле), а подсветка ходит по
// currentIndex — мышь и клавиатура не расходятся.
void TestComposerSuggest::pickedGoesBySignalAndHighlightFollowsIndex()
{
    const QVariantList items{QVariantMap{{QStringLiteral("title"), QStringLiteral("/explain")}},
                             QVariantMap{{QStringLiteral("title"), QStringLiteral("/rewrite")}}};
    PartHarness popup;
    QVERIFY(popup.open("ComposerSuggest", {{QStringLiteral("open"), true},
                                           {QStringLiteral("items"), items},
                                           {QStringLiteral("currentIndex"), 0}}));

    QList<QObject *> rows = popup.all("composerSuggestRow");
    QVERIFY2(rows.size() >= 2, qPrintable(QStringLiteral("строк в списке: %1").arg(rows.size())));
    const QColor highlighted = rows.at(0)->property("color").value<QColor>();
    const QColor plain = rows.at(1)->property("color").value<QColor>();
    QVERIFY2(highlighted != plain, "подсветка выбранной строки не отличается от остальных");

    popup.object->setProperty("currentIndex", 1);
    QTest::qWait(20);
    rows = popup.all("composerSuggestRow");
    QCOMPARE(rows.at(1)->property("color").value<QColor>(), highlighted);
    QCOMPARE(rows.at(0)->property("color").value<QColor>(), plain);

    QSignalSpy picked(popup.object.get(), SIGNAL(picked(int)));
    QVERIFY(picked.isValid());
    popup.click(rows.at(0));
    QCOMPARE(picked.count(), 1);
    QCOMPARE(picked.at(0).at(0).toInt(), 0);
}

// Поиск по переписке и чип выделения живут в панели чата: проверяются без
// окна, как карточка вопроса (PromptCard) и таблица (ChatTable).
class TestChatFind : public QObject
{
    Q_OBJECT

private slots:
    void searchBarOpensAndCloses();
    void pinnedSelectionBecomesChip();
    // «Спросить об этом» из панели «Проблемы»: путь, строка и текст
    // диагностики становятся контекстом шага (чип + подставленный вопрос).
    void diagnosticBecomesPinnedSelection();
    void diagnosticsPanelAsksAboutRow();
};

// Поиск по переписке: полоска над лентой не занимает место, пока её не позвали,
// а пустой запрос не считается найденным. Совпадения считает контроллер.
void TestChatFind::searchBarOpensAndCloses()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import ChuiIde\nChatPanel {}\n"), QUrl());
    std::unique_ptr<QObject> panel(component.create());
    QVERIFY2(panel, qUtf8Printable(component.errorString()));

    auto *bar = panel->findChild<QObject *>(QStringLiteral("chatSearchBar"));
    QVERIFY2(bar, "в панели нет полоски поиска");
    QCOMPARE(bar->property("visible").toBool(), false);
    QCOMPARE(bar->property("height").toReal(), 0.0);

    QVERIFY(QMetaObject::invokeMethod(panel.get(), "openSearch"));
    QCOMPARE(bar->property("visible").toBool(), true);
    // Пустое поле — не «найдено всё»: счётчика нет вовсе.
    QCOMPARE(panel->property("searchCountText").toString(), QString());

    QVERIFY(QMetaObject::invokeMethod(panel.get(), "closeSearch"));
    QCOMPARE(bar->property("visible").toBool(), false);
    QCOMPARE(panel->property("searchHitRow").toInt(), -1);
}

// Выделение из меню редактора (ChatPanel.askAboutSelection): чип показывает,
// о чём спросят, и снимается крестиком.
void TestChatFind::pinnedSelectionBecomesChip()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import ChuiIde\nChatPanel {}\n"), QUrl());
    std::unique_ptr<QObject> panel(component.create());
    QVERIFY2(panel, qUtf8Printable(component.errorString()));

    const QVariantMap selection{{QStringLiteral("path"), QStringLiteral("/tmp/proj/a.cpp")},
                                {QStringLiteral("from"), 12},
                                {QStringLiteral("to"), 20},
                                {QStringLiteral("empty"), false},
                                {QStringLiteral("text"), QStringLiteral("int x;")}};
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "askAboutSelection",
                                      Q_ARG(QVariant, QVariant::fromValue(selection))));
    QCOMPARE(panel->property("selectionChipLabel").toString(),
             QStringLiteral("выделено: a.cpp:12–20"));

    auto *chip = panel->findChild<QObject *>(QStringLiteral("composerSelectionChip"));
    QVERIFY2(chip, "в композере нет чипа выделения");
    QCOMPARE(chip->property("visible").toBool(), true);

    // Крестик чипа снимает выделение: «об этом» больше не про что.
    QVERIFY(QMetaObject::invokeMethod(chip, "removed"));
    QCOMPARE(chip->property("visible").toBool(), false);
    QCOMPARE(panel->property("selectionChipLabel").toString(), QString());
}

// «Спросить об этом» из «Проблем»: вместо текста выделения едет сама
// диагностика, а в композер подставляется вопрос про это место.
void TestChatFind::diagnosticBecomesPinnedSelection()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import ChuiIde\nChatPanel {}\n"), QUrl());
    std::unique_ptr<QObject> panel(component.create());
    QVERIFY2(panel, qUtf8Printable(component.errorString()));

    const QVariantMap info{
        {QStringLiteral("path"), QStringLiteral("/tmp/proj/a.cpp")},
        {QStringLiteral("line"), 7},
        {QStringLiteral("diagnostic"), QStringLiteral("ошибка (clangd): expected ';'")}};
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "askAboutDiagnostic",
                                      Q_ARG(QVariant, QVariant::fromValue(info))));

    // Строка — с единицы: чип говорит то же, что и панель «Проблемы».
    QCOMPARE(panel->property("selectionChipLabel").toString(), QStringLiteral("выделено: a.cpp:7"));
    const QVariantMap pinned = panel->property("pinnedSelection").toMap();
    QCOMPARE(pinned.value(QStringLiteral("diagnostic")).toString(),
             QStringLiteral("ошибка (clangd): expected ';'"));

    // Вопрос уже в поле ввода: набирать его заново не надо.
    auto *input = panel->findChild<QObject *>(QStringLiteral("chatInput"));
    QVERIFY2(input, "в композере нет поля ввода");
    QVERIFY(input->property("text").toString().contains(QStringLiteral("починить")));
}

// Панель «Проблемы» сама в чат не ходит: она отдаёт сигнал (его ловит Main),
// а строку и тяжесть собирает её же функция.
void TestChatFind::diagnosticsPanelAsksAboutRow()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QFileInfo(dir.filePath(QStringLiteral("src/a.cpp"))).absoluteFilePath();

    DiagnosticsModel model;
    model.setRootPath(dir.path());
    QVariantMap error;
    error.insert(QStringLiteral("line"), 3);
    error.insert(QStringLiteral("severity"), 1);
    error.insert(QStringLiteral("message"), QStringLiteral("expected ';'"));
    error.insert(QStringLiteral("source"), QStringLiteral("clangd"));
    model.setFileDiagnostics(path, {error});

    // Панель показывает дерево: строка 0 — папка, строка 1 — файл, строка 2 —
    // сама проблема. В чат едет она.
    DiagnosticsGroupsModel groups(&model);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import ChuiIde\nDiagnosticsPanel {}\n"), QUrl());
    std::unique_ptr<QObject> panel(component.create());
    QVERIFY2(panel, qUtf8Printable(component.errorString()));
    panel->setProperty("model", QVariant::fromValue(static_cast<QObject *>(&groups)));

    QSignalSpy asked(panel.get(), SIGNAL(askRequested(QString, int, QString)));
    QVERIFY(asked.isValid());
    QVERIFY(QMetaObject::invokeMethod(panel.get(), "askRow", Q_ARG(QVariant, QVariant(2))));
    QCOMPARE(asked.count(), 1);
    const QList<QVariant> args = asked.at(0);
    QCOMPARE(args.at(0).toString(), path);
    // Строка — с единицы (LSP считает с нуля).
    QCOMPARE(args.at(1).toInt(), 4);
    QCOMPARE(args.at(2).toString(), QStringLiteral("ошибка (clangd): expected ';'"));
}

// ── отпечаток вида ленты ─────────────────────────────────────────────────────
// Снимки ленты (tools/scenarios/chat-feed*.jsonl и эталоны в
// tools/baselines/offscreen) ловят пиксели, а этот набор — устройство вида:
// кегль и интерлиньяж, холодный тон своего пузыря, шину и светодиод карточек,
// форму пилюль. Числа тут — контракт, а не вкус: 12 px с интерлиньяжем 1.0
// уже проигрывали читаемости, и вернуть их молча нельзя.
namespace {

// Токены темы читаются тем же движком, что и вёрстка: сверять константу в
// тесте с константой в QML бессмысленно, а так проверяется то, что видит
// компонент.
class ThemeProbe
{
public:
    ThemeProbe()
    {
        m_component.setData(
            QByteArrayLiteral("import QtQuick\n"
                              "import ChuiIde\n"
                              "QtObject {\n"
                              "    readonly property int fontSize: Theme.chatFontSize\n"
                              "    readonly property real lineHeight: Theme.chatLineHeight\n"
                              "    readonly property real paragraphGap: Theme.chatParagraphGap\n"
                              "    readonly property color bubble: Theme.chatBubble\n"
                              "    readonly property color canvas: Theme.surfaceContent\n"
                              "    readonly property color rail: Theme.chatCodeRail\n"
                              "    readonly property color ledOk: Theme.chatLedOk\n"
                              "    readonly property color ledFail: Theme.chatLedFail\n"
                              "    readonly property string monoFont: Theme.monoFont\n"
                              "}\n"),
            QUrl());
        m_object.reset(m_component.create());
    }

    bool ok() const { return m_object != nullptr; }
    QString errorString() const { return m_component.errorString(); }
    QObject *object() const { return m_object.get(); }

private:
    QQmlEngine m_engine;
    QQmlComponent m_component{&m_engine};
    std::unique_ptr<QObject> m_object;
};

bool isMono(const QObject *item)
{
    if (!item)
        return false;
    return item->property("font").value<QFont>().family().contains(QStringLiteral("Mono"),
                                                                   Qt::CaseInsensitive);
}

} // namespace

class TestFeedLook : public QObject
{
    Q_OBJECT

private slots:
    void tokensStayReadable();
    void toolCardShowsOutcomeByRailAndLed();
    void codeBlockIsConsoleInline();
    void questionActionsArePills();
};

void TestFeedLook::tokensStayReadable()
{
    ThemeProbe probe;
    QVERIFY2(probe.ok(), qUtf8Printable(probe.errorString()));
    QObject *t = probe.object();

    // Кегль: 12 — плотная лента (кегль уменьшен владельцем с 13), но ниже
    // 12 px текст ответа уже не читается. Интерлиньяж 1.0 — тоже осознанно:
    // ниже единицы строки наезжают друг на друга.
    const int fontSize = t->property("fontSize").toInt();
    QVERIFY2(fontSize >= 12,
             qPrintable(QStringLiteral("кегль ленты снова мелкий: %1").arg(fontSize)));
    const qreal lineHeight = t->property("lineHeight").toReal();
    QVERIFY2(lineHeight >= 1.0, qPrintable(QStringLiteral("интерлиньяж: %1").arg(lineHeight)));
    QVERIFY2(t->property("paragraphGap").toReal() > 0, "абзацы снова липнут друг к другу");

    // Свой пузырь — ровный серый: холодный тон с него снят (акцентная заливка
    // перетягивала глаз с ответа), но полотну он не равен и светлее его —
    // иначе край пузыря держит одна кромка.
    const QColor bubble = t->property("bubble").value<QColor>();
    const QColor canvas = t->property("canvas").value<QColor>();
    QVERIFY2(bubble != canvas, "пузырь слился с полотном ленты");
    QVERIFY2(bubble.blue() - bubble.red() <= 12 && bubble.red() - bubble.blue() <= 12,
             "пузырь снова красится в акцент");
    QVERIFY2(bubble.lightness() > canvas.lightness(), "пузырь темнее полотна ленты");

    // Шина блока кода и светодиоды — цветные, а не серые: этим лента и
    // читается как пульт. Шину ответа из ленты убрали (в ленте осталась шина
    // исхода у карточки вызова), поэтому синий волосок проверяем по коду.
    const QColor rail = t->property("rail").value<QColor>();
    QVERIFY(rail.alpha() > 0 && rail.blue() > rail.red());
    const QColor ok = t->property("ledOk").value<QColor>();
    const QColor fail = t->property("ledFail").value<QColor>();
    QVERIFY2(ok.green() > ok.red(), "светодиод успеха не зелёный");
    QVERIFY2(fail.red() > fail.green(), "светодиод сбоя не красный");
    QVERIFY(!t->property("monoFont").toString().isEmpty());
}

void TestFeedLook::toolCardShowsOutcomeByRailAndLed()
{
    PartHarness card;
    QVERIFY(card.open("ToolCallCard", {{QStringLiteral("name"), QStringLiteral("read_file")},
                                       {QStringLiteral("summary"), QStringLiteral("src/main.cpp")},
                                       {QStringLiteral("msText"), QStringLiteral("12 мс")}}));

    QQuickItem *rail = qobject_cast<QQuickItem *>(card.child("toolCardRail"));
    QQuickItem *led = qobject_cast<QQuickItem *>(card.child("toolCardLed"));
    QVERIFY2(rail && led, "у карточки вызова нет шины исхода или светодиода");
    QVERIFY2(rail->height() > 0 && rail->width() > 0, "шина схлопнулась в ноль");

    const QColor okLed = led->property("color").value<QColor>();
    QVERIFY2(okLed.green() > okLed.red(), "успех не зелёный");
    QCOMPARE(rail->property("color").value<QColor>(), okLed);

    // Шина держит левую ось и не наезжает на шапку: она левее столбца.
    QQuickItem *header = qobject_cast<QQuickItem *>(card.child("toolCardHeader"));
    QVERIFY(header);
    const qreal railRight = rail->mapToItem(card.item, QPointF(rail->width(), 0)).x();
    const qreal headerLeft = header->mapToItem(card.item, QPointF(0, 0)).x();
    QVERIFY2(railRight <= headerLeft,
             qPrintable(
                 QStringLiteral("шина (%1) залезла на шапку (%2)").arg(railRight).arg(headerLeft)));

    // Имя инструмента и время — моноширинные: это строка пульта, а не прозы.
    QVERIFY2(isMono(card.child("toolCardName")), "имя инструмента не моноширинное");

    // Сбой — тот же знак, но красный: исход видно до чтения шапки.
    PartHarness failed;
    QVERIFY(failed.open("ToolCallCard", {{QStringLiteral("name"), QStringLiteral("run_command")},
                                         {QStringLiteral("summary"), QStringLiteral("exit 1")},
                                         {QStringLiteral("msText"), QStringLiteral("40 мс")},
                                         {QStringLiteral("ok"), false}}));
    QQuickItem *failLed = qobject_cast<QQuickItem *>(failed.child("toolCardLed"));
    QQuickItem *failRail = qobject_cast<QQuickItem *>(failed.child("toolCardRail"));
    QVERIFY(failLed && failRail);
    const QColor failColor = failLed->property("color").value<QColor>();
    QVERIFY2(failColor.red() > failColor.green(), "сбой не красный");
    QCOMPARE(failRail->property("color").value<QColor>(), failColor);
}

void TestFeedLook::codeBlockIsConsoleInline()
{
    PartHarness body;
    QVERIFY(body.open("MessageBody",
                      {{QStringLiteral("blocks"),
                        QVariantList{QVariantMap{{QStringLiteral("kind"), QStringLiteral("code")},
                                                 {QStringLiteral("lang"), QStringLiteral("cpp")},
                                                 {QStringLiteral("text"),
                                                  QStringLiteral("int a = 1;\nint b = 2;\n")}}}}},
                      480));

    QQuickItem *card = qobject_cast<QQuickItem *>(body.child("mdCode"));
    QQuickItem *rail = qobject_cast<QQuickItem *>(body.child("mdCodeRail"));
    QVERIFY2(card && rail, "блок кода потерял шину языка");

    // Радиус — как у карточек ленты: код и карточка вызова читаются одним
    // семейством, а не разными ступенями скругления.
    QVERIFY2(
        card->property("radius").toReal() >= 8,
        qPrintable(QStringLiteral("радиус блока кода: %1").arg(card->property("radius").toReal())));

    // Шина левее текста, а не под ним.
    QQuickItem *code = qobject_cast<QQuickItem *>(body.child("mdCodeText"));
    QVERIFY(code);
    const qreal railRight = rail->mapToItem(card, QPointF(rail->width(), 0)).x();
    const qreal codeLeft = code->mapToItem(card, QPointF(0, 0)).x();
    QVERIFY2(
        railRight <= codeLeft,
        qPrintable(QStringLiteral("шина (%1) налезла на код (%2)").arg(railRight).arg(codeLeft)));

    // Язык блока — моноширинный: это ярлык консоли, а не абзац.
    QVERIFY2(isMono(body.child("mdCodeLang")), "язык блока не моноширинный");
}

void TestFeedLook::questionActionsArePills()
{
    PartHarness actions;
    QVERIFY(actions.open("QuestionActions"));

    QQuickItem *edit = qobject_cast<QQuickItem *>(actions.child("questionEdit"));
    QVERIFY(edit);
    QQuickItem *pill = edit->parentItem();
    QVERIFY(pill);

    // «Править» — иконка, как «копировать» и «ещё раз»: подпись осталась в
    // дереве только для драйвера и тестов, поэтому кнопка — кружок 22×22, а
    // не пилюля по ширине слова.
    QCOMPARE(edit->opacity(), 0.0);
    QVERIFY2(qAbs(pill->width() - 22) < 0.51 && qAbs(pill->height() - 22) < 0.51,
             qPrintable(QStringLiteral("кнопка «править» %1×%2 вместо 22×22")
                            .arg(pill->width())
                            .arg(pill->height())));

    // Подпись — моноширинная с разрядкой: как метка пульта.
    QVERIFY2(isMono(edit), "подпись кнопки не моноширинная");
    QVERIFY2(edit->property("font").value<QFont>().letterSpacing() > 0,
             "у подписи кнопки нет разрядки");
}

// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestPromptCard(int argc, char **argv)
{
    TestPromptCard test;
    return QTest::qExec(&test, argc, argv);
}

int runTestMarkdown(int argc, char **argv)
{
    TestMarkdown test;
    return QTest::qExec(&test, argc, argv);
}

int runTestChatTable(int argc, char **argv)
{
    TestChatTable test;
    return QTest::qExec(&test, argc, argv);
}

int runTestToolCallCard(int argc, char **argv)
{
    TestToolCallCard test;
    return QTest::qExec(&test, argc, argv);
}

int runTestGroupCallCard(int argc, char **argv)
{
    TestGroupCallCard test;
    return QTest::qExec(&test, argc, argv);
}

int runTestQuestionActions(int argc, char **argv)
{
    TestQuestionActions test;
    return QTest::qExec(&test, argc, argv);
}

int runTestMessageBody(int argc, char **argv)
{
    TestMessageBody test;
    return QTest::qExec(&test, argc, argv);
}

int runTestComposerInput(int argc, char **argv)
{
    TestComposerInput test;
    return QTest::qExec(&test, argc, argv);
}

int runTestComposerSuggest(int argc, char **argv)
{
    TestComposerSuggest test;
    return QTest::qExec(&test, argc, argv);
}
int runTestPill(int argc, char **argv)
{
    TestPill test;
    return QTest::qExec(&test, argc, argv);
}

int runTestChatFind(int argc, char **argv)
{
    TestChatFind test;
    return QTest::qExec(&test, argc, argv);
}

int runTestFeedLook(int argc, char **argv)
{
    TestFeedLook test;
    return QTest::qExec(&test, argc, argv);
}
} // namespace test_support

#include "ChatUiTests.moc"