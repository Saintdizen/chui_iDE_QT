// Чат глазами QML, но без глаз человека: пилюля композера, разметка ответа
// (Markdown), поле ввода с подсказками и поиск по переписке — на тех же
// qml-файлах, что в приложении, в настоящем окне offscreen. Саму ленту рисует
// HTML-страница (ChatFeedHtml), её разметку проверяет ChatFeedTests.
//
// Помощников из TestSupport.h тут нет: вёрстка проверяется экземплярами
// компонентов, а не файлами на диске.

#include "TestCommon.h"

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
// и код проверяются без QML — по картам, из которых ChatFeedHtml собирает
// разметку строки.
class TestMarkdown : public QObject
{
    Q_OBJECT

private slots:
    void tableBecomesCellBlock();
    void tableKeepsCodeSpanIntact();
    void pipesWithoutDelimiterStayText();
    void ruleAfterParagraphStaysRule();
    void indentedLineContinuesItem();
    // Служебные обёртки inline-кода из ответа модели вычищаются, а не
    // подменяются чужим code-span’ом; ячейки таблицы экранированы.
    void inlineCodeTokensFromAnswerAreStripped();
    void tableCellsAreEscaped();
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
    // Ячейка — готовый html: инлайн-код и жирный приходят разметкой.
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

void TestMarkdown::inlineCodeTokensFromAnswerAreStripped()
{
    // В ответе есть code-span и рядом «токены» из тех же \x01/\x02, которыми
    // разметка прячет код. Такой ввод подменялся чужим code-span’ом или
    // стирался: теперь служебные символы вычищает escape(). Строку собираем из
    // QChar, а не литерой «\x010»: в C++ это hex-escape до 0x10.
    const QString open = QString(QChar(0x01));
    const QString close = QString(QChar(0x02));
    const QVariantList blocks =
        Markdown::blocks(QStringLiteral("`int a = 1;` и ") + open + QStringLiteral("0") + close +
                         QStringLiteral(" и ещё ") + open + QStringLiteral("текст") + close);

    QCOMPARE(blocks.size(), 1);
    const QString html = blocks.at(0).toMap().value(QStringLiteral("html")).toString();
    QVERIFY2(!html.contains(open), qPrintable(html));
    QVERIFY2(!html.contains(close), qPrintable(html));
    // Начало абзаца не теряется, code-span на месте, а «токен» из ответа
    // остался просто буквой «0».
    QVERIFY2(html.contains(QStringLiteral("<span")), qPrintable(html));
    QVERIFY2(html.contains(QStringLiteral("int a = 1;")), qPrintable(html));
    QVERIFY2(html.contains(QStringLiteral(" и 0 и ещё текст")), qPrintable(html));

    // Текст до первого спецсимвола раньше терялся целиком: цикл escape()
    // начинался с него же и не копировал начальный прогон.
    QCOMPARE(Markdown::inlineHtml(QStringLiteral("a<b & c")), QStringLiteral("a&lt;b &amp; c"));
}

void TestMarkdown::tableCellsAreEscaped()
{
    // Контракт «ячейка таблицы — готовый html из Markdown»: ChatFeedHtml кладёт
    // её в разметку без экранирования, значит тег из ответа не должен пройти.
    const QVariantList blocks = Markdown::blocks(
        QStringLiteral("| a | b |\n| --- | --- |\n| <img src=x onerror=alert(1)> | текст |\n"));

    QCOMPARE(blocks.size(), 1);
    const QVariantMap table = blocks.at(0).toMap();
    const QVariantList rows = table.value(QStringLiteral("rows")).toList();
    QCOMPARE(rows.size(), 1);
    const QVariantList row = rows.at(0).toList();
    const QString cell = row.at(0).toString();
    QVERIFY2(!cell.contains(QStringLiteral("<img")), qPrintable(cell));
    QVERIFY2(cell.contains(QStringLiteral("&lt;img")), qPrintable(cell));
}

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
// окна, экземпляром ChatPanel.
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

// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestMarkdown(int argc, char **argv)
{
    TestMarkdown test;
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
} // namespace test_support

#include "ChatUiTests.moc"