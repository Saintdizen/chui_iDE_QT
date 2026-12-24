// Редактор: карта документа, ширина таба и отступ, автозакрытие скобок,
// каретки, сворачивание по отступу, «Форматировать выделение» и правки
// сервера в буфер, настройки редактора. Меряется настоящий TextEdit —
// ошибиться в ширине таба или шаге отступа иначе видно только глазами.

#include "TestCommon.h"

// Шаг отступа редактора: одно свойство (CodeEditorItem::indentWidth) и три
// потребителя — Enter в C++, сдвиг выделения в QML и ширина таба при рисовании
// (TextEdit.tabStopDistance). До этого «4» стояло четырьмя копиями, а таб из
// чужого файла рисовался шириной Qt по умолчанию, то есть не по отступу проекта.
class TestCodeEditor : public QObject
{
    Q_OBJECT

private slots:
    void enterUsesIndentWidth();
    void tabStopFollowsIndentWidth();
    void findMatchesWithoutTextCopy();
    void highlightMarksOnlyHits();
    // Контекстное меню редактора: «Спросить об этом» — только по выделению,
    // и выделение уходит сигналом наружу (в чат), а не в файл.
    void contextMenuAsksAboutSelection();
    // Ctrl+G: поле номера — в самом редакторе (зажим в последнюю строку нужен
    // документ), поэтому проверяется по каретке TextEdit.
    void gotoFieldMovesCursor();
    // Парная скобка: вложенность считается по тексту, скобка справа и слева
    // от каретки равноправны, непарная — просто без пары.
    void bracketPairFindsMatch();
    // Ctrl+.: действия сервера у каретки — тот же путь, что у панели
    // «Проблемы», но без её модели.
    void codeActionsAtCaret();
    // Alt+F12: определение островком — тот же вопрос, но другим вызовом, а
    // обычный F12 остаётся переходом. Соседние ветки клавиши не должны
    // перехватывать чужое сочетание.
    void altF12AsksForPeek();
    // Ctrl+F12 и Ctrl+Alt+F12: реализация и тип — порядок веток тот же капкан.
    void ctrlF12AsksImplementation();
    // Shift+Alt+F по выделению: редактор отдаёт смещения контроллеру (строки
    // считает он — у него документ и LSP-координаты), а без выделения говорит
    // false, чтобы Main форматировал файл целиком.
    void formatSelectionAsksForLines();
    // Привязка документа к редактору не делает вкладку изменённой: рамку
    // документа QTextDocument считает правкой, а человек ничего не правил.
    void bindingDocumentDoesNotDirtyIt();
    // Мультикурсор: Ctrl+D и ввод во всех каретках — одной записью undo-стека,
    // плюс столбик Ctrl+Alt+↓ и Backspace в каждой.
    void caretListEditsOnce();
    // То же в настоящем редакторе настоящими клавишами: Ctrl+D и ввод.
    void ctrlDAndTypingAtCarets();
    // Автозакрытие пар (editor.autoClosingBrackets): «(» ставит «()» и каретку
    // внутрь, «)» при стоящей «)» переступает её, пары нет перед словом.
    void autoclosePairs();
    // Подавление на всех каретках сразу: если хоть у одной пары не получилось,
    // её не ставит никто.
    void autocloseSuppressedAtAllCarets();
    // Доводка автозакрытия: beforeWhitespace, languageDefined (в строке и
    // комментарии пары нет), autoClosingDelete и autoSurround.
    void autocloseModesAndDelete();
    // Закреплённая строка без карты объявлений: цепочка по отступам.
    void stickyIndentChain();
    // То же настоящими нажатиями в настоящем редакторе.
    void autocloseWithRealKeys();
    // Ctrl+Shift+F7: вхождения слова под кареткой — целым словом и с учётом
    // регистра; поиск и пара скобок при этом не теряют свой фон.
    void occurrencesOfWordUnderCaret();
    // То же настоящими клавишами: повторное нажатие снимает, Esc тоже, а уход
    // каретки из слова гасит подсветку сам.
    void ctrlShiftF7TogglesOccurrences();
    // Сворачивание по отступу: область — строки глубже по отступу, спрятанная
    // строка остаётся в документе с нулевой высотой (текст, undo и LSP видят
    // файл целиком), высота текста считается по видимому.
    void foldingByIndent();
    // Каретка в спрятанном разворачивает область: править невидимый текст
    // нельзя. Плюс «свернуть всё» / «развернуть всё».
    void foldingUnfoldsAtCaret();
    // Ghost-text: ответ модели показывается у каретки, Tab вставляет его одной
    // правкой, Esc и уход каретки снимают; ответ на прежнее место не виден.
    void ghostTextAcceptAndCancel();
    // Метки правки агента: список строк для слоя отрисовки и сигнал к
    // перерисовке — только на настоящее изменение.
    void diffMarksState();
};

// Выделение → диапазон для форматирования: чистая арифметика по документу.
// Проверяется без окна и без сервера — важно только, какие строки уйдут
// серверу: иначе Shift+Home выровнял бы и строку под курсором.
class TestFormatRange : public QObject
{
    Q_OBJECT

private slots:
    void wholeLinesFromSelection();
    void endAtLineStartKeepsPreviousLine();
    void emptyAndBrokenSelectionsAskNothing();
};

// Правки сервера в буфер (formatOnSave): сервер видел буфер, а на диске текст
// старее, поэтому правки ложатся в QTextDocument. Чистая арифметика —
// проверяется без окна, без файлов и без сервера.
class TestDocumentEdits : public QObject
{
    Q_OBJECT

private slots:
    void editsAppliedFromEnd();
    void columnPastLineEndMeansLineEnd();
    void overlappingEditsChangeNothing();
    // Две вставки в одну позицию: порядок задаёт сервер, а не std::sort.
    void insertsAtSamePositionKeepOrder();
};

// editor.ini: умолчания, запись-чтение и границы. Путь подменяется
// CHUI_EDITOR_INI — боевой файл разработчика тесты не трогают.
class TestEditorSettings : public QObject
{
    Q_OBJECT

private slots:
    void defaultsWithoutFile();
    void roundTripAndBounds();
    void autosaveModesOnEvents();
    void autoOpenDroppedFileIsExplorerGroup();
};

void TestEditorSettings::defaultsWithoutFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Прежнее значение возвращаем: в main он выставлен на весь прогон, и
    // стереть его значило бы пустить следующие тесты в боевой editor.ini.
    const QByteArray savedIni = qgetenv("CHUI_EDITOR_INI");
    qputenv("CHUI_EDITOR_INI", QFile::encodeName(dir.path() + "/editor.ini"));
    const EditorSettings settings = EditorSettings::load();
    // Умолчания — те же, что были зашиты в QML до появления раздела.
    QCOMPARE(settings.fontSize, 13);
    QCOMPARE(settings.wrapLines, false);
    QCOMPARE(settings.indentWidth, 4);
    // Уборка текста и автосохранение по умолчанию выключены: Ctrl+S не должен
    // молча переписывать файл, а таймер — писать его без спроса.
    QCOMPARE(settings.trimTrailingWhitespace, false);
    QCOMPARE(settings.insertFinalNewline, false);
    // Форматирование перед записью — тоже по умолчанию выключено: Ctrl+S не
    // должен сам звать сервер, пока этого не попросили.
    QCOMPARE(settings.formatOnSave, false);
    QCOMPARE(settings.autosaveSeconds, 0);
    // Автозакрытие пар включено по умолчанию — как в VS Code, и по языку
    // (в строке и комментарии пары нет).
    QCOMPARE(settings.autoClosingBrackets, EditorSettings::AutocloseMode::LanguageDefined);
    QCOMPARE(settings.autoClosingDelete, true);
    QCOMPARE(settings.autoSurround, true);
    // Ghost-text выключен: текст файла уходит провайдеру, включают осознанно.
    QCOMPARE(settings.ghostText, false);
    // Брошенный извне файл по умолчанию открывается — как в VS Code.
    QCOMPARE(settings.autoOpenDroppedFile, true);
    qputenv("CHUI_EDITOR_INI", savedIni);
}

void TestEditorSettings::roundTripAndBounds()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray savedIni = qgetenv("CHUI_EDITOR_INI");
    qputenv("CHUI_EDITOR_INI", QFile::encodeName(dir.path() + "/editor.ini"));

    EditorSettings settings;
    settings.fontSize = 17;
    settings.wrapLines = true;
    settings.indentWidth = 2;
    settings.trimTrailingWhitespace = true;
    settings.insertFinalNewline = true;
    settings.formatOnSave = true;
    settings.autosaveSeconds = 30;
    settings.autoClosingBrackets = EditorSettings::AutocloseMode::BeforeWhitespace;
    settings.autoClosingDelete = false;
    settings.autoSurround = false;
    settings.ghostText = true;
    QString error;
    QVERIFY2(settings.save(&error), qPrintable(error));
    const EditorSettings loaded = EditorSettings::load();
    QCOMPARE(loaded.fontSize, 17);
    QCOMPARE(loaded.wrapLines, true);
    QCOMPARE(loaded.indentWidth, 2);
    QCOMPARE(loaded.trimTrailingWhitespace, true);
    QCOMPARE(loaded.insertFinalNewline, true);
    QCOMPARE(loaded.formatOnSave, true);
    QCOMPARE(loaded.autosaveSeconds, 30);
    QCOMPARE(loaded.autoClosingBrackets, EditorSettings::AutocloseMode::BeforeWhitespace);
    QCOMPARE(loaded.autoClosingDelete, false);
    QCOMPARE(loaded.autoSurround, false);
    QCOMPARE(loaded.ghostText, true);

    // Из файла может прийти что угодно (правили руками) — значения зажимаются:
    // иначе шрифт в 1 px или шаг в 40 развалили бы раскладку редактора.
    // Пишем через QSettings, а не байтами: тот кэширует разобранный файл и
    // подмену «снаружи» в том же процессе не заметит, а боевой сценарий —
    // именно правка значения, а не mtime.
    {
        QSettings ini(EditorSettings::filePath(), QSettings::IniFormat);
        ini.beginGroup(QStringLiteral("editor"));
        ini.setValue(QStringLiteral("fontSize"), 1);
        ini.setValue(QStringLiteral("indentWidth"), 40);
        ini.setValue(QStringLiteral("wrapLines"), true);
        ini.endGroup();
        ini.sync();
    }
    const EditorSettings clamped = EditorSettings::load();
    QCOMPARE(clamped.fontSize, EditorSettings::kMinFontSize);
    QCOMPARE(clamped.indentWidth, EditorSettings::kMaxIndent);

    // Запись зажимает тоже: файл пишут не только из окна настроек.
    EditorSettings wild;
    wild.fontSize = 100;
    wild.indentWidth = 0;
    QVERIFY(wild.save());
    const EditorSettings saved = EditorSettings::load();
    QCOMPARE(saved.fontSize, EditorSettings::kMaxFontSize);
    QCOMPARE(saved.indentWidth, EditorSettings::kMinIndent);

    // Старый ini: autoClosingBrackets лежал булевым значением. true — как было
    // (пары ставить), false — выключено; чужое имя — тоже off.
    {
        QSettings ini(EditorSettings::filePath(), QSettings::IniFormat);
        ini.beginGroup(QStringLiteral("editor"));
        ini.setValue(QStringLiteral("autoClosingBrackets"), true);
        ini.endGroup();
        ini.sync();
    }
    QCOMPARE(EditorSettings::load().autoClosingBrackets,
             EditorSettings::AutocloseMode::LanguageDefined);
    {
        QSettings ini(EditorSettings::filePath(), QSettings::IniFormat);
        ini.beginGroup(QStringLiteral("editor"));
        ini.setValue(QStringLiteral("autoClosingBrackets"), false);
        ini.endGroup();
        ini.sync();
    }
    QCOMPARE(EditorSettings::load().autoClosingBrackets, EditorSettings::AutocloseMode::Off);
    QCOMPARE(EditorSettings::autocloseModeFromName(QStringLiteral("sometimes")),
             EditorSettings::AutocloseMode::Off);
    qputenv("CHUI_EDITOR_INI", savedIni);
}

// Автосохранение по событиям: режим (files.autoSave) и момент, когда он пишет.
// Политика — одна на таймер, потерю фокуса редактором и уход из окна.
void TestEditorSettings::autosaveModesOnEvents()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray savedIni = qgetenv("CHUI_EDITOR_INI");
    qputenv("CHUI_EDITOR_INI", QFile::encodeName(dir.path() + "/editor.ini"));

    // По умолчанию — выключено, и ни одно событие ничего не пишет.
    EditorSettings settings;
    QCOMPARE(settings.autosaveMode, EditorSettings::AutosaveMode::Off);
    QCOMPARE(settings.autosaveOn(QStringLiteral("afterDelay")), false);
    QCOMPARE(settings.autosaveOn(QStringLiteral("focusChange")), false);
    QCOMPARE(settings.autosaveOn(QStringLiteral("windowChange")), false);

    // Таймер без периода не тикает: afterDelay с нулём секунд — всё равно off.
    settings.autosaveMode = EditorSettings::AutosaveMode::AfterDelay;
    settings.autosaveSeconds = 0;
    QCOMPARE(settings.autosaveOn(QStringLiteral("afterDelay")), false);
    settings.autosaveSeconds = 30;
    QCOMPARE(settings.autosaveOn(QStringLiteral("afterDelay")), true);
    QCOMPARE(settings.autosaveOn(QStringLiteral("focusChange")), false);
    QCOMPARE(settings.autosaveOn(QStringLiteral("windowChange")), false);

    // Событийные режимы от периода не зависят и чужих событий не ловят.
    settings.autosaveMode = EditorSettings::AutosaveMode::OnFocusChange;
    QCOMPARE(settings.autosaveOn(QStringLiteral("focusChange")), true);
    QCOMPARE(settings.autosaveOn(QStringLiteral("afterDelay")), false);
    QCOMPARE(settings.autosaveOn(QStringLiteral("windowChange")), false);
    settings.autosaveMode = EditorSettings::AutosaveMode::OnWindowChange;
    QCOMPARE(settings.autosaveOn(QStringLiteral("windowChange")), true);
    QCOMPARE(settings.autosaveOn(QStringLiteral("focusChange")), false);

    // Имена туда и обратно — те же строки, что в editor.ini и QML.
    const QVector<QString> names = {QStringLiteral("off"), QStringLiteral("afterDelay"),
                                    QStringLiteral("onFocusChange"),
                                    QStringLiteral("onWindowChange")};
    for (const QString &name : names)
        QCOMPARE(EditorSettings::autosaveModeName(EditorSettings::autosaveModeFromName(name)),
                 name);
    // Чужое имя — off, а не падение: файл могли править руками.
    QCOMPARE(EditorSettings::autosaveModeFromName(QStringLiteral("always")),
             EditorSettings::AutosaveMode::Off);

    // Круг файла: режим переживает перезапуск вместе с периодом.
    EditorSettings write;
    write.autosaveMode = EditorSettings::AutosaveMode::OnWindowChange;
    write.autosaveSeconds = 60;
    QVERIFY(write.save());
    const EditorSettings loaded = EditorSettings::load();
    QCOMPARE(loaded.autosaveMode, EditorSettings::AutosaveMode::OnWindowChange);
    QCOMPARE(loaded.autosaveSeconds, 60);

    // Старый ini без autosaveMode: есть период — значит таймер, как и было.
    {
        QSettings ini(EditorSettings::filePath(), QSettings::IniFormat);
        ini.beginGroup(QStringLiteral("editor"));
        ini.remove(QStringLiteral("autosaveMode"));
        ini.setValue(QStringLiteral("autosaveSeconds"), 15);
        ini.endGroup();
        ini.sync();
    }
    const EditorSettings legacy = EditorSettings::load();
    QCOMPARE(legacy.autosaveMode, EditorSettings::AutosaveMode::AfterDelay);
    QCOMPARE(legacy.autosaveOn(QStringLiteral("afterDelay")), true);
    QCOMPARE(legacy.autosaveOn(QStringLiteral("focusChange")), false);
    qputenv("CHUI_EDITOR_INI", savedIni);
}

