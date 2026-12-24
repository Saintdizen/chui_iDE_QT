// Окно и его части: разделы настроек, меню, полоса вкладок, статусбар,
// контекстное меню вкладки и ссылки «файл:строка» в выводе, ярлыки при русской
// раскладке. Всё на настоящих qml-файлах приложения, окно — offscreen.

#include "TestCommon.h"
#include "TestSupport.h"

#include <QWheelEvent>

using namespace test_support;

// ── Окно настроек: разделы ───────────────────────────────────────────────────
// Проверяется на тех же qml-файлах, что в приложении, и на настоящем окне
// (offscreen): Popup без окна не открывается, а сброс раздела живёт в onOpened,
// поэтому без открытия его не увидеть. Что смотрим: openSection (его зовут
// хуки отладочных снимков) открывает нужный раздел, обычное открытие — всегда
// первый, а стрелки и Tab листают список (раньше по нему ходили только мышью).
namespace {
struct SettingsWindow
{
    QQmlEngine engine;
    QQuickWindow window;
    QObject *dialog = nullptr;
    QVariantList sections;

    bool open()
    {
        // Контроллер в приложении приходит свойствами (Main → SettingsDialog →
        // страницы), и без него страницы показывают пустые черновики — именно
        // то, что нужно тесту разделов: ни lsp.ini, ни python.ini не читаются.
        QQmlComponent component(&engine);
        component.setData(
            QByteArrayLiteral("import QtQuick\n"
                              "import ChuiIde\n"
                              "Item {\n"
                              "    width: 900; height: 700\n"
                              "    SettingsDialog { objectName: \"settingsDialog\" }\n"
                              "}\n"),
            QUrl());
        QQuickItem *root = qobject_cast<QQuickItem *>(component.create());
        if (!root) {
            qWarning("SettingsDialog: %s", qUtf8Printable(component.errorString()));
            return false;
        }
        root->setParentItem(window.contentItem());
        dialog = root->findChild<QObject *>(QStringLiteral("settingsDialog"));
        if (!dialog) {
            qWarning("SettingsDialog: окно не создалось");
            return false;
        }
        sections = dialog->property("sections").toList();
        window.resize(900, 700);
        window.show();
        QCoreApplication::processEvents();
        return true;
    }

    int currentSection() const { return dialog->property("currentSection").toInt(); }

    // Ключ выбранного раздела: именно его видят снаружи (снимки, отладка).
    QString currentKey() const
    {
        const int index = currentSection();
        if (index < 0 || index >= sections.size())
            return QString();
        return sections.at(index).toMap().value(QStringLiteral("key")).toString();
    }

    bool openSection(const QString &key)
    {
        const bool ok = QMetaObject::invokeMethod(dialog, "openSection", Q_ARG(QVariant, key));
        QCoreApplication::processEvents();
        return ok;
    }
};
} // namespace

class TestSettingsDialog : public QObject
{
    Q_OBJECT

private slots:
    void opensOnRequestedSection();
    void plainOpenStartsAtFirstSection();
    void keyboardWalksSections();
    void editorPageScrolls();
};

void TestSettingsDialog::opensOnRequestedSection()
{
    SettingsWindow window;
    QVERIFY(window.open());
    QCOMPARE(window.sections.size(), 4);
    QCOMPARE(window.currentKey(), QStringLiteral("lsp"));

    // Хуки снимков зовут именно так: openSection(key) — и нужный раздел виден
    // сразу, без кликов. Неизвестный ключ — не ошибка, а первый раздел.
    QVERIFY(window.openSection(QStringLiteral("ai")));
    QCOMPARE(window.currentKey(), QStringLiteral("ai"));
    QVERIFY(window.openSection(QStringLiteral("python")));
    QCOMPARE(window.currentKey(), QStringLiteral("python"));
    // Четвёртый раздел — «Редактор»: шрифт, перенос строк и шаг отступа.
    QVERIFY(window.openSection(QStringLiteral("editor")));
    QCOMPARE(window.currentKey(), QStringLiteral("editor"));
    QVERIFY(window.openSection(QStringLiteral("нет-такого")));
    QCOMPARE(window.currentKey(), QStringLiteral("lsp"));
}

void TestSettingsDialog::plainOpenStartsAtFirstSection()
{
    SettingsWindow window;
    QVERIFY(window.open());
    QVERIFY(window.openSection(QStringLiteral("ai")));
    QCOMPARE(window.currentKey(), QStringLiteral("ai"));

    // Закрыли на AI и открыли заново через «Настройки…»/Ctrl+, (просто open):
    // окно показывает первый раздел, а не тот, на котором его закрыли.
    QVERIFY(QMetaObject::invokeMethod(window.dialog, "close"));
    QCoreApplication::processEvents();
    QVERIFY(QMetaObject::invokeMethod(window.dialog, "open"));
    QCoreApplication::processEvents();
    QCOMPARE(window.currentKey(), QStringLiteral("lsp"));
}

// Раздел «Редактор» длиннее окна настроек: поля обязаны прокручиваться
// колесом и полосой, а не упираться в нижний край.
void TestSettingsDialog::editorPageScrolls()
{
    SettingsWindow window;
    QVERIFY(window.open());
    QVERIFY(window.openSection(QStringLiteral("editor")));
    QCoreApplication::processEvents();

    auto *flick = qobject_cast<QQuickItem *>(
        window.dialog->findChild<QObject *>(QStringLiteral("editorSettingsFlick")));
    QVERIFY(flick);
    const qreal contentHeight = flick->property("contentHeight").toReal();
    QVERIFY2(flick->height() > 0, "у прокрутки раздела нет высоты");
    QVERIFY2(contentHeight > flick->height(),
             qPrintable(QStringLiteral("раздел «Редактор» не длиннее окна: %1 <= %2")
                            .arg(contentHeight)
                            .arg(flick->height())));
    QCOMPARE(flick->property("contentY").toReal(), 0.0);

    // Колесо — над левым краем листа: там подписи, а не поля. Ждём кадр:
    // AppFlickable листает сразу, но раскладке и полосе нужен кадр.
    const QPoint point = flick->mapToScene(QPointF(20, flick->height() / 2)).toPoint();
    for (int i = 0; i < 3; ++i) {
        QWheelEvent wheel(QPointF(point), QPointF(window.window.mapToGlobal(point)),
                          QPoint(0, -120), QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&window.window, &wheel);
        QTest::qWait(40);
    }
    const qreal y = flick->property("contentY").toReal();
    QVERIFY2(y > 0.0, "колесо не листает раздел «Редактор»");
    QVERIFY2(y <= contentHeight - flick->height() + 0.5, "прокрутка ушла за край содержимого");
}

void TestSettingsDialog::keyboardWalksSections()
{
    SettingsWindow window;
    QVERIFY(window.open());
    QVERIFY(QMetaObject::invokeMethod(window.dialog, "open"));
    QCoreApplication::processEvents();
    QCOMPARE(window.currentKey(), QStringLiteral("lsp"));

    // Стрелки и Tab листают разделы, за края список не выходит.
    QTest::keyClick(&window.window, Qt::Key_Down);
    QCOMPARE(window.currentKey(), QStringLiteral("python"));
    QTest::keyClick(&window.window, Qt::Key_Down);
    QCOMPARE(window.currentKey(), QStringLiteral("ai"));
    QTest::keyClick(&window.window, Qt::Key_Down);
    QCOMPARE(window.currentKey(), QStringLiteral("editor"));
    QTest::keyClick(&window.window, Qt::Key_Down);
    QCOMPARE(window.currentKey(), QStringLiteral("editor"));
    QTest::keyClick(&window.window, Qt::Key_Up);
    QCOMPARE(window.currentKey(), QStringLiteral("ai"));
    QTest::keyClick(&window.window, Qt::Key_Backtab);
    QCOMPARE(window.currentKey(), QStringLiteral("python"));
    QTest::keyClick(&window.window, Qt::Key_Tab);
    QCOMPARE(window.currentKey(), QStringLiteral("ai"));
}

