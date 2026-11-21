cmake_minimum_required(VERSION 3.21)

project(fb2lib VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 REQUIRED COMPONENTS Gui Widgets Sql Network Concurrent Test)
find_package(ZLIB REQUIRED)
# QtPdf (optional): PDF covers and a metadata fallback for damaged / encrypted PDFs.
find_package(Qt6 OPTIONAL_COMPONENTS Pdf)
# Custom SQL functions (Unicode-folded annotation/keyword filter) need the SAME libsqlite3 as Qt's
# QSQLITE plugin: true for Linux distribution Qt (-system-sqlite), not for the official Qt
# builds on Windows/macOS (private SQLite copy). Off → the filter runs in C++ (same results).
if(UNIX AND NOT APPLE)
    set(FB2LIB_SQLITE_FUNCTIONS_DEFAULT ON)
else()
    set(FB2LIB_SQLITE_FUNCTIONS_DEFAULT OFF)
endif()
option(FB2LIB_SQLITE_FUNCTIONS "Register SQL functions on Qt's SQLite (Qt must use the system libsqlite3)"
       ${FB2LIB_SQLITE_FUNCTIONS_DEFAULT})
if(FB2LIB_SQLITE_FUNCTIONS)
    find_package(SQLite3 REQUIRED)
endif()

qt_standard_project_setup()
include(CTest)

# Core library code shared by the app and the tests (no widgets).
add_library(fb2lib_core STATIC
    src/archive_scanner.cpp
    src/book_content.cpp
    src/book_database.cpp
    src/book_files.cpp
    src/document_formats.cpp
    src/book_matching.cpp
    src/collection_insights.cpp
    src/reader_devices.cpp
    src/book_table_model.cpp
    src/ebook_model.cpp
    src/epub_reader.cpp
    src/epub_writer.cpp
    src/fb2_to_ebook.cpp
    src/fulltext_index.cpp
    src/ebook_converter.cpp
    src/kf8_writer.cpp
    src/mobi6_writer.cpp
    src/mobi_utils.cpp
    src/genre_catalog.cpp
    src/inpx_catalog.cpp
    src/library_catalog.cpp
    src/library_updater.cpp
    src/scan_distribution.cpp
    src/scan_worker.cpp
    src/smtp_mailer.cpp
    src/text_catalog.cpp
    src/zip_reader.cpp
)
target_include_directories(fb2lib_core PUBLIC src)
target_link_libraries(fb2lib_core PUBLIC Qt6::Core Qt6::Gui Qt6::Sql Qt6::Network ZLIB::ZLIB)
if(TARGET Qt6::Pdf)
    target_link_libraries(fb2lib_core PRIVATE Qt6::Pdf)
    target_compile_definitions(fb2lib_core PRIVATE FB2LIB_HAS_QTPDF)
    message(STATUS "QtPdf found: PDF covers enabled")
else()
    message(STATUS "QtPdf not found: PDF covers disabled (metadata uses the native parser)")
endif()
if(FB2LIB_SQLITE_FUNCTIONS)
    target_link_libraries(fb2lib_core PUBLIC SQLite::SQLite3)
    target_compile_definitions(fb2lib_core PRIVATE FB2LIB_SQLITE_FUNCTIONS)
endif()

set(FB2LIB_APP_SOURCES
    src/main.cpp
    src/appsettings.cpp
    src/book_details_panel.cpp
    src/book_edit_dialog.cpp
    src/cli.cpp
    src/collection_dialog.cpp
    src/database_load_worker.cpp
    src/main_window.cpp
    src/main_window_library.cpp
    src/main_window_collections.cpp
    src/main_window_extras.cpp
    src/main_window_kindle.cpp
    src/main_window_devices.cpp
    src/main_window_catalog.cpp
    src/settings_dialog.cpp
)
qt_add_executable(fb2lib ${FB2LIB_APP_SOURCES})
# Window icon built into the program (title bar / taskbar even when run from the build folder).
qt_add_resources(fb2lib "icons"
    PREFIX "/icons"
    BASE packaging/icons
    FILES packaging/icons/fb2lib-16.png packaging/icons/fb2lib-32.png packaging/icons/fb2lib-48.png
          packaging/icons/fb2lib-64.png packaging/icons/fb2lib-128.png packaging/icons/fb2lib-256.png)

