#pragma once

#include <QString>

// EditorSettings — как выглядит редактор кода (размер шрифта, перенос строк и
// ширина шага отступа) и что делается с текстом при записи файла (хвостовые
// пробелы, перевод строки в конце) вместе с периодом автосохранения. Лежит
// в отдельном ini рядом с ai.ini, lsp.ini и
// python.ini (QStandardPaths::AppConfigLocation/editor.ini); CHUI_EDITOR_INI
// подменяет путь — тесты и портативный запуск не трогают боевой файл.
//
// Здесь же — единственная настройка проводника (группа «explorer») и шаг
// колеса мыши для всего окна (группа «window»): отдельный девятый файл ради
// пары ключей развёл бы правило «где лежит настройка», а окно настроек у них
// уже есть — страница редактора.
//
// Почему отдельный файл, а не Theme.qml: Theme — константы оформления всего
// окна (чат, панели, статусбар), и менять их из настроек редактора значило бы
// менять пол-окна. Здесь только то, что принадлежит редактору.
//
// Значения по умолчанию — те, что были зашиты в QML до появления раздела:
// 13 px (Theme.fontSize), без переноса, шаг 4 (TabWidth в .clang-format).
struct EditorSettings
{
    // Размер шрифта редактора в пикселях: 9…32, шаг 1 (кнопки A−/A+ в окне).
    int fontSize = 13;
    // Перенос длинных строк: false — горизонтальная прокрутка (как было).
    bool wrapLines = false;
    // Ширина шага отступа в пробелах: 1…8, она же ширина таба при рисовании.
    int indentWidth = 4;
    // Автозакрытие скобок и кавычек (editor.autoClosingBrackets): набранная «(»
    // ставит пару, каретка встаёт между скобками.
    // Off — пары нет никогда; BeforeWhitespace — только когда за кареткой
    // пробел, конец строки или закрывающая скобка; LanguageDefined — по
    // токенам: в строке и комментарии пары нет (там скобка — текст).
    // Раньше здесь был bool (true/false) — старое значение читается.
    enum class AutocloseMode { Off, BeforeWhitespace, LanguageDefined };
    AutocloseMode autoClosingBrackets = AutocloseMode::LanguageDefined;
    // Backspace между набранной парой удаляет обе скобки, а не одну
    // (editor.autoClosingDelete).
    bool autoClosingDelete = true;
    // Выделение оборачивается в пару при набранной скобке/кавычке
    // (editor.autoSurround). false — выделение заменяется набранным символом.
    bool autoSurround = true;
    static QString autocloseModeName(AutocloseMode mode);
    static AutocloseMode autocloseModeFromName(const QString &name);
    // Обрезка пробелов и табов в конце строк перед записью файла: false —
    // Ctrl+S пишет текст ровно таким, каким он в буфере (как было до настройки).
    bool trimTrailingWhitespace = false;
    // Перевод строки в конце файла перед записью: без него последняя строка
    // уезжает в диффах и в git, а курсор не встаёт «на новую строку».
    bool insertFinalNewline = false;
    // Выравнивание файла перед записью (VS Code, JetBrains): Ctrl+S сначала
    // просит текстDocument/formatting у языкового сервера, правки ложатся в
    // буфер, и только потом файл пишется. false — Ctrl+S пишет текст как есть,
    // как было до настройки. Python выравнивает ruff, а не сервер, — его это
    // не касается.
    bool formatOnSave = false;
    // Когда писать изменённые вкладки (files.autoSave в VS Code): Off —
    // никогда, AfterDelay — раз в autosaveSeconds, OnFocusChange — когда фокус
    // ушёл с редактора, OnWindowChange — когда окно потеряло фокус.
    // Последние два дешевле таймера: не пишут на диск, пока человек печатает,
    // и срабатывают ровно тогда, когда он ушёл.
    enum class AutosaveMode { Off, AfterDelay, OnFocusChange, OnWindowChange };
    AutosaveMode autosaveMode = AutosaveMode::Off;
    // Период автосохранения в секундах: 0 — выключено. Действует в режиме
    // AfterDelay; у остальных режимов не значит ничего (но в файл пишется — в
    // старом ini без autosaveMode именно он и задавал таймер).
    int autosaveSeconds = 0;

    // Имя режима для ini и QML: "off", "afterDelay", "onFocusChange",
    // "onWindowChange". Чужое имя — Off, а не падение.
    static QString autosaveModeName(AutosaveMode mode);
    static AutosaveMode autosaveModeFromName(const QString &name);
    // Пора ли писать вкладки по этому событию: "afterDelay" (таймер),
    // "focusChange" (фокус ушёл с редактора), "windowChange" (уход из окна).
    // Одно место, где живёт политика: таймер, потеря фокуса и уход из окна
    // спрашивают его, а не сравнивают строки по месту.
    bool autosaveOn(const QString &event) const;
    // Ghost-text: предсказание продолжения строки моделью (отдельный поток
    // сети, см. GhostTextClient). По умолчанию выключено: текст файла уходит
    // провайдеру, и включают её осознанно, как и в чужих IDE.
    bool ghostText = false;
    // Открывать ли файл, брошенный в дерево из системного менеджера
    // (explorer.autoOpenDroppedFile в VS Code, группа «explorer» в ini): по
    // умолчанию да — скопированное сразу видно в редакторе; false — файл
    // только ложится в дерево, открытого не появляется.
    bool autoOpenDroppedFile = true;

    // Шаг колеса мыши для всего окна (window.scrollWheelLines в ini): сколько
    // «строк» проезжает содержимое за один щелчок. 3 — как у Qt
    // (styleHints().wheelScrollLines), больше — быстрее. Читает Theme
    // (scrollWheelLines), считает смещение AppWheel — единственное место.
    int scrollWheelLines = 3;

    // Границы допустимого — одни на загрузку, сохранение и зум в редакторе:
    // иначе из ini можно было бы получить шрифт в 1 px или отступ в 40.
    static constexpr int kMinFontSize = 9;
    static constexpr int kMaxFontSize = 32;
    static constexpr int kMinIndent = 1;
    static constexpr int kMaxIndent = 8;
    static constexpr int kMaxAutosaveSeconds = 600;
    // Колесо: 1 строка на щелчок — еле-еле, 20 — страница за два щелчка;
    // больше — уже не прокрутка, а телепорт.
    static constexpr int kMinScrollWheelLines = 1;
    static constexpr int kMaxScrollWheelLines = 20;

    static QString filePath();
    static EditorSettings load();
    bool save(QString *error = nullptr) const;
};
