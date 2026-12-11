#pragma once

#include <QString>

// EditorSettings — как выглядит редактор кода (размер шрифта, перенос строк и
// ширина шага отступа) и что делается с текстом при записи файла (хвостовые
// пробелы, перевод строки в конце) вместе с периодом автосохранения. Лежит
// в отдельном ini рядом с ai.ini, lsp.ini и
// python.ini (QStandardPaths::AppConfigLocation/editor.ini); CHUI_EDITOR_INI
// подменяет путь — тесты и портативный запуск не трогают боевой файл.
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
    // Автозакрытие скобок и кавычек: набранная «(» ставит пару, каретка встаёт
    // между скобками. По умолчанию включено — как в VS Code; false возвращает
    // прежнее поведение (вводится ровно набранный символ).
    bool autoClosingBrackets = true;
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
    // Автосохранение изменённых вкладок: 0 — выключено, иначе период в секундах.
    int autosaveSeconds = 0;

    // Границы допустимого — одни на загрузку, сохранение и зум в редакторе:
    // иначе из ini можно было бы получить шрифт в 1 px или отступ в 40.
    static constexpr int kMinFontSize = 9;
    static constexpr int kMaxFontSize = 32;
    static constexpr int kMinIndent = 1;
    static constexpr int kMaxIndent = 8;
    static constexpr int kMaxAutosaveSeconds = 600;

    static QString filePath();
    static EditorSettings load();
    bool save(QString *error = nullptr) const;
};