// Строки гамбургер-меню рисует один компонент на оба уровня — MenuList:
// верхний список разделов и подменю раздела. Проверяем, что записи доходят до
// строк (у раздела есть пункты — значит, угол подменю; у пункта — сочетание
// клавиш), и что высота списка считается по тем же строкам: по ней
// submenuPopup в Main.qml решает, влезает ли подменю в окно.
class TestMenuList : public QObject
{
    Q_OBJECT

private slots:
    void rowsComeFromItems();
    void checkableRowsCarryTheirFlag();
    void pathRowsElideFromLeft();
};

void TestMenuList::rowsComeFromItems()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(
        QByteArrayLiteral("import QtQuick\n"
                          "import ChuiIde\n"
                          "MenuList {\n"
                          "    width: 240\n"
                          "    items: [\n"
                          "        { t: 'Файл', items: [{ t: 'Сохранить', k: 'Ctrl+S',"
                          " a: 'save' }] },\n"
                          "        { sep: true },\n"
                          "        { t: 'Выход', k: '', a: 'quit' }\n"
                          "    ]\n"
                          "}\n"),
        QUrl());
    QScopedPointer<QObject> object(component.create());
    QVERIFY2(object, qPrintable(component.errorString()));

    auto *item = qobject_cast<QQuickItem *>(object.data());
    QVERIFY(item);
    // Окно нужно настоящее: HoverHandler/TapHandler строк живут только в окне.
    QQuickWindow window;
    window.resize(320, 240);
    item->setParentItem(window.contentItem());
    window.show();
    QCoreApplication::processEvents();

    // Строки делегата, а не сам Repeater: он тоже ребёнок Column.
    QList<QQuickItem *> rows;
    for (QQuickItem *child : item->childItems()) {
        if (child->property("isSeparator").isValid())
            rows.append(child);
    }
    QCOMPARE(rows.size(), 3);

    // Раздел верхнего уровня: текст из записи, пункты — в items (угол подменю).
    QCOMPARE(rows.at(0)->property("label").toString(), QStringLiteral("Файл"));
    QVERIFY(rows.at(0)->property("hasSubmenu").toBool());
    QCOMPARE(rows.at(0)->height(), 28.0);

    // Разделитель ниже пункта и ничего не выбирает.
    QCOMPARE(rows.at(1)->height(), 9.0);
    QVERIFY(!rows.at(1)->property("selectable").toBool());

    // Пункт без пунктов внутри (в подменю такие) — без угла, без клавиши.
    QVERIFY(!rows.at(2)->property("hasSubmenu").toBool());
    QCOMPARE(rows.at(2)->property("keys").toString(), QString());

    // Высота списка — строки (28/9/28) плюс зазор 1 между ними.
    QCOMPARE(item->implicitHeight(), 28.0 + 1.0 + 9.0 + 1.0 + 28.0);

    // MenuList только сообщает о выборе: действие выполняет владелец меню
    // (root.runMenuAction в Main.qml), подменю раскрывает тоже он.
    QVERIFY(object->metaObject()->indexOfSignal("activated(QString)") >= 0);
    QVERIFY(object->metaObject()->indexOfSignal("submenuRequested(QVariant,QQuickItem*)") >= 0);
}

// Флажки панелей в шапке — те же строки MenuList, только с квадратиком: пункт с
// check: true несёт своё состояние, а подпись сдвигается вправо, чтобы галочка
// не легла на текст.
void TestMenuList::checkableRowsCarryTheirFlag()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(
        QByteArrayLiteral("import QtQuick\n"
                          "import ChuiIde\n"
                          "MenuList {\n"
                          "    width: 240\n"
                          "    items: [\n"
                          "        { t: 'Проводник', a: 'explorer', check: true, checked: true },\n"
                          "        { t: 'Редактор', a: 'editor', check: true, checked: false }\n"
                          "    ]\n"
                          "}\n"),
        QUrl());
    QScopedPointer<QObject> object(component.create());
    QVERIFY2(object, qPrintable(component.errorString()));

    auto *item = qobject_cast<QQuickItem *>(object.data());
    QVERIFY(item);
    QQuickWindow window;
    window.resize(320, 240);
    item->setParentItem(window.contentItem());
    window.show();
    QCoreApplication::processEvents();

    QList<QQuickItem *> rows;
    for (QQuickItem *child : item->childItems()) {
        if (child->property("isSeparator").isValid())
            rows.append(child);
    }
    QCOMPARE(rows.size(), 2);

    QVERIFY(rows.at(0)->property("checkable").toBool());
    QVERIFY(rows.at(0)->property("checked").toBool());
    QVERIFY(!rows.at(1)->property("checked").toBool());

    // Квадратик занимает левый край строки: подпись начинается правее него,
    // иначе «Проводник» наехал бы на галочку. Текст лежит внутри строки не
    // первым уровнем (подсветка и флажок — там же), поэтому обход в глубину.
    QQuickItem *label = nullptr;
    std::function<void(QQuickItem *)> walk = [&](QQuickItem *parent) {
        for (QQuickItem *child : parent->childItems()) {
            if (child->inherits("QQuickText") &&
                child->property("text").toString() == QStringLiteral("Проводник"))
                label = child;
            walk(child);
        }
    };
    walk(rows.at(0));
    QVERIFY(label);
    QVERIFY2(label->x() >= 20.0, qPrintable(QString::number(label->x())));
}

// Недавние проекты в подменю — пути: общий префикс у них один (/home/…), а
// различается хвост, поэтому строка с el: "left" обрезается слева, а обычная
// подпись — справа.
void TestMenuList::pathRowsElideFromLeft()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "MenuList {\n"
                                        "    width: 200\n"
                                        "    items: [\n"
                                        "        { t: '/home/user/projects/one', el: 'left',\n"
                                        "          a: 'projectRecent:/home/user/projects/one',\n"
                                        "          check: true, checked: true },\n"
                                        "        { t: 'Обновить дерево', a: 'projectRefresh' }\n"
                                        "    ]\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> object(component.create());
    QVERIFY2(object, qPrintable(component.errorString()));

    auto *item = qobject_cast<QQuickItem *>(object.data());
    QVERIFY(item);
    QQuickWindow window;
    window.resize(320, 240);
    item->setParentItem(window.contentItem());
    window.show();
    QCoreApplication::processEvents();

    QList<QQuickItem *> rows;
    for (QQuickItem *child : item->childItems()) {
        if (child->property("isSeparator").isValid())
            rows.append(child);
    }
    QCOMPARE(rows.size(), 2);
    QVERIFY(rows.at(0)->property("elideLeft").toBool());
    QVERIFY(!rows.at(1)->property("elideLeft").toBool());

    // Сторону обрезки видно по самой подписи. Значения TextElideMode из Qt:
    // ElideLeft = 0, ElideRight = 1, ElideNone = 3 (порядок enum, не наш).
    auto elide = [](QQuickItem *row, const QString &text) {
        int found = -1;
        std::function<void(QQuickItem *)> walk = [&](QQuickItem *parent) {
            for (QQuickItem *child : parent->childItems()) {
                if (child->inherits("QQuickText") && child->property("text").toString() == text)
                    found = child->property("elide").toInt();
                walk(child);
            }
        };
        walk(row);
        return found;
    };
    QCOMPARE(elide(rows.at(0), QStringLiteral("/home/user/projects/one")), 0);
    QCOMPARE(elide(rows.at(1), QStringLiteral("Обновить дерево")), 1);
}

// ── «Копировать путь/имя» ──────────────────────────────────────────────
// Заглушки для полосы вкладок: она берёт у контроллера модель вкладок, номер
// активной, корень проекта и путь вкладки — больше ничего, поэтому целый
// ApplicationController здесь не нужен.
class StubTabDoc : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString filePath READ filePath CONSTANT)
    Q_PROPERTY(QString fileName READ fileName CONSTANT)

