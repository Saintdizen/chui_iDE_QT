#pragma once

#include <QString>

// LayoutState — какие панели окна видимы: «Проводник», «Редактор» и «Чат»
// переключаются флажками в шапке, и выбор переживает перезапуск.
//
// Отдельный файл (layout.ini), а не session.json и не editor.ini:
//   * раскладка — привычка окна, а не содержимое сессии: сессии может не быть
//     (первый запуск, сбой диска), а панели всё равно должны встать как были;
//   * editor.ini пишет окно настроек, и его ключи — про текст, а не про окно.
class LayoutState
{
public:
    struct Panels {
        bool explorer = true;
        bool editor = true;
        bool chat = true;
    };

    // CHUI_LAYOUT_INI — отдельный файл: тесты и портативный запуск не должны
    // трогать настройки разработчика.
    static QString filePath();
    // Чего нет в файле — то включено: пустой и битый файл читаются как «все
    // панели на месте», а не как «всё скрыто» (иначе окно открылось бы пустым).
    static Panels load();
    static bool save(const Panels &panels, QString *error = nullptr);
};
