# chui_iDE_QT

IDE для кода на **Qt 6 + QML** с ядром на C++.

## Архитектура

| Слой | Технология | Где |
|---|---|---|
| Модель документа | C++ | `src/document/CodeDocument.*` |
| Редактор кода (виртуализированный) | C++ `QPlainTextEdit` в `QQuickPaintedItem` | `src/editor/CodeEditorItem.*` |
| Подсветка синтаксиса | C++ `QSyntaxHighlighter` | `src/editor/CppHighlighter.*` |
| Дерево файлов | C++ `QFileSystemModel`-обёртка | `src/project/FileTreeModel.*` |
| Оркестрация (вкладки, открытие, сохранение) | C++ | `src/app/ApplicationController.*` |
| UI | QML | `qml/*.qml` |

## Сборка

Требования: Qt 6.5+, CMake 3.21+, C++20, Ninja.

```bash
sudo apt install qt6-base-dev qt6-declarative-dev qt6-quickcontrols2-dev cmake ninja-build
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
./build/chui_ide
```

## Возможности (текущий инкремент)

- Современный тёмный UI на QML (тема в `Theme.qml`, смена здесь — смена всего вида).
- Панель проекта (дерево файлов от корня), вкладки документов.
- Редактор кода с подсветкой C++/C, undo/redo, нумерацией строк, mark-изменённых файлов.
- Открытие файла (меню → Открыть…), сохранение, «Сохранить как…».

## Дальше по плану

tree-sitter подсветка, LSP-клиент, поиск по проекту, терминал (PTY), плагины на Python.