public:
    explicit StubTabDoc(const QString &path, QObject *parent = nullptr)
        : QObject(parent), m_path(path)
    {
    }

    QString filePath() const { return m_path; }
    QString fileName() const { return QFileInfo(m_path).fileName(); }

private:
    QString m_path;
};

class StubTabModel : public QAbstractListModel
{
    Q_OBJECT

public:
    enum Roles { FileNameRole = Qt::UserRole + 1, ModifiedRole };

    explicit StubTabModel(const QStringList &paths, QObject *parent = nullptr)
        : QAbstractListModel(parent), m_paths(paths)
    {
    }

    int rowCount(const QModelIndex &parent = {}) const override
    {
        return parent.isValid() ? 0 : int(m_paths.size());
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || index.row() >= m_paths.size())
            return {};
        if (role == FileNameRole)
            return QFileInfo(m_paths.at(index.row())).fileName();
        if (role == ModifiedRole)
            return false;
        return {};
    }

    QHash<int, QByteArray> roleNames() const override
    {
        return {{FileNameRole, QByteArrayLiteral("fileName")},
                {ModifiedRole, QByteArrayLiteral("modified")}};
    }

private:
    QStringList m_paths;
};

class StubTabController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QAbstractItemModel *documents READ documents CONSTANT)
    Q_PROPERTY(int activeIndex READ activeIndex CONSTANT)
    Q_PROPERTY(QString projectPath READ projectPath CONSTANT)
    // Что именно нажали: сочетания полосы вкладок проверяются отсюда.
    Q_PROPERTY(int lastCycleStep READ lastCycleStep CONSTANT)
    Q_PROPERTY(int lastTabNumber READ lastTabNumber CONSTANT)

public:
    StubTabController(const QStringList &paths, const QString &root, QObject *parent = nullptr)
        : QObject(parent), m_model(new StubTabModel(paths, this)), m_root(root)
    {
        for (const QString &path : paths)
            m_docs.append(new StubTabDoc(path, this));
    }

    QAbstractItemModel *documents() const { return m_model; }
    // Активна первая вкладка: копирование должно брать ту, по которой щёлкнули.
    int activeIndex() const { return 0; }
    QString projectPath() const { return m_root; }

    Q_INVOKABLE QObject *documentAt(int index) const
    {
        if (index < 0 || index >= m_docs.size())
            return nullptr;
        return m_docs.at(index);
    }

    // Ctrl+Tab и Ctrl+1..9: настоящий контроллер ходит по истории активаций,
    // а тесту хватает того, что вызов дошёл до него с нужным знаком/номером.
    Q_INVOKABLE void cycleTab(int step) { m_cycleStep = step; }
    Q_INVOKABLE void activateTabNumber(int number) { m_tabNumber = number; }
    int lastCycleStep() const { return m_cycleStep; }
    int lastTabNumber() const { return m_tabNumber; }

private:
    StubTabModel *m_model = nullptr;
    QString m_root;
    QList<QObject *> m_docs;
    int m_cycleStep = 0;
    int m_tabNumber = 0;
};

// Сочетания клавиш полосы вкладок: порядок обхода проверяет TestDocumentModel,
// а здесь важно, что клавиши вообще доходят до полосы, а не уезжают в обход
// фокуса окна (Ctrl+Tab в Qt — ещё и переход по фокусу).
class TestTabStrip : public QObject
{
    Q_OBJECT

private slots:
    void shortcutsReachController();
};

void TestTabStrip::shortcutsReachController()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 500; height: 120\n"
                                        "    visible: true\n"
                                        "    TabStrip { id: strip }\n"
                                        "    property alias stripAlias: strip\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> windowObject(component.create());
    QVERIFY2(windowObject, qUtf8Printable(component.errorString()));

    QObject *strip = windowObject->property("stripAlias").value<QObject *>();
    QVERIFY(strip);
    StubTabController controller({QStringLiteral("/p/a.cpp"), QStringLiteral("/p/b.cpp")},
                                 QStringLiteral("/p"));
    strip->setProperty("controller", QVariant::fromValue(static_cast<QObject *>(&controller)));

    // Без окна сочетания не срабатывают: событие клавиши идёт в окно.
    auto *window = qobject_cast<QQuickWindow *>(windowObject.get());
    QVERIFY2(window, "корень не окно");
    window->show();

    QTest::keyClick(window, Qt::Key_Tab, Qt::ControlModifier);
    QCOMPARE(controller.lastCycleStep(), 1);
    QTest::keyClick(window, Qt::Key_Tab, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(controller.lastCycleStep(), -1);

    // Номер вкладки — тот, что нажали: за краями полосы решает контроллер.
    QTest::keyClick(window, Qt::Key_2, Qt::ControlModifier);
    QCOMPARE(controller.lastTabNumber(), 2);
    QTest::keyClick(window, Qt::Key_9, Qt::ControlModifier);
    QCOMPARE(controller.lastTabNumber(), 9);
}

// Статусбар — единственное место, где видно имя файла: окно без системного
// заголовка. Контроллеру хватает двух свойств, а документ — настоящий
// CodeDocument: пометка изменения и вид записи берутся из его флагов.
// Счётчики диагностики для статусбара: те же два свойства, что читает QML.
class StubDiagnostics : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int errorCount READ errorCount CONSTANT)
    Q_PROPERTY(int warningCount READ warningCount CONSTANT)

public:
    int errorCount() const { return 0; }
    int warningCount() const { return 898; }
};

class StubStatusController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject *activeDocument READ activeDocument NOTIFY activeDocumentChanged)
    // nullptr — проблем нет и счётчики не показываются; заданные счётчики
    // нужны проверке того, что они уступают место ходу агента.
    Q_PROPERTY(QObject *diagnostics READ diagnostics CONSTANT)

public:
    explicit StubStatusController(QObject *parent = nullptr) : QObject(parent) {}

    QObject *activeDocument() const { return m_document; }
    QObject *diagnostics() const { return m_diagnostics; }

    void setActiveDocument(QObject *document)
    {
        m_document = document;
        emit activeDocumentChanged();
    }

    void setDiagnostics(QObject *diagnostics) { m_diagnostics = diagnostics; }

signals:
    void activeDocumentChanged();

private:
    QObject *m_document = nullptr;
    QObject *m_diagnostics = nullptr;
};

class TestStatusBar : public QObject
{
    Q_OBJECT

private slots:
    void showsFileAndWriteForm();
    void diagnosticsSitLeftOfTurnRow();
};

void TestStatusBar::showsFileAndWriteForm()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 800; height: 60\n"
                                        "    visible: true\n"
                                        "    StatusBar { id: bar; width: 800; height: 24; y: 20 }\n"
                                        "    property alias barAlias: bar\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> windowObject(component.create());
    QVERIFY2(windowObject, qUtf8Printable(component.errorString()));

    QObject *bar = windowObject->property("barAlias").value<QObject *>();
    QVERIFY(bar);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("a.cpp"), QByteArrayLiteral("int a;\n"));
    QVERIFY(!path.isEmpty());
    CodeDocument document;
    QVERIFY(document.load(path));

    StubStatusController controller;
    bar->setProperty("controller", QVariant::fromValue(static_cast<QObject *>(&controller)));
    controller.setActiveDocument(&document);

    // Все тексты статусбара: по ним и видно, что показано человеку.
    auto labels = [bar]() {
        QStringList out;
        for (QObject *child : bar->findChildren<QObject *>()) {
            const QVariant value = child->property("text");
            if (value.isValid() && !value.toString().isEmpty())
                out.append(value.toString());
        }
        return out;
    };

    // Сохранённая вкладка: имя без пометки, файл пишется как есть.
    QVERIFY2(labels().contains(QStringLiteral("a.cpp")), qUtf8Printable(labels().join(',')));
    QVERIFY(labels().contains(QStringLiteral("LF")));
    QVERIFY(labels().contains(QStringLiteral("UTF-8")));
    QVERIFY(!labels().contains(QStringLiteral("a.cpp •")));

    // Переключили запись — имя с пометкой, и подписи говорят, чем файл ляжет
    // на диск. Текст в буфере при этом тот же.
    QVERIFY(document.setCrlf(true));
    QVERIFY(document.setBom(true));
    QVERIFY2(labels().contains(QStringLiteral("a.cpp •")), qUtf8Printable(labels().join(',')));
    QVERIFY(labels().contains(QStringLiteral("CRLF")));
    QVERIFY(labels().contains(QStringLiteral("BOM")));
    QCOMPARE(document.contents(), QStringLiteral("int a;\n"));

    // Вкладку закрыли — в статусбаре нет ни имени, ни кнопок записи.
    controller.setActiveDocument(nullptr);
    QVERIFY(!labels().contains(QStringLiteral("a.cpp •")));
    QVERIFY(!labels().contains(QStringLiteral("CRLF")));
}

