# Тесты chui_iDE. Один бинарник на все проверки: `ctest` в каталоге сборки
# запускает его целиком. Источники приложения линкуются напрямую, без
# библиотеки: тестам нужны ClipboardHelper и ChatImages, а не GUI.
add_executable(chui_tests
    chui_tests.cpp
    ${CMAKE_SOURCE_DIR}/src/app/ClipboardHelper.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ChatImages.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/FileTools.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/PromptOptions.cpp
)

target_include_directories(chui_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/app
    ${CMAKE_SOURCE_DIR}/src/ai
)

target_link_libraries(chui_tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Test
)

add_test(NAME chui_tests COMMAND chui_tests)
