cmake_minimum_required(VERSION 3.21)

project(libkeeper VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 REQUIRED COMPONENTS Gui Widgets Sql Network Concurrent Test)
find_package(ZLIB REQUIRED)
# QtPdf (optional): PDF covers and a metadata fallback for damaged / encrypted PDFs.
find_package(Qt6 OPTIONAL_COMPONENTS Pdf)
# Qt 6.8's OpenGL lookup still links Apple's AGL framework, which the Xcode 26 SDK no longer has
# ("ld: framework 'AGL' not found"). Nothing here uses AGL, so drop it.
if(APPLE AND TARGET WrapOpenGL::WrapOpenGL)
    get_target_property(_libkeeper_gl_libs WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
    if(_libkeeper_gl_libs)
        list(FILTER _libkeeper_gl_libs EXCLUDE REGEX "AGL")
        set_target_properties(WrapOpenGL::WrapOpenGL PROPERTIES INTERFACE_LINK_LIBRARIES "${_libkeeper_gl_libs}")
    endif()
endif()
# Custom SQL functions (Unicode-folded annotation/keyword filter) need the SAME libsqlite3 as Qt's
# QSQLITE plugin: true for Linux distribution Qt (-system-sqlite), not for the official Qt
# builds on Windows/macOS (private SQLite copy). Off → the filter runs in C++ (same results).
if(UNIX AND NOT APPLE)
    set(LIBKEEPER_SQLITE_FUNCTIONS_DEFAULT ON)
else()
    set(LIBKEEPER_SQLITE_FUNCTIONS_DEFAULT OFF)
endif()
option(LIBKEEPER_SQLITE_FUNCTIONS "Register SQL functions on Qt's SQLite (Qt must use the system libsqlite3)"
       ${LIBKEEPER_SQLITE_FUNCTIONS_DEFAULT})
if(LIBKEEPER_SQLITE_FUNCTIONS)
    find_package(SQLite3 REQUIRED)
endif()

qt_standard_project_setup()
include(CTest)

# Core library code shared by the app and the tests (no widgets).
add_library(libkeeper_core STATIC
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
    src/hyphenator.cpp
    src/language_codes.cpp
    src/ebook_cleanup.cpp
    src/apnx.cpp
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
target_include_directories(libkeeper_core PUBLIC src)
target_link_libraries(libkeeper_core PUBLIC Qt6::Core Qt6::Gui Qt6::Sql Qt6::Network ZLIB::ZLIB)
if(TARGET Qt6::Pdf)
    target_link_libraries(libkeeper_core PRIVATE Qt6::Pdf)
    target_compile_definitions(libkeeper_core PRIVATE LIBKEEPER_HAS_QTPDF)
    message(STATUS "QtPdf found: PDF covers enabled")
else()
    message(STATUS "QtPdf not found: PDF covers disabled (metadata uses the native parser)")
endif()
if(LIBKEEPER_SQLITE_FUNCTIONS)
    target_link_libraries(libkeeper_core PUBLIC SQLite::SQLite3)
    target_compile_definitions(libkeeper_core PRIVATE LIBKEEPER_SQLITE_FUNCTIONS)
endif()

set(LIBKEEPER_APP_SOURCES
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
# Hyphenation patterns for the converter (licenses: resources/hyphenation/README.md, also built in).
qt_add_resources(libkeeper_core "hyphenation"
    PREFIX "/hyphenation"
    BASE resources/hyphenation
    FILES resources/hyphenation/hyph_ru_RU.dic resources/hyphenation/hyph_be_BY.dic
          resources/hyphenation/hyph_uk_UA.dic resources/hyphenation/hyph_pl_PL.dic
          resources/hyphenation/README.md)

qt_add_executable(libkeeper ${LIBKEEPER_APP_SOURCES})
# Window icon built into the program (title bar / taskbar even when run from the build folder).
qt_add_resources(libkeeper "icons"
    PREFIX "/icons"
    BASE packaging/icons
    FILES packaging/icons/libkeeper-16.png packaging/icons/libkeeper-32.png packaging/icons/libkeeper-48.png
          packaging/icons/libkeeper-64.png packaging/icons/libkeeper-128.png packaging/icons/libkeeper-256.png)

target_include_directories(libkeeper PRIVATE src)

target_link_libraries(libkeeper PRIVATE
    libkeeper_core
    Qt6::Widgets
    Qt6::Sql
    Qt6::Concurrent
)

# --- Packaging (see docs/packaging.md); no effect on the Linux dev build -------------------
if(WIN32)
    # GUI subsystem (no console window) + a console twin libkeeper-cli.exe for the --update etc.
    # commands, whose output a GUI-subsystem exe could not print to cmd/PowerShell.
    set(LIBKEEPER_ICO ${CMAKE_SOURCE_DIR}/packaging/icons/libkeeper.ico)
    configure_file(packaging/windows/libkeeper.rc.in ${CMAKE_BINARY_DIR}/libkeeper.rc @ONLY)
    target_sources(libkeeper PRIVATE ${CMAKE_BINARY_DIR}/libkeeper.rc)
    set_target_properties(libkeeper PROPERTIES WIN32_EXECUTABLE ON)
    qt_add_executable(libkeeper-cli ${LIBKEEPER_APP_SOURCES} ${CMAKE_BINARY_DIR}/libkeeper.rc)
    target_include_directories(libkeeper-cli PRIVATE src)
    target_link_libraries(libkeeper-cli PRIVATE libkeeper_core Qt6::Widgets Qt6::Sql)
    install(TARGETS libkeeper-cli RUNTIME DESTINATION .)
elseif(APPLE)
    set(LIBKEEPER_ICNS "" CACHE FILEPATH "App icon (.icns); build-macos.sh generates one with iconutil")
    if(LIBKEEPER_ICNS AND EXISTS ${LIBKEEPER_ICNS})
        target_sources(libkeeper PRIVATE ${LIBKEEPER_ICNS})
        set_source_files_properties(${LIBKEEPER_ICNS} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    endif()
    set_target_properties(libkeeper PROPERTIES
        MACOSX_BUNDLE ON
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_SOURCE_DIR}/packaging/macos/Info.plist.in
        MACOSX_BUNDLE_GUI_IDENTIFIER io.github.libkeeper
        MACOSX_BUNDLE_BUNDLE_NAME LibKeeper
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
        MACOSX_BUNDLE_ICON_FILE libkeeper.icns)
endif()
include(GNUInstallDirs)
if(WIN32)
    install(TARGETS libkeeper RUNTIME DESTINATION .)
else()
    install(TARGETS libkeeper BUNDLE DESTINATION . RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
if(UNIX AND NOT APPLE)
    install(FILES packaging/linux/libkeeper.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES packaging/icons/libkeeper.svg
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
    foreach(size 256 128 64 48 32 16)
        install(FILES packaging/icons/libkeeper-${size}.png
                DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps
                RENAME libkeeper.png)
    endforeach()
endif()

# Tests (BUILD_TESTING from include(CTest), ON by default; the web Docker image builds without them).
if(BUILD_TESTING)
enable_testing()

qt_add_executable(libkeeper_tests
    tests/tst_scan_distribution.cpp
)

target_link_libraries(libkeeper_tests PRIVATE
    libkeeper_core
    Qt6::Test
)

target_include_directories(libkeeper_tests PRIVATE src)

add_test(NAME libkeeper_tests COMMAND $<TARGET_FILE:libkeeper_tests>)

qt_add_executable(libkeeper_library_tests
    tests/tst_library_update.cpp
)

target_link_libraries(libkeeper_library_tests PRIVATE
    libkeeper_core
    Qt6::Test
    Qt6::Sql
)

qt_add_executable(libkeeper_zip_inpx_tests
    tests/tst_zip_inpx.cpp
)

target_link_libraries(libkeeper_zip_inpx_tests PRIVATE
    libkeeper_core
    Qt6::Test
)

target_include_directories(libkeeper_zip_inpx_tests PRIVATE src)
target_compile_definitions(libkeeper_zip_inpx_tests PRIVATE LIBKEEPER_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

add_test(NAME libkeeper_zip_inpx_tests COMMAND $<TARGET_FILE:libkeeper_zip_inpx_tests>)

target_include_directories(libkeeper_library_tests PRIVATE src)

add_test(NAME libkeeper_library_tests COMMAND $<TARGET_FILE:libkeeper_library_tests>)

qt_add_executable(libkeeper_book_content_tests
    tests/tst_book_content.cpp
)
target_link_libraries(libkeeper_book_content_tests PRIVATE
    libkeeper_core
    Qt6::Test
)
target_include_directories(libkeeper_book_content_tests PRIVATE src)
add_test(NAME libkeeper_book_content_tests COMMAND $<TARGET_FILE:libkeeper_book_content_tests>)

qt_add_executable(libkeeper_converter_tests
    tests/tst_converter.cpp
)
target_link_libraries(libkeeper_converter_tests PRIVATE
    libkeeper_core
    Qt6::Test
)
target_include_directories(libkeeper_converter_tests PRIVATE src)
add_test(NAME libkeeper_converter_tests COMMAND $<TARGET_FILE:libkeeper_converter_tests>)

qt_add_executable(libkeeper_document_formats_tests
    tests/tst_document_formats.cpp
)
target_link_libraries(libkeeper_document_formats_tests PRIVATE
    libkeeper_core
    Qt6::Test
)
target_include_directories(libkeeper_document_formats_tests PRIVATE src)
add_test(NAME libkeeper_document_formats_tests COMMAND $<TARGET_FILE:libkeeper_document_formats_tests>)

qt_add_executable(libkeeper_smtp_mailer_tests
    tests/tst_smtp_mailer.cpp
)
target_link_libraries(libkeeper_smtp_mailer_tests PRIVATE
    libkeeper_core
    Qt6::Network
    Qt6::Concurrent
    Qt6::Test
)
target_include_directories(libkeeper_smtp_mailer_tests PRIVATE src)
add_test(NAME libkeeper_smtp_mailer_tests COMMAND $<TARGET_FILE:libkeeper_smtp_mailer_tests>)
qt_add_executable(libkeeper_fulltext_tests
    tests/tst_fulltext.cpp
)
target_link_libraries(libkeeper_fulltext_tests PRIVATE
    libkeeper_core
    Qt6::Test
    Qt6::Sql
)
target_include_directories(libkeeper_fulltext_tests PRIVATE src)
if(TARGET Qt6::Pdf)
    target_compile_definitions(libkeeper_fulltext_tests PRIVATE LIBKEEPER_HAS_QTPDF)
endif()
add_test(NAME libkeeper_fulltext_tests COMMAND $<TARGET_FILE:libkeeper_fulltext_tests>)
set_tests_properties(libkeeper_fulltext_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

qt_add_executable(libkeeper_devices_tests
    tests/tst_devices.cpp
)
target_link_libraries(libkeeper_devices_tests PRIVATE
    libkeeper_core
    Qt6::Test
)
target_include_directories(libkeeper_devices_tests PRIVATE src)
add_test(NAME libkeeper_devices_tests COMMAND $<TARGET_FILE:libkeeper_devices_tests>)

qt_add_executable(libkeeper_catalog_tests
    tests/tst_catalog.cpp
)
target_link_libraries(libkeeper_catalog_tests PRIVATE
    libkeeper_core
    Qt6::Gui
    Qt6::Test
)
target_include_directories(libkeeper_catalog_tests PRIVATE src)
add_test(NAME libkeeper_catalog_tests COMMAND $<TARGET_FILE:libkeeper_catalog_tests>)
set_tests_properties(libkeeper_catalog_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