// Правая сторона статусбара — одна цепочка: ⓘ ← строка хода ← иконки стадий ←
// счётчики диагностики. Проверяется то, что видно глазом только во время хода:
// раньше счётчики и строка хода висели на одном якоре, и цифры «0 ⚠ 898»
// ложились поверх значков стадий.
void TestStatusBar::diagnosticsSitLeftOfTurnRow()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 900; height: 60\n"
                                        "    visible: true\n"
                                        "    StatusBar { id: bar; width: 900; height: 24; y: 20 }\n"
                                        "    property alias barAlias: bar\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> windowObject(component.create());
    QVERIFY2(windowObject, qUtf8Printable(component.errorString()));

    QObject *bar = windowObject->property("barAlias").value<QObject *>();
    QVERIFY(bar);

    StubDiagnostics diagnostics;
    StubStatusController controller;
    controller.setDiagnostics(&diagnostics);
    bar->setProperty("controller", QVariant::fromValue(static_cast<QObject *>(&controller)));

    // Ход агента без сети: стадия «инструмент» и висящая карточка вопроса —
    // ровно то состояние, в котором статусбар занят и рисует оба ряда.
    auto *chat = engine.singletonInstance<ChatController *>(QStringLiteral("ChuiIde"),
                                                            QStringLiteral("ChatController"));
    QVERIFY(chat);
    qputenv("CHUI_DEBUG_AI_FEED", "prompt");
    chat->debugSeedFeed();
    qunsetenv("CHUI_DEBUG_AI_FEED");
    QTest::qWait(120);

    auto item = [bar](const char *name) {
        return bar->findChild<QObject *>(QString::fromLatin1(name));
    };
    QObject *counters = item("statusDiagnostics");
    QObject *phase = item("statusPhase");
    QObject *turn = item("statusTurn");
    QObject *info = item("statusInfo");
    QVERIFY2(counters && phase && turn && info, "в статусбаре нет размеченных элементов");
    QVERIFY2(counters->property("visible").toBool(), "счётчики диагностики не показаны");

    auto left = [](QObject *o) { return o->property("x").toReal(); };
    auto right = [](QObject *o) {
        return o->property("x").toReal() + o->property("width").toReal();
    };
    // Счётчики левее иконок стадий, иконки — левее строки хода, строка — левее ⓘ.
    // Допуск — полпикселя округления раскладки.
    QVERIFY2(right(counters) <= left(phase) + 0.5,
             qPrintable(QStringLiteral("счётчики %1..%2 наехали на иконки стадий с %3")
                            .arg(left(counters))
                            .arg(right(counters))
                            .arg(left(phase))));
    QVERIFY2(right(phase) <= left(turn) + 0.5,
             qPrintable(QStringLiteral("иконки стадий %1..%2 наехали на строку хода с %3")
                            .arg(left(phase))
                            .arg(right(phase))
                            .arg(left(turn))));
    QVERIFY(right(turn) <= left(info) + 0.5);

    chat->clear();
}

// Копирование пути и имени: строки считает PathText (без окна и без буфера),
// в буфер кладёт ClipboardHelper, а меню дерева, меню вкладки и палитра команд
// только зовут его. Проверяется и то, что источник один: дерево и вкладка дают
// для одного файла тот же текст.
class TestCopyPath : public QObject
{
    Q_OBJECT

private slots:
    void textsForForms();
    void clipboardTakesPathAndKeepsBufferOnFailure();
    void panelCopiesSelectedPath();
    void tabMenuCopiesClickedTab();
};

void TestCopyPath::textsForForms()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/app")));
    const QString path =
        writeFile(dir, QStringLiteral("src/app/Main.cpp"), QByteArrayLiteral("// код\n"));
    QVERIFY(!path.isEmpty());

    // Форма по имени: неизвестное имя — абсолютный путь, а не пустота: пункт
    // меню с опечаткой должен скопировать хоть что-то осмысленное.
    QCOMPARE(PathText::formFromName(QStringLiteral("path")), PathText::Form::Absolute);
    QCOMPARE(PathText::formFromName(QStringLiteral("relative")), PathText::Form::Relative);
    QCOMPARE(PathText::formFromName(QStringLiteral("name")), PathText::Form::FileName);
    QCOMPARE(PathText::formFromName(QStringLiteral("чужая")), PathText::Form::Absolute);

    QCOMPARE(PathText::text(path, PathText::Form::Absolute, root), QDir::cleanPath(path));
    QCOMPARE(PathText::text(path, PathText::Form::Relative, root),
             QStringLiteral("src/app/Main.cpp"));
    QCOMPARE(PathText::text(path, PathText::Form::FileName, root), QStringLiteral("Main.cpp"));
    // «.» и «..» в пути убираются: ссылка из терминала приходит такой, а в
    // буфер должна попасть та, что откроется.
    QCOMPARE(PathText::text(root + QStringLiteral("/./src/app/../app/Main.cpp"),
                            PathText::Form::Relative, root),
             QStringLiteral("src/app/Main.cpp"));

    // Файл вне корня: относительного пути нет, и причина сказана словами.
    QTemporaryDir elsewhere;
    QVERIFY(elsewhere.isValid());
    const QString alien =
        writeFile(elsewhere, QStringLiteral("чужой.cpp"), QByteArrayLiteral("// не проекта\n"));
    QVERIFY(!alien.isEmpty());
    QCOMPARE(PathText::text(alien, PathText::Form::Relative, root), QString());
    QVERIFY(PathText::reason(alien, PathText::Form::Relative, root)
                .contains(QStringLiteral("вне корня")));
    // А абсолютный путь у него есть — и отказа тоже нет.
    QCOMPARE(PathText::text(alien, PathText::Form::Absolute, root), QDir::cleanPath(alien));
    QVERIFY(PathText::reason(alien, PathText::Form::Absolute, root).isEmpty());

    // Проект не открыт и путь пустой (несохранённая вкладка).
    QCOMPARE(PathText::text(path, PathText::Form::Relative, QString()), QString());
    QVERIFY(PathText::reason(path, PathText::Form::Relative, QString())
                .contains(QStringLiteral("Проект не открыт")));
    QCOMPARE(PathText::text(QString(), PathText::Form::Absolute, root), QString());
    QVERIFY(PathText::reason(QString(), PathText::Form::Absolute, root)
                .contains(QStringLiteral("нет пути")));

    // Сам корень проекта: «.» — не путь от корня, копировать нечего.
    QCOMPARE(PathText::text(root, PathText::Form::Relative, root), QString());
    QVERIFY(!PathText::reason(root, PathText::Form::Relative, root).isEmpty());
}