target_include_directories(fb2lib PRIVATE src)

target_link_libraries(fb2lib PRIVATE
    fb2lib_core
    Qt6::Widgets
    Qt6::Sql
    Qt6::Concurrent
)

# --- Packaging (see docs/packaging.md); no effect on the Linux dev build -------------------
if(WIN32)
    # GUI subsystem (no console window) + a console twin fb2lib-cli.exe for the --update etc.
    # commands, whose output a GUI-subsystem exe could not print to cmd/PowerShell.
    set(FB2LIB_ICO ${CMAKE_SOURCE_DIR}/packaging/icons/fb2lib.ico)
    configure_file(packaging/windows/fb2lib.rc.in ${CMAKE_BINARY_DIR}/fb2lib.rc @ONLY)
    target_sources(fb2lib PRIVATE ${CMAKE_BINARY_DIR}/fb2lib.rc)
    set_target_properties(fb2lib PROPERTIES WIN32_EXECUTABLE ON)
    qt_add_executable(fb2lib-cli ${FB2LIB_APP_SOURCES} ${CMAKE_BINARY_DIR}/fb2lib.rc)
    target_include_directories(fb2lib-cli PRIVATE src)
    target_link_libraries(fb2lib-cli PRIVATE fb2lib_core Qt6::Widgets Qt6::Sql)
    install(TARGETS fb2lib-cli RUNTIME DESTINATION .)
elseif(APPLE)
    set(FB2LIB_ICNS "" CACHE FILEPATH "App icon (.icns); build-macos.sh generates one with iconutil")
    if(FB2LIB_ICNS AND EXISTS ${FB2LIB_ICNS})
        target_sources(fb2lib PRIVATE ${FB2LIB_ICNS})
        set_source_files_properties(${FB2LIB_ICNS} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    endif()
    set_target_properties(fb2lib PROPERTIES
        MACOSX_BUNDLE ON
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_SOURCE_DIR}/packaging/macos/Info.plist.in
        MACOSX_BUNDLE_GUI_IDENTIFIER io.github.fb2lib
        MACOSX_BUNDLE_BUNDLE_NAME fb2lib
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
        MACOSX_BUNDLE_ICON_FILE fb2lib.icns)
endif()
include(GNUInstallDirs)
if(WIN32)
    install(TARGETS fb2lib RUNTIME DESTINATION .)