// Проводник: autoOpenDroppedFile лежит в своей группе «explorer» того же
// editor.ini — ключ так и называется в VS Code, а отдельный файл настроек
// ради одного булева развёл бы правило «где лежит настройка».
void TestEditorSettings::autoOpenDroppedFileIsExplorerGroup()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray savedIni = qgetenv("CHUI_EDITOR_INI");
    qputenv("CHUI_EDITOR_INI", QFile::encodeName(dir.path() + "/editor.ini"));

    EditorSettings settings;
    settings.autoOpenDroppedFile = false;
    QString error;
    QVERIFY2(settings.save(&error), qPrintable(error));
    QCOMPARE(EditorSettings::load().autoOpenDroppedFile, false);
    // Ключ — именно в группе explorer, а группу редактора он не трогает.
    {
        QSettings ini(EditorSettings::filePath(), QSettings::IniFormat);
        ini.beginGroup(QStringLiteral("explorer"));
        QCOMPARE(ini.value(QStringLiteral("autoOpenDroppedFile")).toBool(), false);
        ini.endGroup();
        ini.beginGroup(QStringLiteral("editor"));
        QVERIFY(!ini.contains(QStringLiteral("autoOpenDroppedFile")));
        ini.endGroup();
    }

    // Правка ключа руками — тоже читается; чужое значение — не true.
    {
        QSettings ini(EditorSettings::filePath(), QSettings::IniFormat);
        ini.beginGroup(QStringLiteral("explorer"));
        ini.setValue(QStringLiteral("autoOpenDroppedFile"), true);
        ini.endGroup();
        ini.sync();
    }
    QCOMPARE(EditorSettings::load().autoOpenDroppedFile, true);
    qputenv("CHUI_EDITOR_INI", savedIni);
}

void TestCodeEditor::enterUsesIndentWidth()
{
    // Четыре по умолчанию — как TabWidth в .clang-format проекта: цифра одна
    // на C++, QML и стиль форматирования, поэтому она и держится здесь.
    QCOMPARE(CodeEditorItem::kDefaultIndentWidth, 4);

    CodeDocument document;
    document.setFileContent(QStringLiteral("/tmp/chui-indent.cpp"), QStringLiteral("void f() {}"));
    CodeEditorItem editor;
    editor.setDocument(&document);
    QCOMPARE(editor.indentWidth(), CodeEditorItem::kDefaultIndentWidth);

    // Шаг 2: Enter после '{' углубляется на два пробела, а не на «4».
    editor.setIndentWidth(2);
    const int brace = document.contents().indexOf(QLatin1Char('{'));
    QVERIFY(brace > 0);
    editor.setSelection(brace + 1, brace + 1);
    editor.insertNewline();
    QCOMPARE(document.contents(), QStringLiteral("void f() {\n  \n}"));

    // Вне разумного — не отступ: 0 и 99 обрезаются до 1 и 8.
    editor.setIndentWidth(0);
    QCOMPARE(editor.indentWidth(), 1);
    editor.setIndentWidth(99);
    QCOMPARE(editor.indentWidth(), 8);
}

void TestCodeEditor::bracketPairFindsMatch()
{
    CodeDocument document;
    const QString text = QStringLiteral("void f()\n{\n    if (a) { b(); }\n}\n");
    document.setFileContent(QStringLiteral("/tmp/chui-brackets.cpp"), text);
    CodeEditorItem editor;
    editor.setDocument(&document);

    // Каретка перед '{' функции: пара — последняя '}' файла, а не вложенная.
    const int open = text.indexOf(QLatin1Char('{'));
    const int close = text.lastIndexOf(QLatin1Char('}'));
    QVariantMap pair = editor.bracketPairAt(open);
    QCOMPARE(pair.value(QStringLiteral("found")).toBool(), true);
    QCOMPARE(pair.value(QStringLiteral("at")).toInt(), open);
    QCOMPARE(pair.value(QStringLiteral("match")).toInt(), close);

    // Каретка сразу после скобки — та же пара: смотрим и символ слева.
    pair = editor.bracketPairAt(open + 1);
    QCOMPARE(pair.value(QStringLiteral("at")).toInt(), open);

    // Закрывающая ищет назад: у вложенной '}' пара — вложенная '{'.
    const int innerOpen = text.indexOf(QLatin1Char('{'), open + 1);
    const int innerClose = text.indexOf(QLatin1Char('}'), innerOpen);
    QVERIFY(innerOpen > open);
    pair = editor.bracketPairAt(innerClose);
    QCOMPARE(pair.value(QStringLiteral("at")).toInt(), innerClose);
    QCOMPARE(pair.value(QStringLiteral("match")).toInt(), innerOpen);

    // Подсветка возвращает позицию пары — по ней Ctrl+M и решает, куда идти.
    QCOMPARE(editor.highlightBracketPair(open), close);
    // Повторный вызов на той же паре — ничего не меняет и не падает.
    QCOMPARE(editor.highlightBracketPair(open), close);

    // Не скобка — пары нет, и подсветка снимается.
    QCOMPARE(editor.bracketPairAt(text.indexOf(QStringLiteral("void")))
                 .value(QStringLiteral("found"))
                 .toBool(),
             false);
    QCOMPARE(editor.highlightBracketPair(text.indexOf(QStringLiteral("void"))), -1);

    // Непарная скобка: пара не находится, но это не ошибка.
    document.setFileContent(QStringLiteral("/tmp/chui-unbalanced.cpp"),
                            QStringLiteral("void f() {"));
    const int lonely = document.contents().indexOf(QLatin1Char('{'));
    QCOMPARE(editor.bracketPairAt(lonely).value(QStringLiteral("found")).toBool(), false);
    QCOMPARE(editor.highlightBracketPair(lonely), -1);
}

// Ctrl+. в редакторе спрашивает действия сервера по месту каретки, а не по
// строке панели «Проблемы»: модель проблем в этом пути не участвует, и сервер
// отвечает правками и там, где диагностики нет (refactor). Список и заметку
// держит контроллер, поэтому в тесте его роль играет заглушка с теми же
// свойствами и методами.
void TestCodeEditor::codeActionsAtCaret()
{
    CodeDocument document;
    document.setFileContent(QStringLiteral("/tmp/chui-actions.cpp"),
                            QStringLiteral("int main()\n{\n    return 1;\n}\n"));

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "CodeEditorView {\n"
                                        "    width: 400; height: 200\n"
                                        "    controller: QtObject {\n"
                                        "        property var codeActions: []\n"
                                        "        property string codeActionsNote: ''\n"
                                        "        property int askedPosition: -1\n"
                                        "        property int appliedIndex: -1\n"
                                        "        function requestCodeActionsAtCursor(pos) {\n"
                                        "            askedPosition = pos\n"
                                        "            codeActions = [{index: 1,"
                                        "                            title: 'Заменить 1 на 0',"
                                        "                            disabled: ''}]\n"
                                        "        }\n"
                                        "        function applyCodeAction(index) {\n"
                                        "            appliedIndex = index\n"
                                        "        }\n"
                                        "    }\n"
                                        "    function putCaret(pos) { view.cursorPosition = pos }\n"
                                        "    function focusMe() { view.forceActiveFocus() }\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> editor(component.create());
    QVERIFY2(editor, qPrintable(component.errorString()));
    editor->setProperty("document", QVariant::fromValue(static_cast<QObject *>(&document)));

    QQuickWindow window;
    window.resize(500, 300);
    auto *item = qobject_cast<QQuickItem *>(editor.data());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "focusMe"));

    // Каретка в конце второй строки: сервер должен получить именно это место.
    const int caret = document.contents().indexOf(QStringLiteral("main")) + 4;
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "putCaret", Q_ARG(QVariant, QVariant(caret))));

    QObject *controller = editor->property("controller").value<QObject *>();
    QVERIFY(controller);
    // Настоящее нажатие Ctrl+.: иначе сочетание осталось бы функцией, которую
    // никто не зовёт.
    QTest::keyClick(&window, Qt::Key_Period, Qt::ControlModifier);
    QTRY_COMPARE(controller->property("askedPosition").toInt(), caret);

    // Меню открыто и показывает ответ сервера: пустое оно только пока его нет.
    auto *popup = editor->findChild<QObject *>(QStringLiteral("editorCodeActions"));
    QVERIFY2(popup, "в редакторе нет меню действий сервера");
    QCOMPARE(popup->property("visible").toBool(), true);
    QCOMPARE(editor->property("codeActions").value<QVariantList>().size(), 1);

    // Стрелка вниз по одному пункту замыкается на него же, Enter применяет
    // правку её номером — так же, как пункт меню панели.
    QVERIFY(
        QMetaObject::invokeMethod(editor.data(), "moveCodeAction", Q_ARG(QVariant, QVariant(1))));
    QCOMPARE(editor->property("codeActionIndex").toInt(), 0);
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "acceptCodeAction"));
    QCOMPARE(controller->property("appliedIndex").toInt(), 1);
    QCOMPARE(popup->property("visible").toBool(), false);
}

// Привязка документа — событие показа, а не правки: рамку документа
// QTextDocument считает правкой формата корневой рамки, и без сброса флага
// каждый открытый файл выглядел бы несохранённым (а снимок сессии — держал бы
// его текст как несохранённый).
void TestCodeEditor::bindingDocumentDoesNotDirtyIt()
{
    CodeDocument document;
    document.setFileContent(QStringLiteral("/tmp/chui-clean.cpp"),
                            QStringLiteral("int main()\n{\n    return 1;\n}\n"));
    QVERIFY(!document.isModified());

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "CodeEditorView {\n"
                                        "    width: 400; height: 200\n"
                                        "    controller: QtObject {\n"
                                        "        property var activeDocument: null\n"
                                        "        property int tabCount: 1\n"
                                        "    }\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> editor(component.create());
    QVERIFY2(editor, qPrintable(component.errorString()));
    editor->setProperty("document", QVariant::fromValue(static_cast<QObject *>(&document)));

    QQuickWindow window;
    window.resize(500, 300);
    auto *item = qobject_cast<QQuickItem *>(editor.data());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    window.show();
    // Документ действительно привязан и рамка снята — иначе проверка ниже
    // прошла бы и без правки.
    QTRY_VERIFY(document.textDocument()->documentMargin() == 0);
    item->forceActiveFocus();
    QTest::qWait(200);

    QVERIFY2(!document.isModified(), "показ файла пометил вкладку изменённой");
    QVERIFY(!document.textDocument()->isModified());
    // И отмена ничего не откатывает: правка рамки в undo-стек не попала.
    document.textDocument()->undo();
    QCOMPARE(document.contents(), QStringLiteral("int main()\n{\n    return 1;\n}\n"));
}

// Alt+F12 — определение в просмотре (VS Code, JetBrains): тот же вопрос к
// серверу, но ответ ложится в островок, а не открывает вкладку. Проверяется
// настоящим нажатием: ошибка в порядке веток F12/SF12/Alt+F12 иначе видна
// только руками.
void TestCodeEditor::altF12AsksForPeek()
{
    CodeDocument document;
    const QString text =
        QStringLiteral("int target() { return 1; }\nint main()\n{\n    return target();\n}\n");
    document.setFileContent(QStringLiteral("/tmp/chui-peek.cpp"), text);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "CodeEditorView {\n"
                                        "    width: 400; height: 200\n"
                                        "    controller: QtObject {\n"
                                        "        property int peekPosition: -1\n"
                                        "        property int definitionPosition: -1\n"
                                        "        function requestPeekDefinition(pos) {\n"
                                        "            peekPosition = pos\n"
                                        "        }\n"
                                        "        function requestDefinition(pos) {\n"
                                        "            definitionPosition = pos\n"
                                        "        }\n"
                                        "    }\n"
                                        "    function putCaret(pos) { view.cursorPosition = pos }\n"
                                        "    function focusMe() { view.forceActiveFocus() }\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> editor(component.create());
    QVERIFY2(editor, qPrintable(component.errorString()));
    editor->setProperty("document", QVariant::fromValue(static_cast<QObject *>(&document)));

    QQuickWindow window;
    window.resize(500, 300);
    auto *item = qobject_cast<QQuickItem *>(editor.data());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "focusMe"));

    // Каретка на вызове target(): именно про это место и спрашиваем.
    const int caret = text.indexOf(QStringLiteral("target();"));
    QVERIFY(caret > 0);
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "putCaret", Q_ARG(QVariant, QVariant(caret))));

    QObject *controller = editor->property("controller").value<QObject *>();
    QVERIFY(controller);
    QSignalSpy peekAsked(editor.data(), SIGNAL(peekDefinitionRequested()));
    QVERIFY(peekAsked.isValid());

    QTest::keyClick(&window, Qt::Key_F12, Qt::AltModifier);
    QTRY_COMPARE(controller->property("peekPosition").toInt(), caret);
    // Островок показывает EditorPane — редактор только говорит, что пора.
    QCOMPARE(peekAsked.count(), 1);
    QCOMPARE(controller->property("definitionPosition").toInt(), -1);

    // Обычный F12 остался переходом, а не вторым просмотром.
    QTest::keyClick(&window, Qt::Key_F12, Qt::NoModifier);
    QTRY_COMPARE(controller->property("definitionPosition").toInt(), caret);
    QCOMPARE(peekAsked.count(), 1);
}