void TestCopyPath::clipboardTakesPathAndKeepsBufferOnFailure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src")));
    const QString path =
        writeFile(dir, QStringLiteral("src/main.cpp"), QByteArrayLiteral("int x;\n"));
    QVERIFY(!path.isEmpty());

    QClipboard *clipboard = QGuiApplication::clipboard();
    QVERIFY(clipboard);
    clipboard->setText(QStringLiteral("прежнее"));

    ClipboardHelper helper;
    // Пустой текст — не «скопировать пустоту»: буфер не затирается впустую.
    QVERIFY(!helper.setText(QString()));
    QCOMPARE(clipboard->text(), QStringLiteral("прежнее"));

    const QVariantMap ok = helper.copyPath(path, QStringLiteral("relative"), root);
    QCOMPARE(ok.value(QStringLiteral("ok")).toBool(), true);
    QCOMPARE(ok.value(QStringLiteral("text")).toString(), QStringLiteral("src/main.cpp"));
    QVERIFY(ok.value(QStringLiteral("reason")).toString().isEmpty());
    QCOMPARE(clipboard->text(), QStringLiteral("src/main.cpp"));

    // Нечего копировать — буфер остался прежним, а причина вернулась словами.
    const QVariantMap empty = helper.copyPath(QString(), QStringLiteral("path"), root);
    QCOMPARE(empty.value(QStringLiteral("ok")).toBool(), false);
    QVERIFY(empty.value(QStringLiteral("reason")).toString().contains(QStringLiteral("нет пути")));
    QCOMPARE(clipboard->text(), QStringLiteral("src/main.cpp"));
}

void TestCopyPath::panelCopiesSelectedPath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("src/app")));
    const QString path =
        writeFile(dir, QStringLiteral("src/app/Main.cpp"), QByteArrayLiteral("// код\n"));
    QVERIFY(!path.isEmpty());

    FileTreeModel tree;
    tree.setRootPath(root);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 400; height: 400\n"
                                        "    visible: true\n"
                                        "    ProjectPanel { id: panel }\n"
                                        "    property alias panelAlias: panel\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> window(component.create());
    QVERIFY2(window, qUtf8Printable(component.errorString()));

    QObject *panel = window->property("panelAlias").value<QObject *>();
    QVERIFY(panel);
    panel->setProperty("treeModel", QVariant::fromValue(static_cast<QObject *>(&tree)));
    // Срок жизни подсказки — свой, чтобы не ждать шесть секунд.
    panel->setProperty("noteTimeout", 60000);

    QClipboard *clipboard = QGuiApplication::clipboard();
    QVERIFY(clipboard);
    clipboard->setText(QStringLiteral("прежнее"));

    // Строка не выбрана — копировать нечего, и это сказано подсказкой панели
    // (а не молчанием).
    QVariant answer;
    QVERIFY(QMetaObject::invokeMethod(panel, "copyPath", Q_RETURN_ARG(QVariant, answer),
                                      Q_ARG(QVariant, QVariant(QStringLiteral("path")))));
    QVERIFY(answer.toString().contains(QStringLiteral("не выбрана")));
    QCOMPARE(clipboard->text(), QStringLiteral("прежнее"));

    panel->setProperty("selectedPath", path);

    // Пункты меню копирования включаются выбором строки — их три формы.
    const QStringList items = {QStringLiteral("treeCopyPath"), QStringLiteral("treeCopyRelative"),
                               QStringLiteral("treeCopyName")};
    for (const QString &name : items) {
        QObject *item = panel->findChild<QObject *>(name);
        QVERIFY2(item, qUtf8Printable(QStringLiteral("в меню дерева нет %1").arg(name)));
        QCOMPARE(item->property("enabled").toBool(), true);
    }

    // Относительный путь: корень берётся у дерева, а не у контроллера — панели
    // в тесте он не нужен, как и в жизни при открытом проекте.
    QVERIFY(QMetaObject::invokeMethod(panel, "copyPath", Q_RETURN_ARG(QVariant, answer),
                                      Q_ARG(QVariant, QVariant(QStringLiteral("relative")))));
    QCOMPARE(clipboard->text(), QStringLiteral("src/app/Main.cpp"));
    QCOMPARE(panel->property("note").toString(), QStringLiteral("Скопировано: src/app/Main.cpp"));

    // Через пункт меню — тот же путь: onTriggered зовёт тот же copyPath.
    QObject *copyAbsolute = panel->findChild<QObject *>(QStringLiteral("treeCopyPath"));
    QVERIFY(QMetaObject::invokeMethod(copyAbsolute, "triggered"));
    QCOMPARE(clipboard->text(), QDir::cleanPath(path));
    QObject *copyName = panel->findChild<QObject *>(QStringLiteral("treeCopyName"));
    QVERIFY(QMetaObject::invokeMethod(copyName, "triggered"));
    QCOMPARE(clipboard->text(), QStringLiteral("Main.cpp"));
}

void TestCopyPath::tabMenuCopiesClickedTab()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    const QString first = writeFile(dir, QStringLiteral("первый.cpp"), QByteArrayLiteral("// 1\n"));
    const QString second =
        writeFile(dir, QStringLiteral("второй.cpp"), QByteArrayLiteral("// 2\n"));
    QVERIFY(!first.isEmpty());
    QVERIFY(!second.isEmpty());

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "Window {\n"
                                        "    width: 500; height: 120\n"
                                        "    visible: true\n"
                                        "    TabStrip { id: strip }\n"
                                        "    property alias stripAlias: strip\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> window(component.create());
    QVERIFY2(window, qUtf8Printable(component.errorString()));

    QObject *strip = window->property("stripAlias").value<QObject *>();
    QVERIFY(strip);
    StubTabController controller({first, second}, root);
    strip->setProperty("controller", QVariant::fromValue(static_cast<QObject *>(&controller)));

    QClipboard *clipboard = QGuiApplication::clipboard();
    QVERIFY(clipboard);
    clipboard->setText(QStringLiteral("прежнее"));

    QObject *copyRelative = strip->findChild<QObject *>(QStringLiteral("tabCopyRelative"));
    QVERIFY2(copyRelative, "в меню вкладки нет «копировать относительный путь»");
    // До щелчка меню ни за какую вкладку не отвечает — пункты погашены.
    QCOMPARE(copyRelative->property("enabled").toBool(), false);

    // Щёлкнули правой кнопкой по ВТОРОЙ вкладке: активна первая, но копируется
    // та, по которой щёлкнули (как в дереве и в чужих IDE). Меню получает
    // номер вкладки — по нему же работают «закрыть другие» и «закрыть все».
    QVERIFY(QMetaObject::invokeMethod(strip, "openTabMenu", Q_ARG(QVariant, QVariant(1))));
    QCOMPARE(strip->property("menuIndex").toInt(), 1);
    QCOMPARE(strip->property("menuPath").toString(), second);
    QCOMPARE(copyRelative->property("enabled").toBool(), true);
    QVERIFY(QMetaObject::invokeMethod(copyRelative, "triggered"));
    QCOMPARE(clipboard->text(), QStringLiteral("второй.cpp"));

    // Первая вкладка — её путь подставляется в меню так же, как у второй.
    QVERIFY(QMetaObject::invokeMethod(strip, "openTabMenu", Q_ARG(QVariant, QVariant(0))));
    QCOMPARE(strip->property("menuIndex").toInt(), 0);
    QCOMPARE(strip->property("menuPath").toString(), first);

    // Номер вне полосы (вкладку успели закрыть) — меню ни за что не отвечает.
    QVERIFY(QMetaObject::invokeMethod(strip, "openTabMenu", Q_ARG(QVariant, QVariant(9))));
    QCOMPARE(strip->property("menuPath").toString(), QString());
    QCOMPARE(copyRelative->property("enabled").toBool(), false);
}

// Ссылки «файл:строка» в выводе: разбор строки компилятора, pytest и стека
// node, разбор по месту щелчка и границы проекта. Всё — чистые строки: ни
// панели, ни терминала, ни открытия вкладки.
class TestOutputLinks : public QObject
{
    Q_OBJECT

private slots:
    void parsesCompilerAndToolLines();
    void ignoresProseAndNumbers();
    void findsLinkUnderPosition();
    void resolvesPathFromProjectRoot();
    // Карта ссылки для подсказки: одна на панель «Вывод» и терминал.
    void mapsLinkForHover();
    void terminalRowKeepsColumns();
};

