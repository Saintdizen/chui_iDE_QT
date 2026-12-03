cmake_minimum_required(VERSION 3.21)

project(chui_ide
    VERSION 0.1.0
    DESCRIPTION "chui_iDE — Qt/QML code editor"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS
    Core Gui Widgets Qml Quick QuickControls2 Concurrent Network
)

# Только для отладочной проверки кликов (CHUI_DEBUG_CLICK).
find_package(Qt6 6.5 QUIET COMPONENTS Test)

qt_standard_project_setup()

qt_add_executable(chui_ide
    src/main.cpp
    src/app/ApplicationController.h
    src/app/ApplicationController.cpp
    src/app/ClipboardHelper.h
    src/app/ClipboardHelper.cpp
    src/document/CodeDocument.h
    src/document/CodeDocument.cpp
    src/document/DocumentModel.h
    src/document/DocumentModel.cpp
    src/editor/CodeEditorItem.h
    src/editor/CodeEditorItem.cpp
    src/editor/CppHighlighter.h
    src/editor/CppHighlighter.cpp
    src/project/FileTreeModel.h
    src/project/FileTreeModel.cpp
    src/ai/AiSettings.h
    src/ai/AiSettings.cpp
    src/ai/ChatImages.h
    src/ai/ChatImages.cpp
    src/ai/FileTools.h
    src/ai/FileTools.cpp
    src/ai/PromptOptions.h
    src/ai/PromptOptions.cpp
    src/ai/Markdown.h
    src/ai/Markdown.cpp
    src/ai/ChatController.h
    src/ai/ChatController.cpp
)

target_include_directories(chui_ide PRIVATE
    src
    src/app
    src/document
    src/editor
    src/project
    src/ai
    ${CMAKE_CURRENT_BINARY_DIR}
)

target_link_libraries(chui_ide PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    # QtConcurrent::run — файловые инструменты агента считаются вне UI-потока.
    Qt6::Concurrent
    Qt6::Network
)

if(TARGET Qt6::Test)
    target_link_libraries(chui_ide PRIVATE Qt6::Test)
    target_compile_definitions(chui_ide PRIVATE CHUI_HAVE_QTTEST=1)
endif()

set_source_files_properties(qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_qml_module(chui_ide
    URI ChuiIde
    VERSION 1.0
    QML_FILES
        qml/Main.qml
        qml/CodeEditorView.qml
        qml/EditorPane.qml
        qml/ProjectPanel.qml
        qml/ChatPanel.qml
        qml/AiSettingsSheet.qml
        qml/Island.qml
        qml/TabStrip.qml
        qml/StatusBar.qml
        qml/WindowControls.qml
        qml/AppButton.qml
        qml/AppTextField.qml
        qml/AppDialog.qml
        qml/AppMenu.qml
        qml/AppMenuItem.qml
        qml/AppMenuSeparator.qml
        qml/Pill.qml
        qml/Theme.qml
    RESOURCES
        qml/assets/icons.qrc
        qml/assets/fonts.qrc
)

set_target_properties(chui_ide PROPERTIES
    WIN32_EXECUTABLE TRUE
    MACOSX_BUNDLE TRUE
)

install(TARGETS chui_ide
    BUNDLE DESTINATION .
    RUNTIME DESTINATION bin
)

# Тесты: машинная проверка того, что раньше смотрели глазами — разбор буфера
# обмена, ужатие картинок, потолки и части content для vision. Собираются,
# только если есть Qt6::Test и включён BUILD_TESTING (по умолчанию включён:
# ctest в каталоге сборки). Обычной сборке приложения они не мешают.
include(CTest)
if(BUILD_TESTING AND TARGET Qt6::Test)
    enable_testing()
    add_subdirectory(tests)
endif()