// Ctrl+F12 — реализация, Ctrl+Alt+F12 — тип: ветки стоят выше Shift+F12 и
// обычного F12, иначе те забрали бы сочетание себе.
void TestCodeEditor::ctrlF12AsksImplementation()
{
    CodeDocument document;
    const QString text = QStringLiteral("struct Base { virtual void run(); };\n"
                                        "struct Impl : Base {};\n");
    document.setFileContent(QStringLiteral("/tmp/chui-implementation.cpp"), text);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "CodeEditorView {\n"
                                        "    width: 400; height: 200\n"
                                        "    controller: QtObject {\n"
                                        "        property int implementationPosition: -1\n"
                                        "        property int typePosition: -1\n"
                                        "        property int definitionPosition: -1\n"
                                        "        function requestImplementation(pos) {\n"
                                        "            implementationPosition = pos\n"
                                        "        }\n"
                                        "        function requestTypeDefinition(pos) {\n"
                                        "            typePosition = pos\n"
                                        "        }\n"
                                        "        function requestDefinition(pos) {\n"
                                        "            definitionPosition = pos\n"
                                        "        }\n"
                                        "    }\n"
                                        "    function putCaret(pos) { view.cursorPosition = pos }\n"
                                        "    function focusMe() { view.forceActiveFocus() }\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> editor(component.create());
    QVERIFY2(editor, qPrintable(component.errorString()));
    editor->setProperty("document", QVariant::fromValue(static_cast<QObject *>(&document)));

    QQuickWindow window;
    window.resize(500, 300);
    auto *item = qobject_cast<QQuickItem *>(editor.data());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "focusMe"));

    const int caret = text.indexOf(QStringLiteral("void run();"));
    QVERIFY(caret > 0);
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "putCaret", Q_ARG(QVariant, QVariant(caret))));

    QObject *controller = editor->property("controller").value<QObject *>();
    QVERIFY(controller);

    QTest::keyClick(&window, Qt::Key_F12, Qt::ControlModifier);
    QTRY_COMPARE(controller->property("implementationPosition").toInt(), caret);
    // Обычный переход не сработал: Ctrl+F12 — это реализация, а не F12.
    QCOMPARE(controller->property("definitionPosition").toInt(), -1);

    // Ctrl+Alt+F12 — тип, и это отдельный запрос, а не второй раз реализация.
    QTest::keyClick(&window, Qt::Key_F12, Qt::ControlModifier | Qt::AltModifier);
    QTRY_COMPARE(controller->property("typePosition").toInt(), caret);
    QCOMPARE(controller->property("implementationPosition").toInt(), caret);

    // Обычный F12 остался переходом к определению.
    QTest::keyClick(&window, Qt::Key_F12, Qt::NoModifier);
    QTRY_COMPARE(controller->property("definitionPosition").toInt(), caret);
}

// Shift+Alt+F по выделению: какие строки выравнивать — решает контроллер (у него
// документ и LSP-координаты), редактор отдаёт только смещения. Без выделения он
// говорит false — тогда Main форматирует файл целиком, как раньше.
void TestCodeEditor::formatSelectionAsksForLines()
{
    CodeDocument document;
    const QString text = QStringLiteral("int a=1;\nint b = 2;\nint c = 3;\n");
    document.setFileContent(QStringLiteral("/tmp/chui-format-selection.cpp"), text);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "CodeEditorView {\n"
                                        "    width: 400; height: 200\n"
                                        "    controller: QtObject {\n"
                                        // Список действий сервера редактор читает всегда:
                                        // без этих двух свойств QML ругается в лог.
                                        "        property var codeActions: []\n"
                                        "        property string codeActionsNote: ''\n"
                                        "        property int from: -1\n"
                                        "        property int to: -1\n"
                                        "        function formatSelection(a, b) {\n"
                                        "            from = a\n"
                                        "            to = b\n"
                                        "        }\n"
                                        "    }\n"
                                        "    function selectRange(a, b) { view.select(a, b) }\n"
                                        "    function ask() { return formatSelection() }\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> editor(component.create());
    QVERIFY2(editor, qPrintable(component.errorString()));
    editor->setProperty("document", QVariant::fromValue(static_cast<QObject *>(&document)));

    QObject *controller = editor->property("controller").value<QObject *>();
    QVERIFY(controller);

    // Выделение с середины второй строки до середины третьей: наружу уходят
    // ровно смещения выделения — целые строки из них делает FormatRange.
    const int from = text.indexOf(QStringLiteral("b ="));
    const int to = text.indexOf(QStringLiteral("3;"));
    QVERIFY(from > 0 && to > from);
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "selectRange", Q_ARG(QVariant, QVariant(from)),
                                      Q_ARG(QVariant, QVariant(to))));

    QVariant asked;
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "ask", Q_RETURN_ARG(QVariant, asked)));
    QCOMPARE(asked.toBool(), true);
    QCOMPARE(controller->property("from").toInt(), from);
    QCOMPARE(controller->property("to").toInt(), to);

    // Каретка без выделения: это не «путь выделения», а команда без него —
    // false отдаёт решение Main (файл целиком), и контроллер не дёргается.
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "selectRange", Q_ARG(QVariant, QVariant(from)),
                                      Q_ARG(QVariant, QVariant(from))));
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "ask", Q_RETURN_ARG(QVariant, asked)));
    QCOMPARE(asked.toBool(), false);
    QCOMPARE(controller->property("to").toInt(), to);
}

// Мультикурсор в C++: Ctrl+D собирает каретки на вхождения слова, ввод идёт в
// каждую, а Ctrl+Z снимает всю группу одной записью — иначе откат возвращал бы
// по одному символу, а позиции кареток разъехались бы с текстом.
void TestCodeEditor::caretListEditsOnce()
{
    CodeDocument document;
    const QString text = QStringLiteral("int foo = 1;\nint bar = foo;\nint baz = foo + foo;\n");
    document.setFileContent(QStringLiteral("/tmp/chui-multi.cpp"), text);
    CodeEditorItem editor;
    editor.setDocument(&document);

    const int first = text.indexOf(QStringLiteral("foo"));
    QVERIFY(first > 0);
    editor.setSelection(first, first);

    // Первое нажатие только выделяет слово под кареткой — правки ещё нет.
    QVERIFY(editor.selectNextOccurrence());
    QCOMPARE(editor.anchorPosition(), first);
    QCOMPARE(editor.caretPosition(), first + 3);
    QCOMPARE(editor.extraCursorCount(), 0);

    // Следующие — каретка на каждое вхождение: всего их в файле четыре.
    QVERIFY(editor.selectNextOccurrence());
    QCOMPARE(editor.extraCursorCount(), 1);
    QVERIFY(editor.selectNextOccurrence());
    QCOMPARE(editor.extraCursorCount(), 2);
    QVERIFY(editor.selectNextOccurrence());
    QCOMPARE(editor.extraCursorCount(), 3);
    // Больше вхождений нет — второе нажатие на то же место ничего не добавит.
    QVERIFY(!editor.selectNextOccurrence());
    QCOMPARE(editor.extraCursorCount(), 3);

    // Список для отрисовки — в порядке документа, без дублей.
    const QVariantList carets = editor.extraCursors();
    QCOMPARE(carets.size(), 3);
    for (int i = 1; i < carets.size(); ++i) {
        QVERIFY(carets.at(i).toMap().value(QStringLiteral("start")).toInt() >
                carets.at(i - 1).toMap().value(QStringLiteral("start")).toInt());
    }

    // Ввод — сразу во всех четырёх каретках.
    QVERIFY(editor.insertTextAtCarets(QStringLiteral("x")));
    QCOMPARE(document.contents(), QStringLiteral("int x = 1;\nint bar = x;\nint baz = x + x;\n"));
    // Каретка основной — сразу за вставленной буквой (слово из трёх букв
    // заменено одной), а не на прежнем месте конца слова.
    QCOMPARE(editor.caretPosition(), first + 1);

    // Один Ctrl+Z снимает всю группу: четыре правки — одна запись.
    editor.undo();
    QCOMPARE(document.contents(), text);
    // Позиции кареток после отката неизвестны — сворачиваем до одной.
    QCOMPARE(editor.extraCursorCount(), 0);

    // Столбик: Ctrl+Alt+↓ добавляет каретку на строку ниже в той же колонке,
    // опираясь на крайнюю — так повторное нажатие набирает столбик.
    const int column = text.indexOf(QStringLiteral(" ="), first) + 1;
    editor.setSelection(column, column);
    QVERIFY(editor.addCursorAtLineOffset(1));
    QCOMPARE(editor.extraCursorCount(), 1);
    QVERIFY(editor.addCursorAtLineOffset(1));
    QCOMPARE(editor.extraCursorCount(), 2);
    // Каждая каретка — на своей строке и в той же колонке.
    const QVariantList stack = editor.extraCursors();
    QCOMPARE(stack.size(), 2);
    QCOMPARE(editor.lineAt(stack.at(0).toMap().value(QStringLiteral("start")).toInt()), 2);
    QCOMPARE(editor.lineAt(stack.at(1).toMap().value(QStringLiteral("start")).toInt()), 3);

    // Backspace в каждой каретке: у всех трёх удаляется пробел перед '=' —
    // по одному символу слева от своей каретки.
    QVERIFY(editor.deleteBackwardAtCarets());
    QCOMPARE(document.contents(),
             QStringLiteral("int foo= 1;\nint bar= foo;\nint baz= foo + foo;\n"));
    // Удаление есть — каретки не сворачиваются, их по-прежнему три.
    QCOMPARE(editor.extraCursorCount(), 2);

    // Каретка в заданное место — и повтор не дубль: две каретки в одном месте
    // вставили бы текст дважды.
    editor.clearExtraCursors();
    QCOMPARE(editor.extraCursorCount(), 0);
    QVERIFY(editor.addCursorAt(text.indexOf(QStringLiteral("bar"))));
    QVERIFY(!editor.addCursorAt(text.indexOf(QStringLiteral("bar"))));
    QCOMPARE(editor.extraCursorCount(), 1);

    // Alt+клик: TextEdit уже увёл каретку на место щелчка, поэтому каретка
    // добавляется туда, где она была до него (как в VS Code: место щелчка —
    // основной, прежнее остаётся второй).
    editor.clearExtraCursors();
    editor.setSelection(8, 8);
    editor.setSelection(17, 17);
    QVERIFY(editor.addCursorAtPreviousCaret());
    QCOMPARE(editor.extraCursorCount(), 1);
    QCOMPARE(editor.extraCursors().first().toMap().value(QStringLiteral("start")).toInt(), 8);
    // Ещё один такой щелчок: место каретки снова сменилось — прежние лишние
    // каретки сняты, а старая каретка добавилась заново.
    editor.setSelection(30, 30);
    QCOMPARE(editor.extraCursorCount(), 0);
    QVERIFY(editor.addCursorAtPreviousCaret());
    QCOMPARE(editor.extraCursors().first().toMap().value(QStringLiteral("start")).toInt(), 17);

    // Смена документа каретки прежнего файла не сохраняет.
    document.setFileContent(QStringLiteral("/tmp/chui-multi-2.cpp"), QStringLiteral("int a;\n"));
    editor.setDocument(&document);
    QCOMPARE(editor.extraCursorCount(), 0);
}

