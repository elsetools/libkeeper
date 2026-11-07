cmake_minimum_required(VERSION 3.21)

project(fb2lib VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets Sql Test)

qt_standard_project_setup()
include(CTest)

qt_add_executable(fb2lib
    src/main.cpp
    src/appsettings.cpp
    src/archive_scanner.cpp
    src/book_database.cpp
    src/books_filter_proxy_model.cpp
    src/book_table_model.cpp
    src/database_load_worker.cpp
    src/create_db_dialog.cpp
    src/main_window.cpp
    src/scan_worker.cpp
    src/settings_dialog.cpp
    src/text_catalog.cpp
    src/scan_distribution.cpp
)

target_include_directories(fb2lib PRIVATE src)

target_link_libraries(fb2lib PRIVATE
    Qt6::Widgets
    Qt6::Sql
)

enable_testing()

qt_add_executable(fb2lib_tests
    tests/tst_scan_distribution.cpp
    src/scan_distribution.cpp
    src/books_filter_proxy_model.cpp
)

target_link_libraries(fb2lib_tests PRIVATE
    Qt6::Test
    Qt6::Widgets
)

target_include_directories(fb2lib_tests PRIVATE src)

add_test(NAME fb2lib_tests COMMAND $<TARGET_FILE:fb2lib_tests>)

qt_add_executable(fb2lib_library_tests
    tests/tst_library_update.cpp
    src/archive_scanner.cpp
    src/book_database.cpp
    src/book_table_model.cpp
)

target_link_libraries(fb2lib_library_tests PRIVATE
    Qt6::Test
    Qt6::Sql
)

target_include_directories(fb2lib_library_tests PRIVATE src)

add_test(NAME fb2lib_library_tests COMMAND $<TARGET_FILE:fb2lib_library_tests>)