void TestOutputLinks::parsesCompilerAndToolLines()
{
    // gcc/clang: путь, строка, столбец, диагноз.
    const QVector<OutputLinks::Link> gcc =
        OutputLinks::inLine(QStringLiteral("src/main.cpp:12:5: error: expected ';'"));
    QCOMPARE(gcc.size(), 1);
    QCOMPARE(gcc.first().path, QStringLiteral("src/main.cpp"));
    QCOMPARE(gcc.first().line, 12);
    QCOMPARE(gcc.first().column, 5);
    QCOMPARE(gcc.first().start, 0);
    // Кликается «src/main.cpp:12:5», а не диагноз после него.
    QCOMPARE(gcc.first().length, int(QStringLiteral("src/main.cpp:12:5").size()));

    // ruff: тот же вид, но за номером идёт код правила.
    const QVector<OutputLinks::Link> ruff =
        OutputLinks::inLine(QStringLiteral("src/x.py:3:1: F401 'os' imported but unused"));
    QCOMPARE(ruff.size(), 1);
    QCOMPARE(ruff.first().path, QStringLiteral("src/x.py"));
    QCOMPARE(ruff.first().line, 3);
    QCOMPARE(ruff.first().column, 1);

    // pytest: после двоеточия текст, а не столбец.
    const QVector<OutputLinks::Link> pytest =
        OutputLinks::inLine(QStringLiteral("tests/test_a.py:12: AssertionError"));
    QCOMPARE(pytest.size(), 1);
    QCOMPARE(pytest.first().line, 12);
    QCOMPARE(pytest.first().column, 0);

    // traceback Python: номер стоит после слова line, кликается только путь.
    const QVector<OutputLinks::Link> trace =
        OutputLinks::inLine(QStringLiteral("  File \"/tmp/x/y.py\", line 41, in run"));
    QCOMPARE(trace.size(), 1);
    QCOMPARE(trace.first().path, QStringLiteral("/tmp/x/y.py"));
    QCOMPARE(trace.first().line, 41);
    QCOMPARE(trace.first().length, int(QStringLiteral("/tmp/x/y.py").size()));
    QCOMPARE(trace.first().start, 8);

    // MSVC: скобки и запятая.
    const QVector<OutputLinks::Link> msvc =
        OutputLinks::inLine(QStringLiteral("src\\main.cpp(12,5): error C2065: n: unknown"));
    QCOMPARE(msvc.size(), 1);
    QCOMPARE(msvc.first().path, QStringLiteral("src\\main.cpp"));
    QCOMPARE(msvc.first().line, 12);
    QCOMPARE(msvc.first().column, 5);

    // Стек node: путь в скобках, двоеточие после пути — часть ссылки.
    const QVector<OutputLinks::Link> node =
        OutputLinks::inLine(QStringLiteral("    at Object.<anonymous> (/tmp/app/index.js:7:21)"));
    QCOMPARE(node.size(), 1);
    QCOMPARE(node.first().path, QStringLiteral("/tmp/app/index.js"));
    QCOMPARE(node.first().line, 7);
    QCOMPARE(node.first().column, 21);

    // Путь без каталога и без номера — не ссылка: в прозе это слово.
    QVERIFY(OutputLinks::inLine(QStringLiteral("see README.md for details")).isEmpty());
    // А с каталогом — ссылка на файл целиком.
    const QVector<OutputLinks::Link> bare =
        OutputLinks::inLine(QStringLiteral("see docs/setup.md for details"));
    QCOMPARE(bare.size(), 1);
    QCOMPARE(bare.first().line, 0);
}

void TestOutputLinks::ignoresProseAndNumbers()
{
    // Числа с точками, флаги, метки диффа и адреса — не файлы.
    const QStringList notLinks = {
        QStringLiteral("took 0.5s and 1.2.3 versions"),
        QStringLiteral("--target=release -O2"),
        QStringLiteral("+++ b/src/main.cpp"),
        QStringLiteral("--- a/src/main.cpp"),
        QStringLiteral("см. https://example.com/page.html и всё"),
        QStringLiteral("1 error generated."),
        QStringLiteral("nothing to do"),
    };
    for (const QString &line : notLinks)
        QVERIFY2(OutputLinks::inLine(line).isEmpty(), qUtf8Printable(line));

    // Абсолютный путь из file:// — это файл, а не адрес.
    const QVector<OutputLinks::Link> uri =
        OutputLinks::inLine(QStringLiteral("at file:///tmp/x.js:3:5"));
    QCOMPARE(uri.size(), 1);
    QCOMPARE(uri.first().path, QStringLiteral("///tmp/x.js"));
    QCOMPARE(uri.first().line, 3);

    // Две ссылки в одной строке: первая не съедает вторую.
    const QVector<OutputLinks::Link> both =
        OutputLinks::inLine(QStringLiteral("Comparing src/a.cpp:3 with src/b.cpp:9 failed"));
    QCOMPARE(both.size(), 2);
    QCOMPARE(both.at(0).path, QStringLiteral("src/a.cpp"));
    QCOMPARE(both.at(1).path, QStringLiteral("src/b.cpp"));
    QCOMPARE(both.at(1).line, 9);
}

void TestOutputLinks::findsLinkUnderPosition()
{
    const QString text = QStringLiteral("pytest\n") +
                         QStringLiteral("tests/test_a.py:12: AssertionError\n") +
                         QStringLiteral("1 failed in 0.4s\n");
    // Первая строка — не ссылка.
    QVERIFY(!OutputLinks::at(text, 2).isValid());
    // Внутри «tests/test_a.py» и внутри «:12».
    const int lineStart = int(QStringLiteral("pytest\n").size());
    const OutputLinks::Link inside = OutputLinks::at(text, lineStart + 2);
    QCOMPARE(inside.path, QStringLiteral("tests/test_a.py"));
    // Смещение — в координатах всего текста, а не строки.
    QCOMPARE(inside.start, lineStart);
    const OutputLinks::Link number = OutputLinks::at(text, lineStart + 17);
    QCOMPARE(number.line, 12);
    // Сразу за ссылкой (пробел перед «AssertionError») — уже не она.
    QVERIFY(!OutputLinks::at(text, lineStart + 22).isValid());
    // Позиция за концом текста не падает и отвечает пустым.
    QVERIFY(!OutputLinks::at(text, text.size() + 100).isValid());
    QVERIFY(!OutputLinks::at(QString(), 0).isValid());
}

void TestOutputLinks::resolvesPathFromProjectRoot()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();

    OutputLinks::Link link;
    link.path = QStringLiteral("src/main.cpp");
    link.line = 3;
    link.length = 12;
    QCOMPARE(OutputLinks::absolute(link, root),
             QDir(root).filePath(QStringLiteral("src/main.cpp")));

    // Абсолютный путь не притягивается к проекту: файл вправе быть вне корня.
    link.path = QStringLiteral("///tmp/x.py");
    QCOMPARE(OutputLinks::absolute(link, root), QStringLiteral("/tmp/x.py"));

    // Пути нет — открывать нечего.
    QCOMPARE(OutputLinks::absolute(OutputLinks::Link{}, root), QString());
}

void TestOutputLinks::mapsLinkForHover()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();

    OutputLinks::Link link;
    link.path = QStringLiteral("src/main.cpp");
    link.line = 12;
    link.column = 5;
    link.length = 16;
    const QVariantMap map = OutputLinks::toMap(link, root);
    QCOMPARE(map.value(QStringLiteral("path")).toString(),
             QDir(root).filePath(QStringLiteral("src/main.cpp")));
    QCOMPARE(map.value(QStringLiteral("line")).toInt(), 12);
    QCOMPARE(map.value(QStringLiteral("column")).toInt(), 5);
    // Подпись — имя файла с номерами: полный путь в подсказке не влез бы.
    QCOMPARE(map.value(QStringLiteral("label")).toString(), QStringLiteral("main.cpp:12:5"));

    // «Файл целиком»: номера не пишутся, а не пишутся нулями.
    link.line = 0;
    link.column = 0;
    QCOMPARE(OutputLinks::toMap(link, root).value(QStringLiteral("label")).toString(),
             QStringLiteral("main.cpp"));

    // Ссылки нет — и открывать нечего: пустая карта, а не путь из пустой строки.
    QVERIFY(OutputLinks::toMap(OutputLinks::Link{}, root).isEmpty());
}