// Ctrl+D и ввод в настоящем редакторе — настоящими нажатиями. Нативный TextEdit
// правит только свою каретку, поэтому ввод при нескольких каретках идёт через
// CodeEditorItem::insertTextAtCarets, а событие забирается у TextEdit.
void TestCodeEditor::ctrlDAndTypingAtCarets()
{
    CodeDocument document;
    const QString text = QStringLiteral("int foo = 1;\nint bar = foo;\n");
    document.setFileContent(QStringLiteral("/tmp/chui-multi-qml.cpp"), text);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(
        QByteArrayLiteral("import QtQuick\n"
                          "import ChuiIde\n"
                          "CodeEditorView {\n"
                          "    width: 400; height: 200\n"
                          "    function putCaret(pos) { view.cursorPosition = pos }\n"
                          "    function focusMe() { view.forceActiveFocus() }\n"
                          "    function caret() { return view.cursorPosition }\n"
                          "    function selectionFrom() { return view.selectionStart }\n"
                          "    function selectionTo() { return view.selectionEnd }\n"
                          "    function posAt(x, y) { return view.positionAt(x, y) }\n"
                          "}\n"),
        QUrl());
    QScopedPointer<QObject> editor(component.create());
    QVERIFY2(editor, qPrintable(component.errorString()));
    editor->setProperty("document", QVariant::fromValue(static_cast<QObject *>(&document)));

    QQuickWindow window;
    window.resize(500, 300);
    auto *item = qobject_cast<QQuickItem *>(editor.data());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "focusMe"));

    const int first = text.indexOf(QStringLiteral("foo"));
    QVERIFY(first > 0);
    QVERIFY(
        QMetaObject::invokeMethod(editor.data(), "putCaret", Q_ARG(QVariant, QVariant(first + 1))));

    // Первый Ctrl+D — слово выделено, кареток пока одна (вторая — в TextEdit).
    QTest::keyClick(&window, Qt::Key_D, Qt::ControlModifier);
    QTRY_COMPARE(editor->property("extraCursorCount").toInt(), 0);
    QVariant from;
    QVariant to;
    QVERIFY(
        QMetaObject::invokeMethod(editor.data(), "selectionFrom", Q_RETURN_ARG(QVariant, from)));
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "selectionTo", Q_RETURN_ARG(QVariant, to)));
    QCOMPARE(from.toInt(), first);
    QCOMPARE(to.toInt(), first + 3);

    // Второй — вторая каретка на второе вхождение и два прямоугольника в
    // отрисовке (по одному на каждое выделение).
    QTest::keyClick(&window, Qt::Key_D, Qt::ControlModifier);
    QTRY_COMPARE(editor->property("extraCursorCount").toInt(), 1);
    // Прямоугольник для отрисовки — ровно один (у выделения одна полоска):
    // список берётся у самого редактора — по нему Repeater и рисует. Смотрим и
    // сам слой: связка «список → нарисованные полоски» иначе видна только
    // глазами.
    QCOMPARE(editor->property("multiCaretRects").toList().size(), 1);
    auto *caretLayer = editor->findChild<QObject *>(QStringLiteral("editorCaretRects"));
    QVERIFY2(caretLayer, "в редакторе нет слоя кареток");
    QTRY_COMPARE(caretLayer->property("count").toInt(), 1);
    QQuickItem *drawnCaret = nullptr;
    QVERIFY(QMetaObject::invokeMethod(caretLayer, "itemAt", Q_RETURN_ARG(QQuickItem *, drawnCaret),
                                      Q_ARG(int, 0)));
    QVERIFY(drawnCaret);
    // Размер — по настоящему месту символов: полоска на строку, а не точка в
    // углу.
    QVERIFY(drawnCaret->width() > 0);
    QVERIFY(drawnCaret->height() > 0);

    // Ввод идёт в обе каретки и остаётся одной записью undo-стека.
    // QTest::keyClicks с окном нет (только с виджетом), а keyClick текст символа
    // не передаёт — набираем событием с текстом, как его шлёт клавиатура.
    QKeyEvent typeEvent(QEvent::KeyPress, Qt::Key_Q, Qt::NoModifier, QStringLiteral("Q"));
    QCoreApplication::sendEvent(&window, &typeEvent);
    QTRY_COMPARE(document.contents(), QStringLiteral("int Q = 1;\nint bar = Q;\n"));

    QTest::keyClick(&window, Qt::Key_Z, Qt::ControlModifier);
    QTRY_COMPARE(document.contents(), text);
    QCOMPARE(editor->property("extraCursorCount").toInt(), 0);

    // Esc сворачивает лишние каретки, не трогая текст. Каретку — снова внутрь
    // слова: после отката она там, где кончилась прежняя правка, а это уже не
    // слово.
    QVERIFY(
        QMetaObject::invokeMethod(editor.data(), "putCaret", Q_ARG(QVariant, QVariant(first + 1))));
    QTest::keyClick(&window, Qt::Key_D, Qt::ControlModifier);
    QTest::keyClick(&window, Qt::Key_D, Qt::ControlModifier);
    QTRY_COMPARE(editor->property("extraCursorCount").toInt(), 1);
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_COMPARE(editor->property("extraCursorCount").toInt(), 0);
    QCOMPARE(editor->property("multiCaretRects").toList().size(), 0);

    // Каретку подвинул сам TextEdit (стрелка, клик, буфер обмена) — лишние
    // каретки сворачиваются без отдельной клавиши: место, куда они указывали,
    // больше не то, где каретка.
    QTest::keyClick(&window, Qt::Key_D, Qt::ControlModifier);
    QTest::keyClick(&window, Qt::Key_D, Qt::ControlModifier);
    QTRY_COMPARE(editor->property("extraCursorCount").toInt(), 1);
    QTest::keyClick(&window, Qt::Key_Right);
    QTRY_COMPARE(editor->property("extraCursorCount").toInt(), 0);

    // Обычный клик ставит каретку силами самого TextEdit, а лишние каретки
    // сворачиваются: место каретки поменял не C++ (см. setSelection). Alt+клик
    // здесь не проверить — модификаторы щелчка до TapHandler в тесте не доходят
    // (он берёт их у наведения) — его механика проверена в caretListEditsOnce.
    QVariant clicked;
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "posAt", Q_RETURN_ARG(QVariant, clicked),
                                      Q_ARG(QVariant, QVariant(60)),
                                      Q_ARG(QVariant, QVariant(24))));
    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, QPoint(60, 24));
    QTRY_COMPARE(editor->property("extraCursorCount").toInt(), 0);
    QVariant caretAfterClick;
    QVERIFY(
        QMetaObject::invokeMethod(editor.data(), "caret", Q_RETURN_ARG(QVariant, caretAfterClick)));
    QCOMPARE(caretAfterClick.toInt(), clicked.toInt());
}

// Автозакрытие пар (editor.autoClosingBrackets): набранная «(» ставит «()» и
// каретку внутрь, «)» при уже стоящей «)» переступает её, а перед словом пара
// не ставится вовсе. Каждой паре — своё дело: перечитывание файла пересоздаёт
// QTextDocument, и позиции прежнего к новому не относятся.
void TestCodeEditor::autoclosePairs()
{
    CodeDocument document;
    document.setFileContent(QStringLiteral("/tmp/chui-autoclose.cpp"),
                            QStringLiteral("int a = 1;\n"));
    CodeEditorItem editor;
    editor.setDocument(&document);

    // Конец строки: пара ставится, каретка встаёт между скобками.
    editor.setSelection(10, 10);
    QVERIFY(editor.insertTyped(QStringLiteral("(")));
    QCOMPARE(document.contents(), QStringLiteral("int a = 1;()\n"));
    QCOMPARE(editor.caretPosition(), 11);
    // Пара — одна запись undo-стека, а не два символа.
    editor.undo();
    QCOMPARE(document.contents(), QStringLiteral("int a = 1;\n"));

    // Перед словом пары нет: «(|a» стало бы «()|a» — это уже чужая правка.
    editor.setSelection(4, 4);
    QVERIFY(!editor.insertTyped(QStringLiteral("(")));
    QCOMPARE(document.contents(), QStringLiteral("int a = 1;\n"));

    // Буквы и цифры — нативный ввод: пары у них нет.
    QVERIFY(!editor.insertTyped(QStringLiteral("x")));
    QVERIFY(!editor.insertTyped(QStringLiteral("7")));

    // Выключенная настройка — не наше дело вовсе: символ идёт как набран.
    editor.setAutoClosingBrackets(QStringLiteral("off"));
    QCOMPARE(editor.autoClosingBrackets(), QStringLiteral("off"));
    editor.setSelection(10, 10);
    QVERIFY(!editor.insertTyped(QStringLiteral("(")));
    editor.setAutoClosingBrackets(QStringLiteral("languageDefined"));
    QCOMPARE(editor.autoClosingBrackets(), QStringLiteral("languageDefined"));

    // Выделение в пару: набранная «{» оборачивает его целиком.
    CodeDocument wrap;
    wrap.setFileContent(QStringLiteral("/tmp/chui-autoclose-w.cpp"), QStringLiteral("abc\n"));
    CodeEditorItem wrapEditor;
    wrapEditor.setDocument(&wrap);
    wrapEditor.setSelection(0, 3);
    QVERIFY(wrapEditor.insertTyped(QStringLiteral("{")));
    QCOMPARE(wrap.contents(), QStringLiteral("{abc}\n"));

    // «)» при уже стоящей «)» переступает её: текст тот же, каретка за ней.
    CodeDocument call;
    call.setFileContent(QStringLiteral("/tmp/chui-autoclose-c.cpp"), QStringLiteral("f();\n"));
    CodeEditorItem callEditor;
    callEditor.setDocument(&call);
    callEditor.setSelection(2, 2);
    QVERIFY(callEditor.insertTyped(QStringLiteral(")")));
    QCOMPARE(call.contents(), QStringLiteral("f();\n"));
    QCOMPARE(callEditor.caretPosition(), 3);

    // Кавычка закрывается собой, но не после слова: «don't», а не «don''t».
    CodeDocument quotes;
    quotes.setFileContent(QStringLiteral("/tmp/chui-autoclose-q.cpp"), QStringLiteral("x = \n"));
    CodeEditorItem quoteEditor;
    quoteEditor.setDocument(&quotes);
    quoteEditor.setSelection(4, 4);
    QVERIFY(quoteEditor.insertTyped(QStringLiteral("\"")));
    QCOMPARE(quotes.contents(), QStringLiteral("x = \"\"\n"));
    QCOMPARE(quoteEditor.caretPosition(), 5);
    // После слова апостроф пары не получает — иначе «don't» разъехалось бы.
    quoteEditor.setSelection(1, 1);
    QVERIFY(!quoteEditor.insertTyped(QStringLiteral("'")));
}

// Подавление на всех каретках сразу (VS Code): если хоть у одной пары не
// получилось, её не ставит никто — иначе у одной каретки «()», у другой «(»,
// и текст разъезжается при первом же удалении.
// Доводка автозакрытия пар: beforeWhitespace ставит пару только перед пробелом,
// концом строки или закрывающей скобкой; languageDefined смотрит токен: в
// строке и комментарии скобка — текст, и пары там нет. autoClosingDelete
// убирает пару целиком, autoSurround выключает обёртку выделения.
void TestCodeEditor::autocloseModesAndDelete()
{
    // beforeWhitespace: перед буквой пары нет, перед пробелом и в конце строки — есть.
    CodeDocument plain;
    plain.setFileContent(QStringLiteral("/tmp/chui-autoclose-bw.cpp"), QStringLiteral("foo bar\n"));
    CodeEditorItem editor;
    editor.setDocument(&plain);
    editor.setAutoClosingBrackets(QStringLiteral("beforeWhitespace"));
    editor.setSelection(4, 4); // перед «b» слова bar
    QVERIFY(!editor.insertTyped(QStringLiteral("(")));
    editor.setSelection(3, 3); // перед пробелом
    QVERIFY(editor.insertTyped(QStringLiteral("(")));
    QCOMPARE(plain.contents(), QStringLiteral("foo() bar\n"));
    // Пара перед уже стоящей закрывающей скобкой — тоже можно.
    CodeDocument call;
    call.setFileContent(QStringLiteral("/tmp/chui-autoclose-bw2.cpp"), QStringLiteral("f(a)\n"));
    CodeEditorItem callEditor;
    callEditor.setDocument(&call);
    callEditor.setAutoClosingBrackets(QStringLiteral("beforeWhitespace"));
    callEditor.setSelection(2, 2); // перед «a» — нельзя, буква
    QVERIFY(!callEditor.insertTyped(QStringLiteral("(")));
    callEditor.setSelection(3, 3); // перед уже стоящей «)» — пара не нужна: «())»
    QVERIFY(!callEditor.insertTyped(QStringLiteral("(")));
    callEditor.setSelection(4, 4); // конец строки — можно
    QVERIFY(callEditor.insertTyped(QStringLiteral("(")));
    QCOMPARE(call.contents(), QStringLiteral("f(a)()\n"));

    // languageDefined: в строке и в комментарии пара не ставится.
    CodeDocument literal;
    literal.setFileContent(QStringLiteral("/tmp/chui-autoclose-str.cpp"),
                           QStringLiteral("const char *s = \"ab\"; // \nint x = 0;\n"));
    CodeEditorItem litEditor;
    litEditor.setDocument(&literal);
    // Ждём, пока подсветка положит форматы: по ним и решается режим.
    QTRY_VERIFY(literal.highlighter()->lexemeAt(17) == CppHighlighter::Lexeme::String);
    litEditor.setSelection(17, 17); // внутри строки «ab»
    QVERIFY(!litEditor.insertTyped(QStringLiteral("(")));
    // В конце строки-комментария — тоже нет пары.
    const int commentEnd = literal.contents().indexOf(QStringLiteral("// ")) + 3;
    litEditor.setSelection(commentEnd, commentEnd);
    QVERIFY(!litEditor.insertTyped(QStringLiteral("(")));
    // А в коде — есть.
    const int codeAt = literal.contents().indexOf(QStringLiteral("int x")) + 5;
    litEditor.setSelection(codeAt, codeAt);
    QVERIFY(litEditor.insertTyped(QStringLiteral("(")));
    QVERIFY(literal.contents().contains(QStringLiteral("int x() = 0;")));

    // autoClosingDelete: Backspace между набранной парой убирает обе скобки.
    CodeDocument pair;
    pair.setFileContent(QStringLiteral("/tmp/chui-autoclose-del.cpp"), QStringLiteral("x = ()\n"));
    CodeEditorItem pairEditor;
    pairEditor.setDocument(&pair);
    pairEditor.setSelection(5, 5); // между «(» и «)»
    QVERIFY(pairEditor.deletePairBackwardAtCarets());
    QCOMPARE(pair.contents(), QStringLiteral("x = \n"));
    QCOMPARE(pairEditor.caretPosition(), 4);
    // Не в паре — обычное удаление, здесь — отказ.
    pairEditor.setSelection(4, 4);
    QVERIFY(!pairEditor.deletePairBackwardAtCarets());
    // Выключенная настройка — тоже отказ.
    pairEditor.setSelection(5, 5);
    pairEditor.setAutoClosingDelete(false);
    QVERIFY(!pairEditor.deletePairBackwardAtCarets());

    // autoSurround: выключенная обёртка — выделение просто заменяется символом
    // (insertTyped отдаёт клавишу нативному TextEdit).
    CodeDocument wrap;
    wrap.setFileContent(QStringLiteral("/tmp/chui-autoclose-wrap.cpp"), QStringLiteral("abc\n"));
    CodeEditorItem wrapEditor;
    wrapEditor.setDocument(&wrap);
    wrapEditor.setSelection(0, 3);
    QVERIFY(wrapEditor.insertTyped(QStringLiteral("{")));
    QCOMPARE(wrap.contents(), QStringLiteral("{abc}\n"));
    wrap.setFileContent(QStringLiteral("/tmp/chui-autoclose-wrap.cpp"), QStringLiteral("abc\n"));
    wrapEditor.setSelection(0, 3);
    wrapEditor.setAutoSurround(false);
    QVERIFY(!wrapEditor.insertTyped(QStringLiteral("{")));
    QCOMPARE(wrap.contents(), QStringLiteral("abc\n"));
}

// Закреплённая строка: когда карты объявлений нет, цепочка строится по
// отступам — те же вложенные строки, что видны над экраном.
void TestCodeEditor::stickyIndentChain()
{
    CodeDocument document;
    document.setFileContent(QStringLiteral("/tmp/chui-sticky.cpp"),
                            QStringLiteral("int main()\n"
                                           "{\n"
                                           "    if (x) {\n"
                                           "        for (i) {\n"
                                           "            body();\n"
                                           "        }\n"
                                           "    }\n"
                                           "}\n"));
    CodeEditorItem editor;
    editor.setDocument(&document);

    // Строка 5 — внутри двух вложенных блоков: цепочка от внешней к внутренней,
    // без строки-скобки «{» и без пустых.
    const QVariantList chain = editor.indentChainAt(5);
    QCOMPARE(chain.size(), 3);
    QCOMPARE(chain.at(0).toMap().value(QStringLiteral("line")).toInt(), 1);
    QCOMPARE(chain.at(0).toMap().value(QStringLiteral("name")).toString(),
             QStringLiteral("int main()"));
    QCOMPARE(chain.at(1).toMap().value(QStringLiteral("line")).toInt(), 3);
    QCOMPARE(chain.at(1).toMap().value(QStringLiteral("name")).toString(),
             QStringLiteral("if (x) {"));
    QCOMPARE(chain.at(2).toMap().value(QStringLiteral("line")).toInt(), 4);

    // Строка без отступа и первая строка — цепочки нет.
    QVERIFY(editor.indentChainAt(1).isEmpty());
    QVERIFY(editor.indentChainAt(2).isEmpty());
}