else()
    install(TARGETS fb2lib BUNDLE DESTINATION . RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
if(UNIX AND NOT APPLE)
    install(FILES packaging/linux/fb2lib.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES packaging/icons/fb2lib.svg
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
    foreach(size 256 128 64 48 32 16)
        install(FILES packaging/icons/fb2lib-${size}.png
                DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps
                RENAME fb2lib.png)
    endforeach()
endif()

enable_testing()

qt_add_executable(fb2lib_tests
    tests/tst_scan_distribution.cpp
)

target_link_libraries(fb2lib_tests PRIVATE
    fb2lib_core
    Qt6::Test
)

target_include_directories(fb2lib_tests PRIVATE src)

add_test(NAME fb2lib_tests COMMAND $<TARGET_FILE:fb2lib_tests>)

qt_add_executable(fb2lib_library_tests
    tests/tst_library_update.cpp
)

target_link_libraries(fb2lib_library_tests PRIVATE
    fb2lib_core
    Qt6::Test
    Qt6::Sql
)

qt_add_executable(fb2lib_zip_inpx_tests
    tests/tst_zip_inpx.cpp
)

target_link_libraries(fb2lib_zip_inpx_tests PRIVATE
    fb2lib_core
    Qt6::Test
)

target_include_directories(fb2lib_zip_inpx_tests PRIVATE src)
target_compile_definitions(fb2lib_zip_inpx_tests PRIVATE FB2LIB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

add_test(NAME fb2lib_zip_inpx_tests COMMAND $<TARGET_FILE:fb2lib_zip_inpx_tests>)

target_include_directories(fb2lib_library_tests PRIVATE src)

add_test(NAME fb2lib_library_tests COMMAND $<TARGET_FILE:fb2lib_library_tests>)

qt_add_executable(fb2lib_book_content_tests
    tests/tst_book_content.cpp
)
target_link_libraries(fb2lib_book_content_tests PRIVATE
    fb2lib_core
    Qt6::Test
)
target_include_directories(fb2lib_book_content_tests PRIVATE src)
add_test(NAME fb2lib_book_content_tests COMMAND $<TARGET_FILE:fb2lib_book_content_tests>)

qt_add_executable(fb2lib_converter_tests
    tests/tst_converter.cpp
)
target_link_libraries(fb2lib_converter_tests PRIVATE
    fb2lib_core
    Qt6::Test
)
target_include_directories(fb2lib_converter_tests PRIVATE src)
add_test(NAME fb2lib_converter_tests COMMAND $<TARGET_FILE:fb2lib_converter_tests>)

qt_add_executable(fb2lib_document_formats_tests
    tests/tst_document_formats.cpp
)
target_link_libraries(fb2lib_document_formats_tests PRIVATE
    fb2lib_core
    Qt6::Test
)
target_include_directories(fb2lib_document_formats_tests PRIVATE src)
add_test(NAME fb2lib_document_formats_tests COMMAND $<TARGET_FILE:fb2lib_document_formats_tests>)

qt_add_executable(fb2lib_smtp_mailer_tests
    tests/tst_smtp_mailer.cpp
)
target_link_libraries(fb2lib_smtp_mailer_tests PRIVATE
    fb2lib_core
    Qt6::Network
    Qt6::Concurrent
    Qt6::Test
)
target_include_directories(fb2lib_smtp_mailer_tests PRIVATE src)
add_test(NAME fb2lib_smtp_mailer_tests COMMAND $<TARGET_FILE:fb2lib_smtp_mailer_tests>)
qt_add_executable(fb2lib_fulltext_tests
    tests/tst_fulltext.cpp
)
target_link_libraries(fb2lib_fulltext_tests PRIVATE
    fb2lib_core
    Qt6::Test
    Qt6::Sql
)
target_include_directories(fb2lib_fulltext_tests PRIVATE src)
if(TARGET Qt6::Pdf)
    target_compile_definitions(fb2lib_fulltext_tests PRIVATE FB2LIB_HAS_QTPDF)
endif()
add_test(NAME fb2lib_fulltext_tests COMMAND $<TARGET_FILE:fb2lib_fulltext_tests>)
set_tests_properties(fb2lib_fulltext_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

qt_add_executable(fb2lib_devices_tests
    tests/tst_devices.cpp
)
target_link_libraries(fb2lib_devices_tests PRIVATE
    fb2lib_core
    Qt6::Test
)
target_include_directories(fb2lib_devices_tests PRIVATE src)
add_test(NAME fb2lib_devices_tests COMMAND $<TARGET_FILE:fb2lib_devices_tests>)

qt_add_executable(fb2lib_catalog_tests
    tests/tst_catalog.cpp
)
target_link_libraries(fb2lib_catalog_tests PRIVATE
    fb2lib_core
    Qt6::Gui
    Qt6::Test
)
target_include_directories(fb2lib_catalog_tests PRIVATE src)
add_test(NAME fb2lib_catalog_tests COMMAND $<TARGET_FILE:fb2lib_catalog_tests>)
set_tests_properties(fb2lib_catalog_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