void TestOutputLinks::terminalRowKeepsColumns()
{
    VtScreen screen(20, 3);
    // Широкий символ занимает две ячейки: без выравнивания номер символа в
    // строке уехал бы на единицу, и щелчок по ссылке брал бы соседний символ.
    screen.feedText(QStringLiteral("界 src/x.py:12:5"));

    const QString row = screen.rowText(0);
    // Два пробела подряд: первый — вторая половина «界», второй — настоящий
    // пробел из вывода. Именно поэтому номер символа совпадает с номером
    // колонки.
    QCOMPARE(row, QStringLiteral("界  src/x.py:12:5"));
    QCOMPARE(row.size(), 16);

    // Колонка внутри «src/x.py»: разбор по строке находит ту же ссылку.
    const QVector<OutputLinks::Link> links = OutputLinks::inLine(row);
    QCOMPARE(links.size(), 1);
    QCOMPARE(links.first().path, QStringLiteral("src/x.py"));
    QCOMPARE(links.first().line, 12);
    QCOMPARE(links.first().column, 5);
    QCOMPARE(links.first().start, 3);

    // Строка истории читается так же: прокрутка не меняет координаты.
    screen.feedText(QStringLiteral("\r\n"));
    QCOMPARE(screen.rowText(1), QString());
}

// --------------------------------------------------------------------------
// Браузер агента: WebSocket, CDP и снимок страницы.
// --------------------------------------------------------------------------

class TestKeyboardLayout : public QObject
{
    Q_OBJECT

private slots:
    void cyrillicMapsToPhysicalPosition();
    void translationNeedsCommandModifier();
    void shortcutFiresWithRussianLayout();
    void plainLetterGoesThrough();
};

namespace {
// Окно с ярлыком Ctrl+F и приёмником нажатий: проверяются оба пути, которыми
// живут команды редактора, — Shortcut QML и Keys.onPressed.
struct LayoutProbe
{
    QQmlEngine engine;
    std::unique_ptr<QObject> object;
    QQuickWindow *window = nullptr;

    bool open()
    {
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral(R"QML(
import QtQuick
Window {
    id: probe
    width: 200
    height: 100
    visible: true
    property bool fired: false
    property int seen: 0
    Shortcut { sequences: ["Ctrl+F"]; onActivated: probe.fired = true }
    Item {
        anchors.fill: parent
        focus: true
        Keys.onPressed: (event) => probe.seen = event.key
    }
}
)QML"),
                          QUrl());
        object.reset(component.create());
        if (!object) {
            qWarning("окно ярлыков: %s", qUtf8Printable(component.errorString()));
            return false;
        }
        window = qobject_cast<QQuickWindow *>(object.get());
        if (!window) {
            qWarning("окно ярлыков: корень не Window");
            return false;
        }
        window->show();
        window->requestActivate();
        QTest::qWait(20); // кадр: оконный ярлык без активного окна не срабатывает
        return true;
    }

    bool fired() const { return window->property("fired").toBool(); }
    int seen() const { return window->property("seen").toInt(); }

    // Клавиша глазами платформы: при русской раскладке физическая F приходит
    // как «А» (0x410), а не как Qt::Key_F (проверено на Qt 6.12 через тот же
    // QXkbCommon::keysymToQtKey, которым считает плагин платформы).
    void press(int key, Qt::KeyboardModifiers modifiers)
    {
        QKeyEvent event(QEvent::KeyPress, key, modifiers);
        QCoreApplication::sendEvent(window, &event);
        QCoreApplication::processEvents();
    }
};
} // namespace

// Таблица проверяется по трём рядам: ЙЦУКЕН против QWERTY. Две строки рядом —
// и позиция видна глазами, а ошибка в таблице не спрячется за числами.
void TestKeyboardLayout::cyrillicMapsToPhysicalPosition()
{
    const QString cyrillic = QStringLiteral("йцукенгшщзхъфывапролджэячсмитьбюё");
    const QString latin = QStringLiteral("qwertyuiop[]asdfghjkl;'zxcvbnm,.`");
    QCOMPARE(cyrillic.size(), latin.size());
    for (int i = 0; i < cyrillic.size(); ++i) {
        // Заглавная и строчная — обе: регистр в событии зависит от платформы.
        for (const QChar letter : {cyrillic.at(i), cyrillic.at(i).toUpper()}) {
            QCOMPARE(KeyboardLayout::latinKey(letter.unicode()),
                     Qt::Key(latin.at(i).toUpper().unicode()));
        }
    }
    // Не буква кириллицы — переводить нечего: латиница, цифры, стрелки.
    // Точка тоже мимо: она одинакова в обеих раскладках, и трогать её значит
    // сломать Ctrl+. (действия сервера у каретки).
    QCOMPARE(KeyboardLayout::latinKey(Qt::Key_F), Qt::Key_unknown);
    QCOMPARE(KeyboardLayout::latinKey(Qt::Key_1), Qt::Key_unknown);
    QCOMPARE(KeyboardLayout::latinKey(Qt::Key_Left), Qt::Key_unknown);
    QCOMPARE(KeyboardLayout::latinKey(int(QChar(u'.').unicode())), Qt::Key_unknown);
}

// Перевод — только под командным модификатором: набор текста и AltGr мимо.
void TestKeyboardLayout::translationNeedsCommandModifier()
{
    const int f = QChar(u'ф').unicode();
    QVERIFY(!KeyboardLayout::shouldTranslate(f, Qt::NoModifier));
    QVERIFY(!KeyboardLayout::shouldTranslate(f, Qt::ShiftModifier));
    QVERIFY(KeyboardLayout::shouldTranslate(f, Qt::ControlModifier));
    QVERIFY(KeyboardLayout::shouldTranslate(f, Qt::AltModifier));
    QVERIFY(KeyboardLayout::shouldTranslate(f, Qt::ControlModifier | Qt::ShiftModifier));
    // AltGr приходит как Ctrl+Alt: это ввод символа, а не команда.
    QVERIFY(!KeyboardLayout::shouldTranslate(f, Qt::ControlModifier | Qt::AltModifier));
    // Super остаётся системе — там свои ярлыки.
    QVERIFY(!KeyboardLayout::shouldTranslate(f, Qt::MetaModifier));
    // Латинская клавиша и цифра не переводятся ни с каким модификатором.
    QVERIFY(!KeyboardLayout::shouldTranslate(Qt::Key_F, Qt::ControlModifier));
    QVERIFY(!KeyboardLayout::shouldTranslate(Qt::Key_1, Qt::ControlModifier));
}

// Ctrl+Ф — то же физическое нажатие, что Ctrl+F: ярлык срабатывает, хотя
// сочетание зарегистрировано латинским.
void TestKeyboardLayout::shortcutFiresWithRussianLayout()
{
    LayoutProbe probe;
    QVERIFY(probe.open());
    KeyboardLayoutFilter filter;
    qApp->installEventFilter(&filter);

    // Физическая F с русской раскладкой даёт «А» (0x410), а не Qt::Key_F:
    // Ctrl+А — это Ctrl+F.
    probe.press(0x0410, Qt::ControlModifier);
    QCOMPARE(filter.translated(), 1);
    QVERIFY2(probe.fired(), "Ctrl+А не сделал того, что делает Ctrl+F");
    // Переведённое событие дошло и до Keys.onPressed — уже латинской клавишей.
    QCOMPARE(probe.seen(), int(Qt::Key_F));

    // А с Ctrl+Alt (AltGr) — это ввод символа, а не команда: не переводим.
    probe.window->setProperty("fired", false);
    probe.press(0x0410, Qt::ControlModifier | Qt::AltModifier);
    QCOMPARE(filter.translated(), 1);
    QVERIFY(!probe.fired());

    qApp->removeEventFilter(&filter);
}