void TestCodeEditor::autocloseSuppressedAtAllCarets()
{
    CodeDocument document;
    const QString text = QStringLiteral("int foo;\nint bar;\n");
    document.setFileContent(QStringLiteral("/tmp/chui-autoclose-multi.cpp"), text);
    CodeEditorItem editor;
    editor.setDocument(&document);

    // Первая каретка — конец первой строки (пара возможна), вторая — перед
    // словом «bar» (пары не будет).
    editor.setSelection(8, 8);
    QVERIFY(editor.addCursorAt(text.indexOf(QStringLiteral("bar"))));
    QCOMPARE(editor.extraCursorCount(), 1);
    // Особенного нет: insertTyped говорит false, и символ вставляется обычным
    // путём — в QML это insertTextAtCarets.
    QVERIFY(!editor.insertTyped(QStringLiteral("(")));
    QVERIFY(editor.insertTextAtCarets(QStringLiteral("(")));
    QCOMPARE(document.contents(), QStringLiteral("int foo;(\nint (bar;\n"));

    // Обе каретки могут поставить пару — она ставится в каждой, одной правкой.
    document.setFileContent(QStringLiteral("/tmp/chui-autoclose-multi.cpp"),
                            QStringLiteral("a\nb\n"));
    editor.setDocument(&document);
    editor.setSelection(1, 1);
    QVERIFY(editor.addCursorAt(3));
    QVERIFY(editor.insertTyped(QStringLiteral("(")));
    QCOMPARE(document.contents(), QStringLiteral("a()\nb()\n"));
    QCOMPARE(editor.extraCursorCount(), 1);
}

// То же настоящими нажатиями: клавишу забирает обработчик редактора, а пара и
// каретка возвращаются в TextEdit через caretsChanged.
void TestCodeEditor::autocloseWithRealKeys()
{
    CodeDocument document;
    const QString text = QStringLiteral("int a = 1;\n");
    document.setFileContent(QStringLiteral("/tmp/chui-autoclose-keys.cpp"), text);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "CodeEditorView {\n"
                                        "    width: 400; height: 200\n"
                                        "    function putCaret(pos) { view.cursorPosition = pos }\n"
                                        "    function focusMe() { view.forceActiveFocus() }\n"
                                        "    function caret() { return view.cursorPosition }\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> editor(component.create());
    QVERIFY2(editor, qPrintable(component.errorString()));
    editor->setProperty("document", QVariant::fromValue(static_cast<QObject *>(&document)));

    QQuickWindow window;
    window.resize(500, 300);
    auto *item = qobject_cast<QQuickItem *>(editor.data());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "focusMe"));

    const auto caretOf = [&editor]() {
        QVariant caret;
        QMetaObject::invokeMethod(editor.data(), "caret", Q_RETURN_ARG(QVariant, caret));
        return caret.toInt();
    };
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "putCaret", Q_ARG(QVariant, QVariant(10))));
    QCOMPARE(caretOf(), 10);

    // «(» — пара и каретка между скобками.
    QKeyEvent openEvent(QEvent::KeyPress, Qt::Key_ParenLeft, Qt::NoModifier, QStringLiteral("("));
    QCoreApplication::sendEvent(&window, &openEvent);
    QTRY_COMPARE(document.contents(), QStringLiteral("int a = 1;()\n"));
    QTRY_COMPARE(caretOf(), 11);

    // «)» — переступает уже стоящую: текст тот же, каретка за ней.
    QKeyEvent closeEvent(QEvent::KeyPress, Qt::Key_ParenRight, Qt::NoModifier, QStringLiteral(")"));
    QCoreApplication::sendEvent(&window, &closeEvent);
    QTRY_COMPARE(caretOf(), 12);
    QCOMPARE(document.contents(), QStringLiteral("int a = 1;()\n"));

    // Откат пары одной записью — в autoclosePairs: здесь на стеке уже лежит
    // правка формата от подсветки пары (так же у поиска и вхождений), и первое
    // Ctrl+Z сняло бы её, а не текст.

    // Настройка выключена — «(» остаётся одна, как набрана.
    editor->setProperty("autoClosingBrackets", QStringLiteral("off"));
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "putCaret", Q_ARG(QVariant, QVariant(12))));
    QCoreApplication::sendEvent(&window, &openEvent);
    QTRY_COMPARE(document.contents(), QStringLiteral("int a = 1;()(\n"));
    QTRY_COMPARE(caretOf(), 13);
}

// Ctrl+Shift+F7: вхождения слова под кареткой. Границы идентификатора — слово
// целиком («foo» не цепляет «foobar» и «my_foo»), регистр важен («Foo» —
// другое имя), а число и пунктуация не подсвечиваются вовсе.
void TestCodeEditor::occurrencesOfWordUnderCaret()
{
    CodeDocument document;
    const QString text =
        QStringLiteral("int foo = 42;\nint foo2 = foo + foobar;\nint my_foo = Foo;\n");
    document.setFileContent(QStringLiteral("/tmp/chui-occurrences.cpp"), text);
    CodeEditorItem editor;
    editor.setDocument(&document);
    QTextDocument *doc = document.textDocument();
    QVERIFY(doc);

    const int first = text.indexOf(QStringLiteral("foo"));
    QVERIFY(first > 0);
    // Слово под кареткой — и когда она в начале его, и когда в конце: так же
    // его считает Ctrl+D (см. wordRangeAt).
    QCOMPARE(editor.identifierAt(first), QStringLiteral("foo"));
    QCOMPARE(editor.identifierAt(first + 3), QStringLiteral("foo"));
    // Число и знак — не идентификаторы: подсвечивать в них нечего.
    QCOMPARE(editor.identifierAt(text.indexOf(QStringLiteral("42"))), QString());
    QCOMPARE(editor.identifierAt(text.indexOf(QLatin1Char('='))), QString());

    // Вхождений ровно два: объявление и сложение. «foo2», «foobar» и «my_foo» —
    // другие имена, «Foo» — другой регистр.
    QCOMPARE(editor.highlightOccurrencesAt(first), 2);
    QCOMPARE(editor.occurrenceCount(), 2);

    // Фон лёг именно на них — и только фоном: цвет букв от подсветки синтаксиса
    // и семантических токенов не тронут.
    const auto backgroundAt = [doc](int pos) {
        QTextCursor cursor(doc);
        cursor.setPosition(pos);
        cursor.setPosition(pos + 1, QTextCursor::KeepAnchor);
        return cursor.charFormat().background().style();
    };
    QCOMPARE(backgroundAt(first), Qt::SolidPattern);
    QCOMPARE(backgroundAt(text.indexOf(QStringLiteral("= foo")) + 2), Qt::SolidPattern);
    QCOMPARE(backgroundAt(text.indexOf(QStringLiteral("foobar"))), Qt::NoBrush);
    QCOMPARE(backgroundAt(text.indexOf(QStringLiteral("my_foo"))), Qt::NoBrush);
    QCOMPARE(backgroundAt(text.indexOf(QStringLiteral("Foo"))), Qt::NoBrush);

    // Повторный вызов на не-идентификаторе снимает прежнюю подсветку: старые
    // диапазоны к новому слову уже не относятся.
    QCOMPARE(editor.highlightOccurrencesAt(first), 2);
    QCOMPARE(editor.highlightOccurrencesAt(text.indexOf(QLatin1Char('='))), -1);
    QCOMPARE(editor.occurrenceCount(), 0);
    QCOMPARE(backgroundAt(first), Qt::NoBrush);

    // Подсветка поиска — чужой фон: вхождения под неё не лезут и своим
    // снятием её не гасят (иначе поиск терял бы подсветку от одной клавиши).
    editor.highlightMatches(QStringLiteral("foo"), editor.findMatches(QStringLiteral("foo")), -1);
    QCOMPARE(editor.highlightOccurrencesAt(first), 0);
    editor.clearOccurrenceHighlight();
    QCOMPARE(backgroundAt(first), Qt::SolidPattern);
    editor.clearHighlights();
    QCOMPARE(backgroundAt(first), Qt::NoBrush);

    // Смена документа: подсветка прежнего файла к новому отношения не имеет.
    QCOMPARE(editor.highlightOccurrencesAt(first), 2);
    CodeDocument other;
    other.setFileContent(QStringLiteral("/tmp/chui-occurrences-2.cpp"), QStringLiteral("int a;\n"));
    editor.setDocument(&other);
    QCOMPARE(editor.occurrenceCount(), 0);
}

// Та же подсветка настоящими нажатиями: Ctrl+Shift+F7 включает и выключает,
// Esc снимает, а уход каретки из слова гасит её сам — иначе фон висел бы на
// словах, о которых уже никто не спрашивал.
void TestCodeEditor::ctrlShiftF7TogglesOccurrences()
{
    CodeDocument document;
    const QString text = QStringLiteral("int foo = 1;\nint bar = foo;\n");
    document.setFileContent(QStringLiteral("/tmp/chui-occurrences-qml.cpp"), text);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "CodeEditorView {\n"
                                        "    width: 400; height: 200\n"
                                        "    function putCaret(pos) { view.cursorPosition = pos }\n"
                                        "    function focusMe() { view.forceActiveFocus() }\n"
                                        "    function hits() { return occurrenceHits }\n"
                                        "    function word() { return occurrenceWord }\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> editor(component.create());
    QVERIFY2(editor, qPrintable(component.errorString()));
    editor->setProperty("document", QVariant::fromValue(static_cast<QObject *>(&document)));

    QQuickWindow window;
    window.resize(500, 300);
    auto *item = qobject_cast<QQuickItem *>(editor.data());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "focusMe"));

    const int first = text.indexOf(QStringLiteral("foo"));
    QVERIFY(first > 0);
    QVERIFY(
        QMetaObject::invokeMethod(editor.data(), "putCaret", Q_ARG(QVariant, QVariant(first + 1))));

    // Ctrl+Shift+F7 — оба вхождения слова под кареткой.
    QTest::keyClick(&window, Qt::Key_F7, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE(editor->property("occurrenceHits").toInt(), 2);
    QCOMPARE(editor->property("occurrenceWord").toString(), QStringLiteral("foo"));

    // Второе нажатие снимает (JetBrains), а не добавляет.
    QTest::keyClick(&window, Qt::Key_F7, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE(editor->property("occurrenceHits").toInt(), 0);
    QCOMPARE(editor->property("occurrenceWord").toString(), QString());

    // Esc снимает подсветку тоже.
    QTest::keyClick(&window, Qt::Key_F7, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE(editor->property("occurrenceHits").toInt(), 2);
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_COMPARE(editor->property("occurrenceHits").toInt(), 0);

    // Каретка ушла из слова — подсветка больше не про это место.
    QTest::keyClick(&window, Qt::Key_F7, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE(editor->property("occurrenceHits").toInt(), 2);
    QVERIFY(QMetaObject::invokeMethod(
        editor.data(), "putCaret", Q_ARG(QVariant, QVariant(text.indexOf(QStringLiteral("bar"))))));
    QTest::keyClick(&window, Qt::Key_Right);
    QTRY_COMPARE(editor->property("occurrenceHits").toInt(), 0);

    // Под кареткой не идентификатор (знак равенства): подсвечивать нечего, и
    // клавиша не оставляет после себя чужой подсветки.
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "putCaret",
                                      Q_ARG(QVariant, QVariant(text.indexOf(QLatin1Char('='))))));
    QTest::keyClick(&window, Qt::Key_F7, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE(editor->property("occurrenceHits").toInt(), 0);
    QCOMPARE(editor->property("occurrenceWord").toString(), QString());
}

void TestCodeEditor::tabStopFollowsIndentWidth()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import ChuiIde\nCodeEditorView {}"), QUrl());
    std::unique_ptr<QObject> view(component.create());
    QVERIFY2(view, qUtf8Printable(component.errorString()));
    QQuickItem *item = qobject_cast<QQuickItem *>(view.get());
    QVERIFY(item);

    // Поле редактора ищется по свойству, а не по приватному типу: tabStopDistance
    // и wrapMode вместе есть только у TextEdit.
    QObject *text = nullptr;
    for (QObject *child : item->findChildren<QObject *>()) {
        if (child->property("tabStopDistance").isValid() && child->property("wrapMode").isValid()) {
            text = child;
            break;
        }
    }
    QVERIFY2(text, "в редакторе нет TextEdit");

    // Ширина таба — ровно шаг отступа в пикселях, а не дефолт Qt (80 px):
    // до правки «4» стояло четырьмя копиями, а таб рисовался по-своему.
    const qreal four = text->property("tabStopDistance").toReal();
    QVERIFY2(four > 0, "ширина таба не задана: Qt рисует его по-своему");
    // Допуск в пиксель: TextEdit держит ширину таба целыми пикселями
    // (31 против 31.1875) — дроби в раскладке таба всё равно нет.
    const qreal step = item->property("indentPixels").toReal();
    QVERIFY2(qAbs(four - step) < 1.0,
             qPrintable(QStringLiteral("таб %1 против шага %2").arg(four).arg(step)));
    item->setProperty("indentWidth", 8);
    const qreal eight = text->property("tabStopDistance").toReal();
    // Ширина — в шагах отступа: удвоили шаг — удвоилась и ширина таба.
    QVERIFY2(qAbs(eight - four * 2) < 1.0,
             qPrintable(QStringLiteral("шаг 8: таб %1 вместо %2").arg(eight).arg(four * 2)));
}

// Поиск в файле идёт курсором по документу (QTextDocument::find), а не по копии
// текста: прежний toPlainText() копировал файл целиком на каждый вызов, а вызов
// идёт и на каждый символ набора, и на каждую правку в редакторе. Снаружи
// проверяется то, что видит QML: позиции вхождений, регистр и потолок.
void TestCodeEditor::gotoFieldMovesCursor()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "EditorPane {\n"
                                        "    id: pane\n"
                                        "    property var doc: null\n"
                                        "    controller: QtObject {\n"
                                        "        property var activeDocument: pane.doc\n"
                                        "        property int tabCount: 1\n"
                                        "    }\n"
                                        "}\n"),
                      QUrl());
    QScopedPointer<QObject> pane(component.create());
    QVERIFY2(pane, qUtf8Printable(component.errorString()));

    const QString text = QStringLiteral("int a = 1;\nint b = 2;\nint c = 3;\n");
    CodeDocument document(QStringLiteral("/tmp/chui-goto.cpp"));
    document.setFileContent(QStringLiteral("/tmp/chui-goto.cpp"), text);
    pane->setProperty("doc", QVariant::fromValue(static_cast<QObject *>(&document)));

    QObject *editor = pane->findChild<QObject *>(QStringLiteral("codeEditor"));
    QVERIFY2(editor, "в панели нет редактора");

    // Каретку смотрим у TextEdit: переход — это и есть перестановка каретки.
    // tabStopDistance в условии — чтобы не спутать его с полями ввода панелей:
    // cursorPosition есть и у них.
    QObject *view = nullptr;
    for (QObject *child : pane->findChildren<QObject *>()) {
        if (child->property("cursorPosition").isValid() &&
            child->property("tabStopDistance").isValid()) {
            view = child;
            break;
        }
    }
    QVERIFY2(view, "в редакторе нет TextEdit");
    QTRY_COMPARE(view->property("text").toString(), text);

    auto positionOfLine = [editor](int line) {
        int position = -1;
        const bool ok = QMetaObject::invokeMethod(editor, "positionAtLine",
                                                  Q_RETURN_ARG(int, position), Q_ARG(int, line));
        return ok ? position : -1;
    };

    // Ctrl+G открывает поле (пустым — печатать с нуля привычнее).
    QVERIFY(QMetaObject::invokeMethod(pane.data(), "openGoto"));
    QCOMPARE(editor->property("gotoPanelOpened").toBool(), true);

    // Номер — в начало строки; поле закрывается, чтобы не закрывать его Esc.
    QVERIFY(QMetaObject::invokeMethod(editor, "applyGoto",
                                      Q_ARG(QVariant, QVariant(QStringLiteral("3")))));
    QCOMPARE(editor->property("gotoPanelOpened").toBool(), false);
    QCOMPARE(view->property("cursorPosition").toInt(), positionOfLine(3));
    QCOMPARE(view->property("selectionStart").toInt(), view->property("selectionEnd").toInt());

    // Номер за концом файла зажимается в последнюю строку — ту, где кончается
    // текст (трейлинг-перевод строки даёт пустую последнюю, это и есть конец).
    int lastLine = 0;
    QVERIFY(QMetaObject::invokeMethod(editor, "lineAt", Q_RETURN_ARG(int, lastLine),
                                      Q_ARG(int, text.size())));
    QCOMPARE(lastLine, 4);
    QVERIFY(QMetaObject::invokeMethod(pane.data(), "openGoto"));
    QVERIFY(QMetaObject::invokeMethod(editor, "applyGoto",
                                      Q_ARG(QVariant, QVariant(QStringLiteral("99999")))));
    QCOMPARE(view->property("cursorPosition").toInt(), positionOfLine(lastLine));

    // Мусор и пустое поле — никуда не едем (каретка где была), поле закрыто.
    const int before = view->property("cursorPosition").toInt();
    QVERIFY(QMetaObject::invokeMethod(pane.data(), "openGoto"));
    QVERIFY(QMetaObject::invokeMethod(editor, "applyGoto",
                                      Q_ARG(QVariant, QVariant(QStringLiteral("abc")))));
    QCOMPARE(view->property("cursorPosition").toInt(), before);
    QCOMPARE(editor->property("gotoPanelOpened").toBool(), false);
}

