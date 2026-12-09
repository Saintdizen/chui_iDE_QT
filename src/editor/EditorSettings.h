#pragma once

#include <QString>

// EditorSettings — как выглядит редактор кода: размер шрифта, перенос строк
// и ширина шага отступа. Лежит в отдельном ini рядом с ai.ini, lsp.ini и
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

    // Границы допустимого — одни на загрузку, сохранение и зум в редакторе:
    // иначе из ini можно было бы получить шрифт в 1 px или отступ в 40.
    static constexpr int kMinFontSize = 9;
    static constexpr int kMaxFontSize = 32;
    static constexpr int kMinIndent = 1;
    static constexpr int kMaxIndent = 8;

    static QString filePath();
    static EditorSettings load();
    bool save(QString *error = nullptr) const;
};