// Простая «ф» без модификаторов идёт как есть: набор текста не наш.
void TestKeyboardLayout::plainLetterGoesThrough()
{
    LayoutProbe probe;
    QVERIFY(probe.open());
    KeyboardLayoutFilter filter;
    qApp->installEventFilter(&filter);

    probe.press(QChar(u'ф').unicode(), Qt::NoModifier);
    QCOMPARE(filter.translated(), 0);
    QCOMPARE(probe.seen(), QChar(u'ф').unicode());
    QVERIFY(!probe.fired());

    qApp->removeEventFilter(&filter);
}

// ── общий шаг колеса ─────────────────────────────────────────────────────────
// Прокручиваемое в окне листается через обёртки (AppFlickable/AppScrollView/
// AppListView/AppTreeView), а смещение считает один AppWheel по
// Theme.scrollWheelLines. Проверяем то, ради чего обёртки и заведены: умолчание
// совпадает со штатным шагом Qt, новое значение применяется ко всем типам
// сразу и без перезапуска, у края колесо не «съедается», а Ctrl+колесо,
// занятое потомком (зум шрифта в редакторе), прокрутку не трогает.
class TestWheelStep : public QObject
{
    Q_OBJECT

private slots:
    void stepFollowsThemeSetting();

private:
    struct Scene
    {
        QQmlEngine engine;
        std::unique_ptr<QObject> object;
        std::unique_ptr<QQuickWindow> window;
        QQuickItem *flick = nullptr;
        QQuickItem *list = nullptr;
        QQuickItem *scroll = nullptr;
        QQuickItem *text = nullptr;

        bool open();
        void wheel(const QPointF &pos, int notches,
                   Qt::KeyboardModifiers modifiers = Qt::NoModifier);
        qreal contentY(QQuickItem *item) const;
    };
};

bool TestWheelStep::Scene::open()
{
    // Разметка — боевыми типами модуля ChuiIde: копий файлов нет, поэтому
    // проверяется ровно то, что рисует окно.
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral(R"(
import QtQuick
import ChuiIde

Item {
    id: root
    width: 480
    height: 320
    property int lines: 3
    property int ctrlWheels: 0
    Binding { target: Theme; property: "scrollWheelLines"; value: root.lines }

    AppFlickable {
        objectName: "flick"
        x: 0; y: 0; width: 160; height: 320
        contentWidth: 160
        contentHeight: 2000
        Rectangle {
            objectName: "text"
            width: 160; height: 2000
            color: "#202020"
            WheelHandler {
                acceptedModifiers: Qt.ControlModifier
                onWheel: (event) => root.ctrlWheels += 1
            }
        }
    }

    AppListView {
        objectName: "list"
        x: 160; y: 0; width: 160; height: 320
        model: 100
        delegate: Item { width: 160; height: 40 }
    }

    AppScrollView {
        objectName: "scroll"
        x: 320; y: 0; width: 160; height: 320
        // Высоту содержимого ScrollView считает по implicitHeight детей.
        Item { implicitWidth: 160; implicitHeight: 2000 }
    }
}
)"),
                      QUrl());
    object.reset(component.create());
    if (!object) {
        qWarning("сцена колеса не собралась: %s", qUtf8Printable(component.errorString()));
        return false;
    }

    window = std::make_unique<QQuickWindow>();
    window->resize(500, 340);
    auto *root = qobject_cast<QQuickItem *>(object.get());
    if (!root)
        return false;
    root->setParentItem(window->contentItem());
    root->setPosition(QPointF(8, 8));
    window->show();
    QTest::qWait(60); // кадр раскладки: без него у списка нет высоты содержимого

    flick = root->findChild<QQuickItem *>(QStringLiteral("flick"));
    list = root->findChild<QQuickItem *>(QStringLiteral("list"));
    scroll = root->findChild<QQuickItem *>(QStringLiteral("scroll"));
    text = root->findChild<QQuickItem *>(QStringLiteral("text"));
    return flick && list && scroll && text;
}

void TestWheelStep::Scene::wheel(const QPointF &pos, int notches, Qt::KeyboardModifiers modifiers)
{
    for (int i = 0; i < notches; ++i) {
        // Как у настоящего колеса мыши: угол поворота без пиксельной дельты.
        QWheelEvent wheel(pos, window->mapToGlobal(pos.toPoint()), QPoint(), QPoint(0, -120),
                          Qt::NoButton, modifiers, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(window.get(), &wheel);
        QCoreApplication::processEvents();
    }
}

qreal TestWheelStep::Scene::contentY(QQuickItem *item) const
{
    // У ScrollView листается внутренний Flickable — он и есть contentItem.
    const QVariant value = item->property("contentY");
    return value.isValid() ? value.toReal() : 0.0;
}

void TestWheelStep::stepFollowsThemeSetting()
{
    Scene scene;
    QVERIFY(scene.open());

    // Один щелчок — 3 «строки» по 12 px, как у штатного Flickable: умолчание
    // новым шагом не стало.
    scene.wheel(QPointF(80, 160), 1);
    QCOMPARE(scene.contentY(scene.flick), 36.0);

    // Настройка из окна («Редактор» → прокрутка) меняет шаг всем типам сразу:
    // Theme читает один AppWheel, поэтому и список, и ScrollView едут так же.
    scene.object->setProperty("lines", 6);
    QCoreApplication::processEvents();
    scene.wheel(QPointF(80, 160), 1);
    QCOMPARE(scene.contentY(scene.flick), 36.0 + 72.0);
    scene.wheel(QPointF(240, 160), 1);
    QCOMPARE(scene.contentY(scene.list), 72.0);
    QQuickItem *scrollFlick = scene.scroll->property("contentItem").value<QQuickItem *>();
    QVERIFY(scrollFlick);
    scene.wheel(QPointF(400, 160), 1);
    QCOMPARE(scene.contentY(scrollFlick), 72.0);

    // За край содержимого прокрутка не уходит: у края она просто упирается.
    scene.wheel(QPointF(80, 160), 60);
    QCOMPARE(scene.contentY(scene.flick), 2000.0 - 320.0);

    // Ctrl+колесо занято потомком (зум шрифта в редакторе) — прокрутка молчит,
    // хотя обработчик шага объявлен на самом Flickable.
    scene.wheel(QPointF(80, 160), 1, Qt::ControlModifier);
    QCOMPARE(scene.object->property("ctrlWheels").toInt(), 1);
    QCOMPARE(scene.contentY(scene.flick), 2000.0 - 320.0);
}

// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestWheelStep(int argc, char **argv)
{
    TestWheelStep test;
    return QTest::qExec(&test, argc, argv);
}

int runTestSettingsDialog(int argc, char **argv)
{
    TestSettingsDialog test;
    return QTest::qExec(&test, argc, argv);
}

int runTestTabStrip(int argc, char **argv)
{
    TestTabStrip test;
    return QTest::qExec(&test, argc, argv);
}

int runTestStatusBar(int argc, char **argv)
{
    TestStatusBar test;
    return QTest::qExec(&test, argc, argv);
}

int runTestMenuList(int argc, char **argv)
{
    TestMenuList test;
    return QTest::qExec(&test, argc, argv);
}

int runTestCopyPath(int argc, char **argv)
{
    TestCopyPath test;
    return QTest::qExec(&test, argc, argv);
}

int runTestOutputLinks(int argc, char **argv)
{
    TestOutputLinks test;
    return QTest::qExec(&test, argc, argv);
}

int runTestKeyboardLayout(int argc, char **argv)
{
    TestKeyboardLayout test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "UiTests.moc"