void TestCodeEditor::findMatchesWithoutTextCopy()
{
    const QString text = QStringLiteral("alpha beta alpha\nAlpha gamma alpha_end\n");
    CodeDocument document;
    document.setFileContent(QStringLiteral("/tmp/chui-find.txt"), text);
    CodeEditorItem editor;
    editor.setDocument(&document);

    // Без учёта регистра — четыре вхождения; координаты обязаны совпасть с
    // координатами QString, иначе подсветка и переход лягут мимо.
    const QVariantList hits = editor.findMatches(QStringLiteral("alpha"));
    QCOMPARE(hits.size(), 4);
    int from = 0;
    for (const QVariant &entry : hits) {
        const QVariantMap hit = entry.toMap();
        const int expected = text.indexOf(QStringLiteral("alpha"), from, Qt::CaseInsensitive);
        QVERIFY(expected >= 0);
        QCOMPARE(hit.value(QStringLiteral("start")).toInt(), expected);
        QCOMPARE(hit.value(QStringLiteral("length")).toInt(), 5);
        from = expected + 1;
    }

    // С учётом регистра «Alpha» выпадает.
    QCOMPARE(editor.findMatches(QStringLiteral("alpha"), true).size(), 3);
    // Пустой запрос — пустой список, а не весь файл.
    QVERIFY(editor.findMatches(QString()).isEmpty());
    // Запрос с переводом строки в поле поиска не набрать (оно однострочное),
    // но находится он и так — прежним проходом по копии текста.
    QCOMPARE(editor.findMatches(QStringLiteral("alpha\nAlpha")).size(), 1);

    // Потолок: список для UI, а не отчёт — больше 2000 вхождений не копим.
    document.setFileContent(QStringLiteral("/tmp/chui-find-big.txt"),
                            QString(3000, QLatin1Char('a')));
    QCOMPARE(editor.findMatches(QStringLiteral("a")).size(), 2000);
}

// Подсветка вхождений: фон ложится на вхождения, а когда вхождений не осталось
// — снимается. Проход по всему документу заменён на диапазоны (highlightRanges);
// снаружи важно, что фон не остаётся на несовпавших символах.
void TestCodeEditor::highlightMarksOnlyHits()
{
    CodeDocument document;
    document.setFileContent(QStringLiteral("/tmp/chui-find.txt"),
                            QStringLiteral("alpha beta\nalpha gamma\n"));
    CodeEditorItem editor;
    editor.setDocument(&document);

    const QVariantList hits = editor.findMatches(QStringLiteral("alpha"));
    QCOMPARE(hits.size(), 2);
    editor.highlightMatches(QStringLiteral("alpha"), hits, 0);

    QTextDocument *doc = document.textDocument();
    QVERIFY(doc);
    for (const QVariant &entry : hits) {
        const int start = entry.toMap().value(QStringLiteral("start")).toInt();
        QTextCursor cursor(doc);
        cursor.setPosition(start);
        cursor.setPosition(start + 5, QTextCursor::KeepAnchor);
        QVERIFY2(cursor.charFormat().background().style() != Qt::NoBrush,
                 "фон на вхождении не лёг");
    }

    // Запрос, который ничего не нашёл, обязан снять прежнюю подсветку: иначе фон
    // остаётся на символах, уже не совпадающих с запросом.
    editor.highlightMatches(QStringLiteral("нет-такого"), {}, -1);
    QTextCursor first(doc);
    first.setPosition(0);
    first.setPosition(5, QTextCursor::KeepAnchor);
    QCOMPARE(first.charFormat().background().style(), Qt::NoBrush);
}

// Меню редактора: правый клик в offscreen мыши не делает, поэтому меню
// проверяется по пунктам, а выделение ставится теми же свойствами, что у
// TextEdit после Shift+стрелок. Наружу уходит сигнал, а не правка: что именно
// выделено, собирает EditorPane — путь файла знает только он.
void TestCodeEditor::contextMenuAsksAboutSelection()
{
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral("import QtQuick\n"
                                        "import ChuiIde\n"
                                        "EditorPane {\n"
                                        "    id: pane\n"
                                        "    property var doc: null\n"
                                        "    controller: QtObject {\n"
                                        "        property var activeDocument: pane.doc\n"
                                        "        property int tabCount: 1\n"
                                        "    }\n"
                                        "}\n"),
                      QUrl());
    std::unique_ptr<QObject> pane(component.create());
    QVERIFY2(pane, qUtf8Printable(component.errorString()));

    CodeDocument document(QStringLiteral("/tmp/chui-ask.cpp"));
    document.setFileContent(QStringLiteral("/tmp/chui-ask.cpp"),
                            QStringLiteral("int a = 1;\nint b = 2;\n"));
    pane->setProperty("doc", QVariant::fromValue(static_cast<QObject *>(&document)));

    auto *ask = pane->findChild<QObject *>(QStringLiteral("editorMenuAsk"));
    QVERIFY2(ask, "в меню редактора нет пункта «спросить об этом»");
    QCOMPARE(ask->property("text").toString(), QStringLiteral("Спросить об этом"));
    // Без выделения «об этом» ничего не значит — пункт выключен.
    QCOMPARE(ask->property("enabled").toBool(), false);

    // Выделение «a = 1»: те же свойства, что у TextEdit после Shift+стрелок.
    QObject *text = nullptr;
    for (QObject *child : pane->findChildren<QObject *>()) {
        if (child->property("selectionStart").isValid() &&
            child->property("tabStopDistance").isValid()) {
            text = child;
            break;
        }
    }
    QVERIFY2(text, "в редакторе нет TextEdit");
    // Документ подсаживается в TextEdit после привязки — ждём его текст.
    QTRY_COMPARE(text->property("text").toString(), QStringLiteral("int a = 1;\nint b = 2;\n"));
    // selectionStart/selectionEnd у TextEdit — только чтение: выделение
    // ставится его же функцией select(), как после Shift+стрелок.
    QVERIFY(QMetaObject::invokeMethod(text, "select", Q_ARG(int, 4), Q_ARG(int, 9)));
    QCOMPARE(ask->property("enabled").toBool(), true);

    QSignalSpy asked(pane.get(), SIGNAL(askAboutSelection(QVariant)));
    QVERIFY(asked.isValid());
    // Пункт меню жмётся сигналом triggered — так же, как мышью.
    QVERIFY(QMetaObject::invokeMethod(ask, "triggered"));
    QCOMPARE(asked.count(), 1);
    const QVariantMap selection = asked.first().first().toMap();
    QCOMPARE(selection.value(QStringLiteral("path")).toString(),
             QStringLiteral("/tmp/chui-ask.cpp"));
    // Строки — с единицы, как в статусбаре: lineAt() уже так считает.
    QCOMPARE(selection.value(QStringLiteral("from")).toInt(), 1);
    QCOMPARE(selection.value(QStringLiteral("to")).toInt(), 1);
    QCOMPARE(selection.value(QStringLiteral("empty")).toBool(), false);
    // Текст выделения едет всегда: спрашивают именно про него. Выделение —
    // «a = 1» (с 4-й по 9-ю позицию первого абзаца).
    QCOMPARE(selection.value(QStringLiteral("text")).toString(), QStringLiteral("a = 1"));
}

// Сворачивание по отступу (P2.5): область строки — всё, что глубже её отступа.
// Спрятанная строка остаётся в документе — у неё нулевая высота и погашенные
// символы, поэтому текст, undo и LSP видят файл целиком, а высота текста
// считается по видимому.
void TestCodeEditor::foldingByIndent()
{
    CodeDocument document;
    const QString text = QStringLiteral("int f()\n"
                                        "{\n"
                                        "    if (x) {\n"
                                        "        a();\n"
                                        "        b();\n"
                                        "    }\n"
                                        "    return 0;\n"
                                        "}\n");
    document.setFileContent(QStringLiteral("/tmp/chui-fold.cpp"), text);
    CodeEditorItem editor;
    editor.setDocument(&document);
    const int fullHeight = editor.contentHeight();
    QVERIFY(fullHeight > 0);
    QCOMPARE(editor.foldedLineCount(), 0);

    // «int f()» и «{» на нулевом отступе: под ними тоже нулевой — сворачивать
    // нечего. У «    if (x) {» глубже две строки — это и есть область.
    QVERIFY(!editor.canFoldAtLine(1));
    QVERIFY(editor.canFoldAtLine(3));
    // Шаги отступа — по ним рисуются направляющие: у тела два, у «}» один.
    QCOMPARE(editor.indentStepsAt(4), 2);
    QCOMPARE(editor.indentStepsAt(6), 1);

    QVERIFY(editor.toggleFoldAtLine(3));
    QCOMPARE(editor.foldedLineCount(), 2);
    // Голова области осталась видимой, тело спрятано.
    QVERIFY(!editor.isFoldedAt(editor.positionAtLine(3)));
    QVERIFY(editor.isFoldedAt(editor.positionAtLine(4)));
    QVERIFY(editor.isFoldedAt(editor.positionAtLine(5)));
    QVERIFY(!editor.isFoldedAt(editor.positionAtLine(6)));
    // Сворачивание — это вид, а не правка: текст цел и точка «не сохранено» не
    // появляется.
    QCOMPARE(document.contents(), text);
    QVERIFY(!document.isModified());
    // Видимое стало ниже: высоту считает раскладка документа, и Flickable берёт
    // её отсюда же.
    QVERIFY(editor.contentHeight() < fullHeight);

    // Второе нажатие по той же строке разворачивает.
    QVERIFY(editor.toggleFoldAtLine(3));
    QCOMPARE(editor.foldedLineCount(), 0);
    QCOMPARE(editor.contentHeight(), fullHeight);
    QVERIFY(!document.isModified());

    // Свёрнутое — одна запись undo: Ctrl+Z разворачивает область целиком, а не
    // по строке.
    QVERIFY(editor.toggleFoldAtLine(3));
    QCOMPARE(editor.foldedLineCount(), 2);
    editor.undo();
    QCOMPARE(editor.foldedLineCount(), 0);
    QCOMPARE(editor.contentHeight(), fullHeight);
    // Отмена сворачивания — тоже не правка: текст тот же, и точка «не
    // сохранено» подниматься не должна (Qt судит по стеку undo, а в нём лежит
    // запись формата).
    QVERIFY(!document.isModified());
}

