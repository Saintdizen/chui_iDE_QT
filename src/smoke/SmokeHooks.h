#pragma once

// Смоук-хуки: всё, что живёт под CHUI_SMOKE, — изоляция путей состояния,
// сценарии CHUI_DEBUG_* и драйвер окна --driver. Заголовок подключается только
// из main.cpp под CHUI_SMOKE, а SmokeHooks.cpp входит только в таргет
// chui_smoke: в продукте chui_ide этих функций нет вовсе (см. CMakeLists.txt).

#include <QString>
#include <QVariantMap>

class ApplicationController;
class QApplication;
class QEventLoop;
class QQmlApplicationEngine;
class StartScreen;

namespace chui::smoke {

// До engine.load: смоук не должен трогать боевые историю, ai.ini, снимок
// сессии и состояние дерева. Плюс заготовка снимка для CHUI_DEBUG_UI=session.
void isolateState(const QString &driverPath, const QString &projectPath);

// После создания окна, перед app.exec(): CHUI_DEBUG_CLOSE_PROJECT, снимки,
// отладочные меню и сценарии CHUI_DEBUG_UI.
void installHooks(QApplication &app, QQmlApplicationEngine &engine,
                  ApplicationController &controller);

// --driver <путь>: локальный сокет драйвера окна (app/WindowDriver).
void runDriver(const QString &driverPath, QApplication &app, QQmlApplicationEngine &engine);

// Стартовое окно (runStartWindow): CHUI_DEBUG_START_MODE=clone|new — снимок
// формы, а не списка действий. Зовётся до setInitialProperties.
void startWindowMode(QVariantMap &initial);

// Стартовое окно: CHUI_DEBUG_START_SHOT/PICK/CLONE — снимок и выбор проекта
// без мыши. Зовётся после engine.load, до собственного цикла событий.
void installStartWindowHooks(QQmlApplicationEngine &engine, StartScreen &startScreen,
                             QEventLoop &loop);

} // namespace chui::smoke