// Каретка в спрятанном разворачивает область: править невидимый текст нельзя
// (переход к строке, поиск, отмена правки водят каретку сами). Плюс «свернуть
// всё» / «развернуть всё».
void TestCodeEditor::foldingUnfoldsAtCaret()
{
    CodeDocument document;
    const QString text = QStringLiteral("int f()\n"
                                        "{\n"
                                        "    a();\n"
                                        "}\n"
                                        "\n"
                                        "int g()\n"
                                        "{\n"
                                        "    b();\n"
                                        "}\n");
    document.setFileContent(QStringLiteral("/tmp/chui-fold-caret.cpp"), text);
    CodeEditorItem editor;
    editor.setDocument(&document);
    const int fullHeight = editor.contentHeight();

    // Голова области — строка «{» на нулевом отступе: под ней тело функции.
    // Таких голов две, и каждая прячет своё тело; вложенный блок отдельной
    // областью не становится — он уже спрятан вместе с внешним.
    QCOMPARE(editor.foldAll(), 2);
    QCOMPARE(editor.foldedLineCount(), 2);
    QVERIFY(editor.contentHeight() < fullHeight);

    const int inside = editor.positionAtLine(3);
    QVERIFY(editor.isFoldedAt(inside));
    QVERIFY(editor.unfoldAt(inside));
    QCOMPARE(editor.foldedLineCount(), 1);
    // Второй раз разворачивать нечего.
    QVERIFY(!editor.unfoldAt(inside));
    // Вторая область осталась свёрнутой, и по её голове видно, что снимать есть
    // что: под строкой «{» второго тела — спрятанная строка.
    QVERIFY(editor.isFoldedAt(editor.positionAtLine(8)));
    QVERIFY(editor.canFoldAtLine(7));

    QCOMPARE(editor.unfoldAll(), 1);
    QCOMPARE(editor.foldedLineCount(), 0);
    QCOMPARE(editor.contentHeight(), fullHeight);
    QVERIFY(!editor.isFoldedAt(inside));
}

// Метки правки агента в редакторе: номера строк и вид метки, которые C++
// отдаёт слою отрисовки в QML. Сам фон рисует слой под текстом (холст
// направляющих): фон QTextBlockFormat QQuickTextEdit не рисует вовсе —
// проверено кадром, формат в блоке есть, а пикселей цвета на снимке нет.
void TestCodeEditor::diffMarksState()
{
    CodeDocument document;
    document.setFileContent(QStringLiteral("/tmp/chui-review.cpp"),
                            QStringLiteral("one\ntwo\nthree\n"));
    CodeEditorItem editor;
    editor.setDocument(&document);
    QSignalSpy marks(&editor, &CodeEditorItem::diffMarksChanged);
    QCOMPARE(editor.diffMarkCount(), 0);
    QVERIFY(editor.diffMarks().isEmpty());

    const QVariantList two{QVariantMap{{QStringLiteral("firstLine"), 2},
                                       {QStringLiteral("lastLine"), 2},
                                       {QStringLiteral("kind"), QStringLiteral("added")}},
                           QVariantMap{{QStringLiteral("firstLine"), 3},
                                       {QStringLiteral("lastLine"), 3},
                                       {QStringLiteral("kind"), QStringLiteral("removed")}}};
    editor.setDiffMarks(two);
    QCOMPARE(editor.diffMarkCount(), 2);
    QCOMPARE(marks.count(), 1);
    const QVariantList list = editor.diffMarks();
    QCOMPARE(int(list.size()), 2);
    const QVariantMap first = list.at(0).toMap();
    QCOMPARE(first.value(QStringLiteral("firstLine")).toInt(), 2);
    QCOMPARE(first.value(QStringLiteral("lastLine")).toInt(), 2);
    QVERIFY(!first.value(QStringLiteral("removed")).toBool());
    const QVariantMap second = list.at(1).toMap();
    QCOMPARE(second.value(QStringLiteral("firstLine")).toInt(), 3);
    QVERIFY(second.value(QStringLiteral("removed")).toBool());

    // Тот же список ещё раз — перерисовывать нечего, сигнала нет.
    editor.setDiffMarks(two);
    QCOMPARE(marks.count(), 1);

    // Строка 0 — не строка; перевёрнутый диапазон зажимается в одну строку.
    editor.setDiffMarks(
        QVariantList{QVariantMap{{QStringLiteral("firstLine"), 0},
                                 {QStringLiteral("lastLine"), 0},
                                 {QStringLiteral("kind"), QStringLiteral("added")}},
                     QVariantMap{{QStringLiteral("firstLine"), 3},
                                 {QStringLiteral("lastLine"), 1},
                                 {QStringLiteral("kind"), QStringLiteral("changed")}}});
    QCOMPARE(editor.diffMarkCount(), 1);
    QCOMPARE(marks.count(), 2);
    QCOMPARE(editor.diffMarks().at(0).toMap().value(QStringLiteral("firstLine")).toInt(), 3);
    QCOMPARE(editor.diffMarks().at(0).toMap().value(QStringLiteral("lastLine")).toInt(), 3);

    editor.clearDiffMarks();
    QCOMPARE(editor.diffMarkCount(), 0);
    QCOMPARE(marks.count(), 3);
    // Второй раз снимать нечего — сигнала нет.
    editor.clearDiffMarks();
    QCOMPARE(marks.count(), 3);

    // Метки прежнего документа к новому не относятся: смена документа их снимает.
    editor.setDiffMarks(two);
    QCOMPARE(marks.count(), 4);
    CodeDocument other;
    other.setFileContent(QStringLiteral("/tmp/chui-review-other.cpp"), QStringLiteral("one\n"));
    editor.setDocument(&other);
    QCOMPARE(editor.diffMarkCount(), 0);
    QCOMPARE(marks.count(), 5);
}

// Ghost-text: серая подсказка у каретки. Проверяется проводка QML: запрос
// уходит контроллеру на движении каретки, ответ клиента (сигнал changed)
// показывается только для текущего места, Tab вставляет его в документ, Esc
// и уход каретки снимают.
void TestCodeEditor::ghostTextAcceptAndCancel()
{
    CodeDocument document;
    const QString text = QStringLiteral("int x = \n");
    document.setFileContent(QStringLiteral("/tmp/chui-ghost.cpp"), text);

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(
        QByteArrayLiteral("import QtQuick\n"
                          "import ChuiIde\n"
                          "CodeEditorView {\n"
                          "    width: 400; height: 200\n"
                          "    ghostEnabled: true\n"
                          "    controller: QtObject {\n"
                          "        property int askedPosition: -1\n"
                          "        property int cancelCount: 0\n"
                          "        property var ghostText: QtObject {\n"
                          "            property string suggestion: \"\"\n"
                          "            property int anchor: -1\n"
                          "            signal changed()\n"
                          "            function publish(text, at) {\n"
                          "                suggestion = text\n"
                          "                anchor = at\n"
                          "                changed()\n"
                          "            }\n"
                          "        }\n"
                          "        function requestGhostText(pos) { askedPosition = pos }\n"
                          "        function cancelGhostText() { cancelCount += 1 }\n"
                          "    }\n"
                          "    function putCaret(pos) { view.cursorPosition = pos }\n"
                          "    function focusMe() { view.forceActiveFocus() }\n"
                          "    function caret() { return view.cursorPosition }\n"
                          "    function suggestion() { return ghostSuggestion }\n"
                          "}\n"),
        QUrl());
    QScopedPointer<QObject> editor(component.create());
    QVERIFY2(editor, qPrintable(component.errorString()));
    editor->setProperty("document", QVariant::fromValue(static_cast<QObject *>(&document)));

    QQuickWindow window;
    window.resize(500, 300);
    auto *item = qobject_cast<QQuickItem *>(editor.data());
    QVERIFY(item);
    item->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "focusMe"));

    QObject *controller = editor->property("controller").value<QObject *>();
    QVERIFY(controller);
    QObject *ghost = controller->property("ghostText").value<QObject *>();
    QVERIFY(ghost);

    const auto caretOf = [&editor]() {
        QVariant caret;
        QMetaObject::invokeMethod(editor.data(), "caret", Q_RETURN_ARG(QVariant, caret));
        return caret.toInt();
    };
    const auto suggestionOf = [&editor]() {
        QVariant value;
        QMetaObject::invokeMethod(editor.data(), "suggestion", Q_RETURN_ARG(QVariant, value));
        return value.toString();
    };
    const auto publish = [ghost](const QString &value, int at) {
        return QMetaObject::invokeMethod(ghost, "publish", Q_ARG(QVariant, QVariant(value)),
                                         Q_ARG(QVariant, QVariant(at)));
    };

    // Каретка встала — редактор просит подсказку именно для этого места.
    const int caret = text.indexOf(QLatin1Char('\n'));
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "putCaret", Q_ARG(QVariant, QVariant(caret))));
    QTRY_COMPARE(controller->property("askedPosition").toInt(), caret);

    // Ответ на текущее место — подсказка видна серым текстом у каретки.
    QVERIFY(publish(QStringLiteral("42;"), caret));
    QCOMPARE(suggestionOf(), QStringLiteral("42;"));
    auto *label = editor->findChild<QObject *>(QStringLiteral("editorGhostText"));
    QVERIFY2(label, "в редакторе нет ghost-text подсказки");
    QCOMPARE(label->property("visible").toBool(), true);

    // Ответ на прежнее место (каретка уже не там) не показывается.
    QVERIFY(publish(QStringLiteral("старое"), caret + 2));
    QCOMPARE(suggestionOf(), QString());
    QCOMPARE(label->property("visible").toBool(), false);

    // Tab принимает подсказку: текст лёг в документ, каретка за ним.
    QVERIFY(publish(QStringLiteral("42;"), caret));
    QCOMPARE(suggestionOf(), QStringLiteral("42;"));
    QTest::keyClick(&window, Qt::Key_Tab);
    QTRY_COMPARE(document.contents(), QStringLiteral("int x = 42;\n"));
    QTRY_COMPARE(caretOf(), caret + 3);
    QCOMPARE(suggestionOf(), QString());

    // Esc снимает подсказку, текст не меняет, а запрос обрывается.
    const int nextCaret = caretOf();
    QVERIFY(publish(QStringLiteral("return 0;"), nextCaret));
    QCOMPARE(suggestionOf(), QStringLiteral("return 0;"));
    const int cancelledBefore = controller->property("cancelCount").toInt();
    QTest::keyClick(&window, Qt::Key_Escape);
    QTRY_COMPARE(suggestionOf(), QString());
    QCOMPARE(document.contents(), QStringLiteral("int x = 42;\n"));
    QVERIFY(controller->property("cancelCount").toInt() > cancelledBefore);

    // Уход каретки тоже снимает подсказку: она про прежнее место.
    QVERIFY(publish(QStringLiteral("return 0;"), nextCaret));
    QCOMPARE(suggestionOf(), QStringLiteral("return 0;"));
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "putCaret",
                                      Q_ARG(QVariant, QVariant(nextCaret - 1))));
    QTRY_COMPARE(suggestionOf(), QString());

    // Настройка выключена — новая подсказка не показывается и не просится.
    editor->setProperty("ghostEnabled", false);
    QVERIFY(QMetaObject::invokeMethod(editor.data(), "putCaret", Q_ARG(QVariant, QVariant(0))));
    QTRY_COMPARE(caretOf(), 0);
    QVERIFY(publish(QStringLiteral("42;"), 0));
    QTest::qWait(50);
    QCOMPARE(suggestionOf(), QString());
    QVERIFY(controller->property("askedPosition").toInt() != 0);
}

// Выделение с середины строки до середины строки — это целые строки: сервер
// выравнивает строки, а не столбцы, и «половина строки» у разных серверов
// значит разное. Конец диапазона — колонка «до конца строки»: LSP такого
// значения не знает, а kLineEndCharacter его заменяет.
void TestFormatRange::wholeLinesFromSelection()
{
    QTextDocument document;
    const QString text = QStringLiteral("int a=1;\nint b = 2;\nint c = 3;\n");
    document.setPlainText(text);

    // С середины второй строки до середины третьей.
    const int from = text.indexOf(QStringLiteral("b ="));
    const int to = text.indexOf(QStringLiteral("3;"));
    QVERIFY(from > 0 && to > from);
    const FormatRange::Range range = FormatRange::fromSelection(&document, from, to);
    QCOMPARE(range.valid, true);
    QCOMPARE(range.startLine, 1);
    QCOMPARE(range.startCharacter, 0);
    QCOMPARE(range.endLine, 2);
    QCOMPARE(range.endCharacter, FormatRange::kLineEndCharacter);
    // Человеку — те же строки с единицы: в статусбаре пишут «строки 2–3».
    QCOMPARE(range.firstLine, 2);
    QCOMPARE(range.lastLine, 3);

    // Выделение мышью снизу вверх приходит перевёрнутым — диапазон тот же.
    const FormatRange::Range backward = FormatRange::fromSelection(&document, to, from);
    QCOMPARE(backward.startLine, range.startLine);
    QCOMPARE(backward.endLine, range.endLine);

    // Выделение внутри одной строки — одна строка целиком, а не её кусок.
    const FormatRange::Range oneLine = FormatRange::fromSelection(&document, from, from + 3);
    QCOMPARE(oneLine.valid, true);
    QCOMPARE(oneLine.startLine, 1);
    QCOMPARE(oneLine.endLine, 1);
    QCOMPARE(oneLine.firstLine, 2);
    QCOMPARE(oneLine.lastLine, 2);
}

// Shift+Home и Shift+↓, доведший выделение до начала следующей строки: строка
// под курсором не выделена, и выравнивать её — значит выровнять лишнее.
void TestFormatRange::endAtLineStartKeepsPreviousLine()
{
    QTextDocument document;
    const QString text = QStringLiteral("int a=1;\nint b = 2;\nint c = 3;\n");
    document.setPlainText(text);

    const int from = text.indexOf(QStringLiteral("b ="));
    const int lineStart = document.findBlockByNumber(2).position();
    QVERIFY(from > 0 && lineStart > from);
    const FormatRange::Range range = FormatRange::fromSelection(&document, from, lineStart);
    QCOMPARE(range.valid, true);
    QCOMPARE(range.startLine, 1);
    QCOMPARE(range.endLine, 1);
    QCOMPARE(range.endCharacter, FormatRange::kLineEndCharacter);
    QCOMPARE(range.firstLine, 2);
    QCOMPARE(range.lastLine, 2);
}

void TestFormatRange::emptyAndBrokenSelectionsAskNothing()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int a=1;\nint b = 2;\n"));

    // Нет документа — нет и запроса.
    QCOMPARE(FormatRange::fromSelection(nullptr, 0, 5).valid, false);
    // Каретка без выделения: это команда без выделения, решает вызывающий.
    QCOMPARE(FormatRange::fromSelection(&document, 3, 3).valid, false);
    QCOMPARE(FormatRange::fromSelection(&document, 0, 0).valid, false);

    // Смещения за пределами документа зажимаются: последний абзац пустой, и
    // «до конца файла» не должно давать строку за последней.
    const FormatRange::Range tail = FormatRange::fromSelection(&document, 2, 10000);
    QCOMPARE(tail.valid, true);
    QCOMPARE(tail.firstLine, 1);
    QCOMPARE(tail.lastLine, 2);
    // Отрицательное смещение — тоже не повод падать.
    const FormatRange::Range head = FormatRange::fromSelection(&document, -10, 3);
    QCOMPARE(head.valid, true);
    QCOMPARE(head.firstLine, 1);
}

// Правка в координатах LSP: строка и колонка с нуля, текст — что вставить.
// В QVariantMap, а не в QVariant: так в QVariantList кладётся без приведения.
static QVariant lspEdit(int line, int character, int endLine, int endCharacter, const QString &text)
{
    return QVariantMap{{QStringLiteral("line"), line},
                       {QStringLiteral("character"), character},
                       {QStringLiteral("endLine"), endLine},
                       {QStringLiteral("endCharacter"), endCharacter},
                       {QStringLiteral("newText"), text}};
}

// Правки сервера применяются с конца: иначе первая же замена сдвинула бы все
// следующие. Заодно проверяется, что выравнивание — один шаг отмены: Ctrl+Z
// возвращает текст целиком, а не по строке.
void TestDocumentEdits::editsAppliedFromEnd()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("One\nTwo\nThree\n"));

    const QVariantList edits{lspEdit(0, 0, 0, 0, QStringLiteral("    ")),
                             lspEdit(1, 0, 1, 0, QStringLiteral("-- formatted\n"))};
    QString error;
    QVERIFY2(applyLspEditsToBuffer(&document, edits, &error), qPrintable(error));
    // То же, что даёт заглушка сервера у applyServerEdits: отступ + строка.
    QCOMPARE(document.toPlainText(), QStringLiteral("    One\n-- formatted\nTwo\nThree\n"));

    document.undo();
    QCOMPARE(document.toPlainText(), QStringLiteral("One\nTwo\nThree\n"));
}

// Сервер вправе сказать «до конца строки» колонкой побольше длины строки:\n// это значит конец строки, а не отказ от правки.
void TestDocumentEdits::columnPastLineEndMeansLineEnd()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int a=1;\nint b = 2;\n"));

    const QVariantList edits{lspEdit(0, 7, 0, 1000, QString())};
    QVERIFY(applyLspEditsToBuffer(&document, edits));
    QCOMPARE(document.toPlainText(), QStringLiteral("int a=1\nint b = 2;\n"));
}

// Перекрытие диапазонов и правка за концом текста — не повод применить
// половину: файл после такого был бы испорчен, а человек не понял бы почему.
void TestDocumentEdits::overlappingEditsChangeNothing()
{
    const QString text = QStringLiteral("int a=1;\nint b = 2;\n");
    QTextDocument document;
    document.setPlainText(text);

    QString error;
    const QVariantList overlapping{lspEdit(0, 0, 0, 5, QStringLiteral("xx")),
                                   lspEdit(0, 3, 0, 7, QStringLiteral("yy"))};
    QVERIFY(!applyLspEditsToBuffer(&document, overlapping, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(document.toPlainText(), text);

    // Строка за последней — координаты посчитаны по другому тексту.
    error.clear();
    QVERIFY(!applyLspEditsToBuffer(&document,
                                   QVariantList{lspEdit(9, 0, 9, 0, QStringLiteral("x"))}, &error));
    QCOMPARE(document.toPlainText(), text);

    // Пустой ответ сервера — не ошибка: менять нечего.
    QVERIFY(applyLspEditsToBuffer(&document, QVariantList()));
    QCOMPARE(document.toPlainText(), text);
    // И без документа — честное «нет», а не падение.
    QVERIFY(
        !applyLspEditsToBuffer(nullptr, QVariantList{lspEdit(0, 0, 0, 0, QStringLiteral("x"))}));
}

// Две чистые вставки в одну точку раньше сортировались std::sort без второго
// ключа: порядок получался случайным, и текст после правки зависел от раскладки
// сортировки. Сервер прислал «ab» и «cd» — в документе должно быть «abcd».
void TestDocumentEdits::insertsAtSamePositionKeepOrder()
{
    QTextDocument document;
    document.setPlainText(QStringLiteral("int a = 1;\n"));

    const QVariantList edits{lspEdit(0, 4, 0, 4, QStringLiteral("ab")),
                             lspEdit(0, 4, 0, 4, QStringLiteral("cd"))};
    QVERIFY(applyLspEditsToBuffer(&document, edits));
    // Позиция 4 — перед «a»: вставки встали подряд, в порядке ответа сервера.
    QCOMPARE(document.toPlainText(), QStringLiteral("int abcda = 1;\n"));

    // Обратный порядок в ответе — обратный порядок в тексте.
    document.setPlainText(QStringLiteral("int a = 1;\n"));
    const QVariantList reversed{lspEdit(0, 4, 0, 4, QStringLiteral("cd")),
                                lspEdit(0, 4, 0, 4, QStringLiteral("ab"))};
    QVERIFY(applyLspEditsToBuffer(&document, reversed));
    QCOMPARE(document.toPlainText(), QStringLiteral("int cdaba = 1;\n"));
}

// Поле «Заменить на…» открывается с прошлой заменой и листает историю, как
// поле запроса. Проверяется настоящий компонент панели: списки истории
// ставит заглушка контроллера, а результат читается из самого TextField —
// оба списка (запрос и замена) лежат в одном find.json, и разъехаться они
// могут только здесь.
class TestFindReplaceField : public QObject
{
    Q_OBJECT

private slots:
    void opensWithLastReplacement();
    void replacementHistoryBrowsesWithArrows();
    void typingResetsBrowse();
    void replacingRemembersTheReplacement();
};

namespace {

// Обвязка на все случаи: настоящий CodeEditorView, документ в памяти и
// заглушка контроллера, которая записывает вызовы истории. Текст документа
// содержит «needle» — заглушка отдаёт его же первым в истории, и открытие
// панели сразу даёт вхождения.
const char *const kFindReplaceHarness = R"QML(
import QtQuick
import ChuiIde
CodeEditorView {
    id: editorRoot
    width: 520
    height: 320
    property var calls: []
    controller: QtObject {
        function findHistory() { return ["needle", "older"] }
        function findReplaceHistory() { return ["gamma", "beta"] }
        function rememberFind(needle) { editorRoot.calls.push("find:" + needle) }
        function rememberReplace(replacement) { editorRoot.calls.push("replace:" + replacement) }
    }
    function openPanel() { openFind() }
    // Поле замены объявлено в CodeEditorView.qml, а его id видны только в том
    // файле: сюда оно находится по objectName обходом дерева.
    function byName(item, name) {
        if (!item || !item.children)
            return null
        for (let i = 0; i < item.children.length; ++i) {
            const child = item.children[i]
            if (child.objectName === name)
                return child
            const found = byName(child, name)
            if (found)
                return found
        }
        return null
    }
    function replaceFieldItem() { return byName(editorRoot, "editorReplaceField") }
    function replaceText() {
        const field = replaceFieldItem()
        return field ? field.text : "<нет поля>"
    }
    function putReplaceText(value) {
        const field = replaceFieldItem()
        if (field)
            field.text = value
    }
    function focusReplace() {
        const field = replaceFieldItem()
        if (field)
            field.forceActiveFocus()
    }
    function replaceAllNow() {
        const field = replaceFieldItem()
        replaceAll(field ? field.text : "")
    }
    function recorded() { return calls }
}
)QML";

// Заглушка из обвязки выше: контроллер с двумя списками истории.
struct FindReplaceHarness
{
    explicit FindReplaceHarness(const QString &text)
    {
        document.setFileContent(QStringLiteral("/tmp/chui-find-replace.cpp"), text);
        // QByteArrayLiteral здесь нельзя: приёмник — указатель, и sizeof дал бы
        // длину указателя, а не строки (осталась бы каждая восьмая буква).
        component.setData(QByteArray(kFindReplaceHarness), QUrl());
        editor.reset(component.create());
        if (!editor)
            return;
        editor->setProperty("document", QVariant::fromValue(static_cast<QObject *>(&document)));
        item = qobject_cast<QQuickItem *>(editor.data());
        if (item)
            item->setParentItem(window.contentItem());
        window.resize(600, 400);
        window.show();
    }

    // Текст в поле замены или пометка, что поля нет: панель создаёт его сама.
    QString replaceText()
    {
        QVariant text;
        if (!editor ||
            !QMetaObject::invokeMethod(editor.data(), "replaceText", Q_RETURN_ARG(QVariant, text)))
            return QStringLiteral("<нет вызова>");
        return text.toString();
    }

    QVariantList recorded() { return editor ? editor->property("calls").toList() : QVariantList{}; }

    CodeDocument document;
    QQmlEngine engine;
    QQmlComponent component{&engine};
    QScopedPointer<QObject> editor;
    QQuickWindow window;
    QQuickItem *item = nullptr;
};

} // namespace

void TestFindReplaceField::opensWithLastReplacement()
{
    FindReplaceHarness h(QStringLiteral("int needle = 1;\nint needle = 2;\n"));
    QVERIFY2(h.editor && h.item, qPrintable(h.component.errorString()));

    QVERIFY(QMetaObject::invokeMethod(h.editor.data(), "openPanel"));
    // Поле создаётся в том же тике, что и панель, поэтому текст ставится
    // через Qt.callLater — ждём не «сразу», а события.
    QTRY_COMPARE(h.replaceText(), QStringLiteral("gamma"));
    // Запрос подставлен из своего списка — второй не тронут.
    QCOMPARE(h.editor->property("findNeedle").toString(), QStringLiteral("needle"));
}

void TestFindReplaceField::replacementHistoryBrowsesWithArrows()
{
    FindReplaceHarness h(QStringLiteral("int needle = 1;\n"));
    QVERIFY2(h.editor && h.item, qPrintable(h.component.errorString()));
    QVERIFY(QMetaObject::invokeMethod(h.editor.data(), "openPanel"));
    QTRY_COMPARE(h.replaceText(), QStringLiteral("gamma"));
    QVERIFY(QMetaObject::invokeMethod(h.editor.data(), "focusReplace"));

    // Up идёт от свежего к давнему: первое нажатие — та же «gamma» (место 0),
    // второе — «beta». Down возвращает обратно.
    QTest::keyClick(&h.window, Qt::Key_Up);
    QTRY_COMPARE(h.replaceText(), QStringLiteral("gamma"));
    QTest::keyClick(&h.window, Qt::Key_Up);
    QTRY_COMPARE(h.replaceText(), QStringLiteral("beta"));
    QTest::keyClick(&h.window, Qt::Key_Down);
    QTRY_COMPARE(h.replaceText(), QStringLiteral("gamma"));
}

void TestFindReplaceField::typingResetsBrowse()
{
    FindReplaceHarness h(QStringLiteral("int needle = 1;\n"));
    QVERIFY2(h.editor && h.item, qPrintable(h.component.errorString()));
    QVERIFY(QMetaObject::invokeMethod(h.editor.data(), "openPanel"));
    QTRY_COMPARE(h.replaceText(), QStringLiteral("gamma"));
    QVERIFY(QMetaObject::invokeMethod(h.editor.data(), "focusReplace"));

    // Ушли на «beta» — потом набрали своё: листание начинается сначала, и Up
    // снова даёт самую свежую строку, а не соседнюю с прошлой.
    QTest::keyClick(&h.window, Qt::Key_Up);
    QTest::keyClick(&h.window, Qt::Key_Up);
    QTRY_COMPARE(h.replaceText(), QStringLiteral("beta"));
    QVERIFY(QMetaObject::invokeMethod(h.editor.data(), "putReplaceText",
                                      Q_ARG(QVariant, QVariant(QStringLiteral("delta")))));
    QTRY_COMPARE(h.replaceText(), QStringLiteral("delta"));
    QTest::keyClick(&h.window, Qt::Key_Up);
    QTRY_COMPARE(h.replaceText(), QStringLiteral("gamma"));
}

void TestFindReplaceField::replacingRemembersTheReplacement()
{
    FindReplaceHarness h(QStringLiteral("int needle = 1;\nint needle = 2;\n"));
    QVERIFY2(h.editor && h.item, qPrintable(h.component.errorString()));
    QVERIFY(QMetaObject::invokeMethod(h.editor.data(), "openPanel"));
    QTRY_COMPARE(h.replaceText(), QStringLiteral("gamma"));

    QVERIFY(QMetaObject::invokeMethod(h.editor.data(), "putReplaceText",
                                      Q_ARG(QVariant, QVariant(QStringLiteral("spoke")))));
    QVERIFY(QMetaObject::invokeMethod(h.editor.data(), "replaceAllNow"));
    // Замена запомнилась контроллером — а не только попала в текст.
    QTRY_VERIFY(h.recorded().contains(QStringLiteral("replace:spoke")));
    QVERIFY(h.document.contents().contains(QStringLiteral("spoke")));
    // Замена — не поиск: список запросов при этом не вырос.
    for (const QVariant &call : h.recorded()) {
        if (call.toString().startsWith(QStringLiteral("find:")))
            QCOMPARE(call.toString(), QStringLiteral("find:needle"));
    }
}

// Запуск проверок этого файла: по функции на класс, чтобы порядок
// прогонов в main остался прежним. Класс объявлен в этом файле, поэтому moc
// видит его целиком, а имя функции видно main через TestRegistry.h.

namespace test_support {

int runTestFindReplaceHistory(int argc, char **argv)
{
    TestFindReplaceField test;
    return QTest::qExec(&test, argc, argv);
}

int runTestCodeEditor(int argc, char **argv)
{
    TestCodeEditor test;
    return QTest::qExec(&test, argc, argv);
}

int runTestFormatRange(int argc, char **argv)
{
    TestFormatRange test;
    return QTest::qExec(&test, argc, argv);
}

int runTestDocumentEdits(int argc, char **argv)
{
    TestDocumentEdits test;
    return QTest::qExec(&test, argc, argv);
}

int runTestEditorSettings(int argc, char **argv)
{
    TestEditorSettings test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace test_support

#include "EditorTests.moc"
