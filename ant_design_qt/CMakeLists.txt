cmake_minimum_required(VERSION 3.22)
project(ant_design_qt VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_AUTOMOC ON)

option(ADQT_BUILD_TESTS "Build ant_design_qt tests." OFF)
option(ADQT_BUILD_BENCHMARKS "Build ant_design_qt performance benchmarks." OFF)
option(ADQT_STRICT_COMPILE "Treat ant_design_qt compiler warnings as errors." ON)

include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/ProjectWarnings.cmake")
if(ADQT_STRICT_COMPILE)
    snow_enable_strict_warnings()
endif()
snow_enable_clang_tidy()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/SnowQt.cmake")
snow_find_qt(COMPONENTS Widgets Svg Network LinguistTools)
if(NOT TARGET snow_image::snow_image)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../snow_image"
        "${CMAKE_CURRENT_BINARY_DIR}/snow_image" EXCLUDE_FROM_ALL)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/SnowTestCliGuard.cmake")

file(GLOB ADQT_ICON_CORE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/adqt_icon_core/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/adqt_icon_core/src/*.h"
)
add_library(adqt_icon_core STATIC ${ADQT_ICON_CORE_SOURCES})
snow_apply_release_options(adqt_icon_core)
add_library(adqt::icon_core ALIAS adqt_icon_core)
target_include_directories(adqt_icon_core SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/adqt_icon_core/src"
)
target_link_libraries(adqt_icon_core PUBLIC Qt6::Widgets Qt6::Svg)

file(GLOB_RECURSE ADQT_ICONS_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_icons_qt/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_icons_qt/src/*.h"
)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/AdQtIconSubset.cmake")
if(ADQT_ICON_USAGE_ROOTS)
    if(ADQT_BUILD_TESTS OR ADQT_BUILD_BENCHMARKS)
        message(FATAL_ERROR "AdQt icon subsets are for application-only builds; tests need the full pack")
    endif()
    adqt_generate_icon_subset(_adqt_icon_subset_source NAME antd_icons
        USAGE_ROOTS ${ADQT_ICON_USAGE_ROOTS}
            "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src")
    list(REMOVE_ITEM ADQT_ICONS_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_icons_qt/src/antd_icons.cpp")
    list(APPEND ADQT_ICONS_SOURCES "${_adqt_icon_subset_source}")
endif()
# The checked-in icon registry is validated by its generator and is too large
# for useful source-level linting. It remains subject to strict compilation.
set_source_files_properties(
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_icons_qt/src/antd_icons.cpp"
    PROPERTIES
        SKIP_LINTING ON
        SKIP_UNITY_BUILD_INCLUSION ON
)
add_library(ant_design_icons_qt STATIC ${ADQT_ICONS_SOURCES})
if(SNOW_APPS_ENABLE_RELEASE_SIZE_OPTIMIZATION)
    snow_apply_release_options(ant_design_icons_qt POLICY size)
else()
    snow_apply_release_options(ant_design_icons_qt)
endif()
add_library(adqt::icons ALIAS ant_design_icons_qt)
target_include_directories(ant_design_icons_qt SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_icons_qt/src"
)
target_link_libraries(ant_design_icons_qt PUBLIC adqt::icon_core Qt6::Widgets Qt6::Svg)

file(GLOB_RECURSE ADQT_WIDGET_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src/*.h"
)
# Canvas controls share the widget theme without depending on the widget or image libraries.
file(GLOB ADQT_THEME_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src/theme/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src/theme/*.h"
)
list(REMOVE_ITEM ADQT_WIDGET_SOURCES ${ADQT_THEME_SOURCES})
add_library(ant_design_qt_theme STATIC ${ADQT_THEME_SOURCES})
add_library(adqt::theme ALIAS ant_design_qt_theme)
target_compile_features(ant_design_qt_theme PUBLIC cxx_std_20)
snow_apply_release_options(ant_design_qt_theme)
target_include_directories(ant_design_qt_theme SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src")
target_link_libraries(ant_design_qt_theme PUBLIC Qt6::Widgets)
# Window DPI support needs only Qt. Keep it usable by passive auxiliary windows without
# pulling in icon rendering and image codecs, while the widget library shares its implementation.
set(ADQT_WINDOW_DPI_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src/widgets/control_scale.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src/widgets/control_scale.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src/widgets/dpi_stable_window_controller.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src/widgets/dpi_stable_window_controller.cpp")
list(REMOVE_ITEM ADQT_WIDGET_SOURCES ${ADQT_WINDOW_DPI_SOURCES})
# Native surface observation and interaction constraints are shared by widgets
# and application window adapters without pulling in icons or image codecs.
set(ADQT_NATIVE_WINDOW_SOURCES
    packages/ant_design_qt/src/widgets/detail/window_surface_observer.cpp)
list(REMOVE_ITEM ADQT_WIDGET_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src/widgets/detail/window_surface_observer.cpp")
add_library(ant_design_qt_native_window STATIC ${ADQT_NATIVE_WINDOW_SOURCES})
add_library(adqt::native_window ALIAS ant_design_qt_native_window)
snow_apply_release_options(ant_design_qt_native_window)
target_include_directories(ant_design_qt_native_window SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src")
target_link_libraries(ant_design_qt_native_window PUBLIC Qt6::Widgets)
if(APPLE)
    enable_language(OBJCXX)
    target_sources(ant_design_qt_native_window PRIVATE
        packages/ant_design_qt/src/widgets/detail/window_caption_mac.mm
        packages/ant_design_qt/src/widgets/detail/window_surface_observer_mac.mm
        packages/ant_design_qt/src/widgets/detail/native_window_policy_mac.mm)
    target_link_libraries(ant_design_qt_native_window PRIVATE "-framework AppKit")
endif()
add_library(ant_design_qt_dpi_window STATIC ${ADQT_WINDOW_DPI_SOURCES})
add_library(adqt::dpi_window ALIAS ant_design_qt_dpi_window)
snow_apply_release_options(ant_design_qt_dpi_window)
target_include_directories(ant_design_qt_dpi_window SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src")
target_link_libraries(ant_design_qt_dpi_window PUBLIC Qt6::Widgets)
if(WIN32)
    target_link_libraries(ant_design_qt_dpi_window PRIVATE comctl32 user32)
    target_compile_definitions(ant_design_qt_dpi_window PRIVATE NOMINMAX)
endif()
if(MSVC)
    target_compile_options(ant_design_qt_dpi_window PRIVATE /utf-8)
endif()

add_library(ant_design_qt STATIC ${ADQT_WIDGET_SOURCES})
snow_apply_release_options(ant_design_qt)
# Keep the modal-blocking query behind a private adapter so native input and
# popup hover use Qt's complete modal stack on every platform. Consumers finalize
# executables in sibling directories, so this static library's private link
# dependency must remain visible there as well.
snow_find_qt_private(Gui)
target_link_libraries(ant_design_qt PRIVATE Qt6::GuiPrivate adqt::native_window)
if(APPLE)
    # Qt 6.12.0's source retains QAccessibleCache's private destruction slot and
    # stale-interface lookup. Keep the repair and review its ABI again on upgrades;
    # source review does not replace the native macOS accessibility regression.
    if(NOT Qt6Gui_VERSION VERSION_EQUAL "6.12.0")
        message(WARNING
            "AdQt macOS accessibility repair's source ABI was reviewed with Qt 6.12.0; "
            "review widgets/platform_compatibility.cpp and run "
            "adqt-widget-accessibility-repair-tests with Qt ${Qt6Gui_VERSION}.")
    endif()
    enable_language(OBJCXX)
    target_sources(ant_design_qt PRIVATE
        packages/ant_design_qt/src/widgets/context_menu_mac.mm
        packages/ant_design_qt/src/widgets/modal_mac.mm
        packages/ant_design_qt/src/widgets/detail/window_surface_mac.mm
        packages/ant_design_qt/src/widgets/detail/top_level_popup_window_mac.mm)
    # QPlatformMenu keeps Cocoa's modal ownership and mouse-release cleanup in Qt.
    target_link_libraries(ant_design_qt PRIVATE "-framework AppKit")
endif()
add_library(adqt::widgets ALIAS ant_design_qt)
target_include_directories(ant_design_qt SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src"
)
target_link_libraries(ant_design_qt PUBLIC adqt::theme adqt::dpi_window adqt::icon_core adqt::icons
    Qt6::Widgets Qt6::Svg Qt6::Network snow_image::snow_image)
target_precompile_headers(ant_design_qt PRIVATE
    <algorithm>
    <memory>
    <optional>
    <string>
    <vector>
    <QtCore/QObject>
    <QtCore/QString>
    <QtGui/QColor>
    <QtGui/QImage>
    <QtGui/QPainter>
    <QtWidgets/QWidget>
)
# Widget sources reuse common anonymous-namespace helper names extensively,
# which makes this target unsafe to combine into unity translation units.

set(QT_I18N_SOURCE_LANGUAGE en_US)
file(GLOB ADQT_TS_FILES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/i18n/ant_design_qt_*.ts"
)
list(SORT ADQT_TS_FILES)
qt_add_translations(
    ant_design_qt
    TS_FILES ${ADQT_TS_FILES}
    SOURCE_TARGETS ant_design_qt
    SOURCES examples/theme-demo/progress_docs_page.cpp examples/theme-demo/progress_docs_page.h
        examples/theme-demo/result_docs_page.cpp examples/theme-demo/result_docs_page.h
    RESOURCE_PREFIX "/ant_design_qt/i18n"
    LUPDATE_TARGET ant_design_qt_update_translations
    LUPDATE_OPTIONS -no-obsolete
    LRELEASE_TARGET ant_design_qt_release_translations
    LRELEASE_OPTIONS
)

if(WIN32)
    target_compile_definitions(ant_design_qt PRIVATE NOMINMAX)
    target_link_libraries(ant_design_qt PUBLIC comctl32 dwmapi user32)
endif()
if(MSVC)
    target_compile_options(ant_design_qt_theme PRIVATE /utf-8)
    target_compile_options(adqt_icon_core PRIVATE /utf-8)
    target_compile_options(ant_design_icons_qt PRIVATE /utf-8)
    target_compile_options(ant_design_qt PRIVATE /utf-8)
endif()

file(GLOB ADQT_THEME_DEMO_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/examples/theme-demo/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/examples/theme-demo/*.h"
)
add_executable(theme-demo WIN32 EXCLUDE_FROM_ALL ${ADQT_THEME_DEMO_SOURCES})
target_link_libraries(theme-demo PRIVATE adqt::widgets Qt6::Widgets)
if(MSVC)
    target_compile_options(theme-demo PRIVATE /utf-8)
    target_precompile_headers(theme-demo PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/theme-demo/theme_demo_pch.h"
    )
endif()

if(ADQT_BUILD_TESTS)
    enable_testing()
    snow_find_qt(COMPONENTS Test)
    # Test binaries must report failures as stderr output plus a non-zero
    # exit code instead of blocking on modal dialogs.
    snow_link_test_cli_guard(qt)
    set(_adqt_subset_test_roots "${CMAKE_CURRENT_SOURCE_DIR}/packages/ant_design_qt/src")
    foreach(_adqt_subset_consumer IN ITEMS snow_shot snow_draw_qt)
        foreach(_adqt_subset_tree IN ITEMS src include)
            if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../${_adqt_subset_consumer}/${_adqt_subset_tree}")
                list(APPEND _adqt_subset_test_roots
                    "${CMAKE_CURRENT_SOURCE_DIR}/../${_adqt_subset_consumer}/${_adqt_subset_tree}")
            endif()
        endforeach()
    endforeach()
    adqt_generate_icon_subset(_adqt_subset_test_source NAME antd_subset_icons
        NAMESPACE adqt::icons::subset_test USAGE_ROOTS ${_adqt_subset_test_roots})
    add_executable(adqt-icon-subset-tests tests/icon_subset_tests.cpp "${_adqt_subset_test_source}")
    target_include_directories(adqt-icon-subset-tests PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/generated/antd_subset_icons")
    target_link_libraries(adqt-icon-subset-tests PRIVATE adqt::icons Qt6::Widgets)
    if(MSVC)
        target_compile_options(adqt-icon-subset-tests PRIVATE /utf-8)
    endif()
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-icon-subset-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-icon-subset-tests COMMAND adqt-icon-subset-tests)
    set_tests_properties(adqt-icon-subset-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_executable(adqt-checkerboard-tests
        packages/ant_design_qt/tests/checkerboard_tests.cpp)
    target_link_libraries(adqt-checkerboard-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-checkerboard-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-checkerboard-tests COMMAND adqt-checkerboard-tests)
    set_tests_properties(adqt-checkerboard-tests PROPERTIES
        LABELS "unit"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        TIMEOUT 30)
    add_executable(adqt-context-menu-tests
        packages/ant_design_qt/tests/context_menu_tests.cpp)
    target_link_libraries(adqt-context-menu-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-context-menu-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-context-menu-tests COMMAND adqt-context-menu-tests)
    set_tests_properties(adqt-context-menu-tests PROPERTIES
        LABELS "unit"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        TIMEOUT 30)
    add_executable(adqt-context-menu-lifecycle-tests
        packages/ant_design_qt/tests/context_menu_lifecycle_tests.cpp)
    target_link_libraries(adqt-context-menu-lifecycle-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-context-menu-lifecycle-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-context-menu-lifecycle-tests COMMAND adqt-context-menu-lifecycle-tests)
    set_tests_properties(adqt-context-menu-lifecycle-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
    if(APPLE)
        # This lifecycle check creates native menu items without displaying a popup.
        add_test(NAME adqt-context-menu-lifecycle-native-tests
            COMMAND adqt-context-menu-lifecycle-tests)
        set_tests_properties(adqt-context-menu-lifecycle-native-tests PROPERTIES
            LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=cocoa" TIMEOUT 30)
        add_executable(adqt-popup-stacking-native-tests tests/popup_stacking_native_tests.mm)
        add_executable(adqt-window-surface-policy-tests tests/window_surface_policy_tests.mm)
        target_link_libraries(adqt-window-surface-policy-tests PRIVATE
            adqt::native_window Qt6::Widgets "-framework AppKit")
        add_test(NAME adqt-window-surface-policy-tests
            COMMAND adqt-window-surface-policy-tests -platform offscreen)
        add_test(NAME adqt-window-surface-policy-native-tests
            COMMAND adqt-window-surface-policy-tests -platform cocoa)
        set_tests_properties(adqt-window-surface-policy-tests PROPERTIES LABELS "unit;macos")
        set_tests_properties(adqt-window-surface-policy-native-tests PROPERTIES
            LABELS "interactive;macos" RUN_SERIAL TRUE TIMEOUT 30)
        target_link_libraries(adqt-popup-stacking-native-tests PRIVATE
            adqt::widgets Qt6::Widgets "-framework AppKit")
        add_test(NAME adqt-popup-ownership-tests COMMAND adqt-popup-stacking-native-tests)
        set_tests_properties(adqt-popup-ownership-tests PROPERTIES
            LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
        add_test(NAME adqt-popup-stacking-native-tests COMMAND adqt-popup-stacking-native-tests)
        set_tests_properties(adqt-popup-stacking-native-tests PROPERTIES
            LABELS "interactive" ENVIRONMENT "QT_QPA_PLATFORM=cocoa"
            RUN_SERIAL TRUE TIMEOUT 30)
        add_executable(adqt-context-menu-native-tests tests/context_menu_native_tests.mm)
        target_link_libraries(adqt-context-menu-native-tests PRIVATE
            adqt::widgets Qt6::Test "-framework AppKit")
        add_test(NAME adqt-context-menu-native-item-tests
            COMMAND adqt-context-menu-native-tests --items-only)
        set_tests_properties(adqt-context-menu-native-item-tests PROPERTIES
            LABELS "unit"
            ENVIRONMENT "QT_QPA_PLATFORM=cocoa"
            TIMEOUT 30)
        add_test(NAME adqt-context-menu-native-tests COMMAND adqt-context-menu-native-tests)
        set_tests_properties(adqt-context-menu-native-tests PROPERTIES
            LABELS "interactive"
            ENVIRONMENT "QT_QPA_PLATFORM=cocoa"
            TIMEOUT 45)
    endif()

    add_executable(adqt-widget-diagnostics-tests tests/widget_diagnostics_tests.cpp)
    target_link_libraries(adqt-widget-diagnostics-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-widget-diagnostics-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-widget-diagnostics-tests COMMAND adqt-widget-diagnostics-tests)
    set_tests_properties(adqt-widget-diagnostics-tests PROPERTIES
        LABELS "unit"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    )
    add_executable(adqt-radio-rendering-tests tests/radio_rendering_tests.cpp)
    target_link_libraries(adqt-radio-rendering-tests PRIVATE adqt::widgets Qt6::Widgets)
    get_target_property(_adqt_radio_qt_core_type Qt6::Core TYPE)
    if(_adqt_radio_qt_core_type STREQUAL "STATIC_LIBRARY" AND TARGET Qt6::QOffscreenIntegrationPlugin)
        target_link_libraries(adqt-radio-rendering-tests PRIVATE Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-radio-rendering-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-radio-rendering-tests COMMAND adqt-radio-rendering-tests)
    set_tests_properties(adqt-radio-rendering-tests PROPERTIES
        LABELS "unit"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
    )

    add_executable(adqt-focus-interaction-tests tests/focus_interaction_tests.cpp)
    target_link_libraries(adqt-focus-interaction-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-focus-interaction-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-focus-interaction-tests COMMAND adqt-focus-interaction-tests)
    set_tests_properties(adqt-focus-interaction-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

    add_executable(adqt-interaction-overlay-tests tests/interaction_overlay_tests.cpp)
    target_link_libraries(adqt-interaction-overlay-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-interaction-overlay-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-interaction-overlay-tests COMMAND adqt-interaction-overlay-tests)
    set_tests_properties(adqt-interaction-overlay-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

    add_executable(adqt-text-edit-accessibility-tests tests/text_edit_accessibility_tests.cpp)
    target_link_libraries(adqt-text-edit-accessibility-tests PRIVATE adqt::widgets Qt6::Widgets)
    get_target_property(_adqt_text_edit_qt_core_type Qt6::Core TYPE)
    if(_adqt_text_edit_qt_core_type STREQUAL "STATIC_LIBRARY" AND TARGET Qt6::QOffscreenIntegrationPlugin)
        target_link_libraries(adqt-text-edit-accessibility-tests PRIVATE Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-text-edit-accessibility-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-text-edit-accessibility-tests COMMAND adqt-text-edit-accessibility-tests)
    set_tests_properties(adqt-text-edit-accessibility-tests PROPERTIES
        LABELS "unit"
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        TIMEOUT 30)

    add_executable(adqt-button-rendering-tests tests/button_rendering_tests.cpp)
    target_link_libraries(adqt-button-rendering-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-button-rendering-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-button-rendering-tests COMMAND adqt-button-rendering-tests)
    set_tests_properties(adqt-button-rendering-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

    add_executable(adqt-button-lifetime-tests tests/button_lifetime_tests.cpp)
    target_link_libraries(adqt-button-lifetime-tests PRIVATE adqt::widgets Qt6::Widgets)
    get_target_property(_adqt_button_qt_core_type Qt6::Core TYPE)
    if(_adqt_button_qt_core_type STREQUAL "STATIC_LIBRARY" AND TARGET Qt6::QOffscreenIntegrationPlugin)
        target_link_libraries(adqt-button-lifetime-tests PRIVATE Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-button-lifetime-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-button-lifetime-tests COMMAND adqt-button-lifetime-tests)
    set_tests_properties(adqt-button-lifetime-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
    )

    add_executable(adqt-input-number-layout-tests tests/input_number_layout_tests.cpp)
    target_link_libraries(adqt-input-number-layout-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-input-number-layout-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-input-number-layout-tests COMMAND adqt-input-number-layout-tests)
    set_tests_properties(adqt-input-number-layout-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

    add_executable(adqt-value-widget-lifetime-tests tests/value_widget_lifetime_tests.cpp)
    target_link_libraries(adqt-value-widget-lifetime-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-value-widget-lifetime-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-value-widget-lifetime-tests COMMAND adqt-value-widget-lifetime-tests)
    set_tests_properties(adqt-value-widget-lifetime-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

    add_executable(adqt-button-signal-lifetime-tests packages/ant_design_qt/tests/button_signal_lifetime_tests.cpp)
    set_target_properties(adqt-button-signal-lifetime-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-button-signal-lifetime-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-button-signal-lifetime-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-button-signal-lifetime-tests COMMAND adqt-button-signal-lifetime-tests -o -,txt)
    set_tests_properties(adqt-button-signal-lifetime-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

    add_executable(adqt-icon-cache-tests tests/icon_cache_tests.cpp)
    target_link_libraries(adqt-icon-cache-tests PRIVATE adqt::icon_core Qt6::Widgets)
    add_test(NAME adqt-icon-cache-tests COMMAND adqt-icon-cache-tests)
    if(WIN32)
        set_tests_properties(adqt-icon-cache-tests PROPERTIES
            ENVIRONMENT
                "QT_QPA_PLATFORM=windows;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QWindowsIntegrationPlugin>"
            ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        )
    else()
        set_tests_properties(adqt-icon-cache-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()

    add_executable(adqt-icon-core-tests tests/icon_core_tests.cpp)
    target_link_libraries(adqt-icon-core-tests PRIVATE adqt::widgets Qt6::Widgets)
    add_test(NAME adqt-icon-core-tests COMMAND adqt-icon-core-tests)
    if(WIN32)
        set_tests_properties(adqt-icon-core-tests PROPERTIES
            ENVIRONMENT
                "QT_QPA_PLATFORM=windows;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QWindowsIntegrationPlugin>"
            ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        )
    else()
        set_tests_properties(adqt-icon-core-tests PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        )
    endif()
    add_executable(adqt-image-tests packages/ant_design_qt/tests/tst_image.cpp)
    set_target_properties(adqt-image-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-image-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-image-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-image-tests COMMAND adqt-image-tests)
    if(WIN32)
        set_tests_properties(adqt-image-tests PROPERTIES
            ENVIRONMENT
                "QT_QPA_PLATFORM=windows;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QWindowsIntegrationPlugin>"
            ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        )
    else()
        set_tests_properties(adqt-image-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()

    add_executable(adqt-select-tests packages/ant_design_qt/tests/select_tests.cpp)
    set_target_properties(adqt-select-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-select-tests PRIVATE adqt::widgets Qt6::Test)
    get_target_property(_adqt_offscreen_qt_core_type Qt6::Core TYPE)
    if(_adqt_offscreen_qt_core_type STREQUAL "STATIC_LIBRARY" AND TARGET Qt6::QOffscreenIntegrationPlugin)
        target_link_libraries(adqt-select-tests PRIVATE Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-select-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-select-tests COMMAND adqt-select-tests)
    add_test(NAME adqt-select-compact-height-tests
        COMMAND adqt-select-tests compactControlHeightTokenSurvivesSelectionThemeAndStyleRefresh
            controlHeightTokenSurvivesVisualRefreshAndScaling
            controlScaleAppliesToContentAndSurvivesStyleRefresh)
    add_test(NAME adqt-select-toolbar-input-tests
        COMMAND adqt-select-tests selectorShellClickConsumesPressAndIgnoresHiddenClearGeometry
            popupCanBeDestroyedBeforeItsSelectDuringHostTeardown)
    set_tests_properties(adqt-select-compact-height-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    set_tests_properties(adqt-select-toolbar-input-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    set_tests_properties(adqt-select-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(adqt-spin-tests packages/ant_design_qt/tests/tst_spin.cpp)
    set_target_properties(adqt-spin-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-spin-tests PRIVATE adqt::widgets Qt6::Test)
    if(_adqt_offscreen_qt_core_type STREQUAL "STATIC_LIBRARY" AND TARGET Qt6::QOffscreenIntegrationPlugin)
        target_link_libraries(adqt-spin-tests PRIVATE Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-spin-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-spin-tests COMMAND adqt-spin-tests)
    set_tests_properties(adqt-spin-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(adqt-progress-tests packages/ant_design_qt/tests/progress_tests.cpp)
    target_link_libraries(adqt-progress-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-progress-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-progress-tests COMMAND adqt-progress-tests)
    set_tests_properties(adqt-progress-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

    add_executable(adqt-result-tests packages/ant_design_qt/tests/result_tests.cpp)
    target_link_libraries(adqt-result-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-result-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-result-tests COMMAND adqt-result-tests)
    set_tests_properties(adqt-result-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

    add_executable(adqt-result-demo-tests tests/result_demo_tests.cpp
        examples/theme-demo/result_docs_page.cpp examples/theme-demo/result_docs_page.h
        examples/theme-demo/icon_theme_adapter.cpp)
    target_include_directories(adqt-result-demo-tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/theme-demo")
    target_link_libraries(adqt-result-demo-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-result-demo-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-result-demo-tests COMMAND adqt-result-demo-tests)
    set_tests_properties(adqt-result-demo-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

    add_executable(adqt-progress-demo-tests tests/progress_demo_tests.cpp
        examples/theme-demo/progress_docs_page.cpp examples/theme-demo/progress_docs_page.h)
    target_include_directories(adqt-progress-demo-tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/theme-demo")
    target_link_libraries(adqt-progress-demo-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-progress-demo-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-progress-demo-tests COMMAND adqt-progress-demo-tests)
    set_tests_properties(adqt-progress-demo-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

    add_executable(adqt-message-clipping-tests packages/ant_design_qt/tests/message_clipping_tests.cpp)
    set_target_properties(adqt-message-clipping-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-message-clipping-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-message-clipping-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-message-clipping-tests COMMAND adqt-message-clipping-tests)
    set_tests_properties(adqt-message-clipping-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/message_screens.json" CONTENT [=[
{"windowFrameMargins":false,"screens":[
  {"name":"right","x":0,"y":0,"width":1600,"height":1000},
  {"name":"left","x":-1280,"y":0,"width":1280,"height":800}
]}
]=])
    add_test(NAME adqt-message-cursor-screen-tests COMMAND adqt-message-clipping-tests
        desktopNoticesFollowTheCursorBetweenScreens -platform offscreen:configfile=message_screens.json)
    set_tests_properties(adqt-message-cursor-screen-tests PROPERTIES LABELS "unit" TIMEOUT 30)

    add_executable(adqt-notification-tests packages/ant_design_qt/tests/tst_notification.cpp)
    target_link_libraries(adqt-notification-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-notification-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-notification-tests COMMAND adqt-notification-tests)
    set_tests_properties(adqt-notification-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

    add_executable(adqt-pagination-tests packages/ant_design_qt/tests/tst_pagination.cpp)
    set_target_properties(adqt-pagination-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-pagination-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-pagination-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-pagination-tests COMMAND adqt-pagination-tests)
    set_tests_properties(adqt-pagination-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(adqt-tabs-tests packages/ant_design_qt/tests/tst_tabs.cpp)
    set_target_properties(adqt-tabs-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-tabs-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-tabs-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-tabs-tests COMMAND adqt-tabs-tests)
    set_tests_properties(adqt-tabs-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(adqt-slider-tests packages/ant_design_qt/tests/slider_tests.cpp)
    set_target_properties(adqt-slider-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-slider-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-slider-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-slider-tests COMMAND adqt-slider-tests)
    set_tests_properties(adqt-slider-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

    add_executable(adqt-modal-window-tests packages/ant_design_qt/tests/tst_modal_window.cpp)
    if(APPLE)
        set_source_files_properties(packages/ant_design_qt/tests/tst_modal_window.cpp
            PROPERTIES LANGUAGE OBJCXX)
        target_link_libraries(adqt-modal-window-tests PRIVATE
            "-framework AppKit" "-framework CoreGraphics")
    endif()
    set_target_properties(adqt-modal-window-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-modal-window-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-modal-window-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-modal-window-tests COMMAND adqt-modal-window-tests)
    if(WIN32)
        target_link_libraries(adqt-modal-window-tests PRIVATE Qt6::GuiPrivate)
        set_tests_properties(adqt-modal-window-tests PROPERTIES
            ENVIRONMENT
                "QT_QPA_PLATFORM=windows;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QWindowsIntegrationPlugin>"
            ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        )
    else()
        set_tests_properties(adqt-modal-window-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()

    if(APPLE)
        add_test(NAME adqt-modal-window-native-tests
            COMMAND adqt-modal-window-tests -platform cocoa)
        set_tests_properties(adqt-modal-window-native-tests PROPERTIES
            LABELS "interactive;macos" RUN_SERIAL TRUE TIMEOUT 60)
    endif()

    add_executable(adqt-modal-popup-interaction-tests
        packages/ant_design_qt/tests/modal_popup_interaction_tests.cpp)
    target_link_libraries(adqt-modal-popup-interaction-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-modal-popup-interaction-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-modal-popup-interaction-tests
        COMMAND adqt-modal-popup-interaction-tests -platform offscreen)
    set_tests_properties(adqt-modal-popup-interaction-tests PROPERTIES LABELS "unit" TIMEOUT 30)

    add_executable(adqt-segmented-tests packages/ant_design_qt/tests/tst_segmented.cpp)
    set_target_properties(adqt-segmented-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-segmented-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-segmented-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-segmented-tests COMMAND adqt-segmented-tests)
    set_tests_properties(adqt-segmented-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_test(NAME adqt-segmented-lifetime-tests COMMAND adqt-segmented-tests
        activationSurvivesOptionMutation activationSurvivesOwnerDeletion
        optionMutationSurvivesOwnerDeletion -platform offscreen)
    set_tests_properties(adqt-segmented-lifetime-tests PROPERTIES LABELS "unit" TIMEOUT 60)

    add_executable(adqt-scroll-area-tests packages/ant_design_qt/tests/tst_scroll_area.cpp)
    set_target_properties(adqt-scroll-area-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-scroll-area-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-scroll-area-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-scroll-area-tests COMMAND adqt-scroll-area-tests)
    set_tests_properties(adqt-scroll-area-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(adqt-timing-hub-tests tests/timing_hub_tests.cpp)
    target_link_libraries(adqt-timing-hub-tests PRIVATE adqt::widgets Qt6::Widgets)
    add_test(NAME adqt-timing-hub-tests COMMAND adqt-timing-hub-tests)
    set_tests_properties(adqt-timing-hub-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(adqt-qt-tool-popup-tests
        packages/ant_design_qt/tests/qt_tool_popup_tests.cpp)
    if(APPLE)
        target_sources(adqt-qt-tool-popup-tests PRIVATE
            ../cmake/test-support/macos_native_input.mm)
        target_link_libraries(adqt-qt-tool-popup-tests PRIVATE "-framework AppKit")
        target_include_directories(adqt-qt-tool-popup-tests PRIVATE ../cmake/test-support)
        add_test(NAME adqt-popup-input-native-tests
            COMMAND adqt-qt-tool-popup-tests popupShadowDoesNotCoverUnderlyingWindow -platform cocoa)
        set_tests_properties(adqt-popup-input-native-tests PROPERTIES LABELS "interactive" RUN_SERIAL TRUE)
    endif()
    set_target_properties(adqt-qt-tool-popup-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-qt-tool-popup-tests PRIVATE adqt::widgets Qt6::Test)
    get_target_property(adqt_qt_core_type Qt6::Core TYPE)
    if(TARGET Qt6::QOffscreenIntegrationPlugin AND adqt_qt_core_type STREQUAL "STATIC_LIBRARY")
        target_link_libraries(adqt-qt-tool-popup-tests PRIVATE Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-qt-tool-popup-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-popup-input-shape-tests
        COMMAND adqt-qt-tool-popup-tests popupHoverShapeTracksPaintedSurface
                popupSurfacePreservesAntialiasedEdges
                customButtonHitAreaIgnoresNativeBevel -platform offscreen)
    add_test(NAME adqt-select-popup-lifetime-tests
        COMMAND adqt-qt-tool-popup-tests selectSurvivesPopupContainerDestructionOrder
                releaseSelectResourcesBetweenSessions
                selectCurrentRowChangeCanReleaseSurface
                selectPaletteChangeCanReleaseSurface
                selectPopupFactoryCanReleaseSurface
                selectPopupContentEventsCanReleaseSurface
                selectEmptyContentEventsCanReleaseSurface
                -platform offscreen)
    add_test(NAME adqt-date-picker-popup-lifetime-tests
        COMMAND adqt-qt-tool-popup-tests --date-picker-popup-lifetime-only -platform offscreen)
    set_tests_properties(adqt-date-picker-popup-lifetime-tests PROPERTIES LABELS "unit" TIMEOUT 60)
    add_test(NAME adqt-tooltip-hover-lifecycle-tests
        COMMAND adqt-qt-tool-popup-tests unrelatedLeaveDoesNotDismissTooltip
                toolbarTooltipKeepsShapeWhenShortcutChanges openTooltipFollowsToolbarStyle
                closedTooltipFollowsToolbarStyle toolbarTooltipFollowsNestedPopups
                toolbarTooltipFollowsReparentedTrigger toolbarTooltipFollowsSelect
                menuTooltipFollowsAction menuTooltipFollowsTranslationAndLayout
                pendingMenuTooltipFollowsAction
                shortcutTooltipAdaptsToWidth longShortcutBadgePreservesKeys
                tooltipGroupsHaveIndependentHoverCycles
                itemTooltipFollowsViewportRegion visibleTooltipReparentsPopupInteraction
                warmGroupReusesTooltipSurface guardedHoverWaitsForVisibleTooltip
                guardedPopupTooltipExpiresAfterApproval guardedTooltipsCancelBeforeApproval
                guardedExplicitTooltipKeepsRequestedText guardedTooltipCancelsOnClipping
                rejectedLayoutPreservesReplacementTooltip
                guardedTooltipSurfaceStaysWithinScope guardedTooltipSurvivesNativeReplacement
                tooltipAccessibilityReflectsSurfaceVisibility
                liveTooltipContentTracksPresentationChanges rejectedGroupTooltipReleasesAnchor
                resetGroupIgnoresDelayedHelpEvent reenteredTriggerKeepsTooltipOnlyForPopupFocus
                popupTriggerTooltipsRequireOptIn groupedTriggerTooltipFollowsPopoverPlacement
                popupOptionTooltipsRemainVisible warmTooltipSurvivesGroupPopoverOpening
                hoveringFromTooltipToAdjacentPopoverOpensPopover
                pendingTooltipSurvivesGroupRouteRegistration -platform offscreen)
    set_tests_properties(adqt-tooltip-hover-lifecycle-tests PROPERTIES
        LABELS "unit" SNOW_TEST_CROSS_PLATFORM TRUE)
    add_test(NAME adqt-popup-hover-recovery-tests
        COMMAND adqt-qt-tool-popup-tests siblingPopoversReopenAfterOverdueHoverTasks
                siblingPopoversReopenAfterScopeRecreation -platform offscreen)
    set_tests_properties(adqt-popup-hover-recovery-tests PROPERTIES LABELS "unit")
    add_test(NAME adqt-popover-content-lifecycle-tests
        COMMAND adqt-qt-tool-popup-tests retainedFactoryContentIsLazyAndOwnerBound
                popoverSurvivesExternalSurfaceDestruction
                popoverFactoryAllowsOwnerDeletion popoverShowGuardAllowsOwnerDeletion
                popoverVisibilityObserverAllowsOwnerDeletion
                popoverShowEventAllowsOwnerDeletion
                popoverPropertyObserversAllowOwnerDeletion
                recreateFactoryContentIsReleasedAfterHide
                releasePopoverResourcesBetweenSessions
                popoverContentReparentingCanDeleteOwnerDuringRelease
                popoverFactoryContentEventsCanReleaseSurface
                colorPickerCanSetValueAfterCancelingPopup
                directContentRemainsCompatibleWithFactoryApi
                colorPickerPrewarmCanBeDisabled -platform offscreen)
    set_tests_properties(adqt-popover-content-lifecycle-tests PROPERTIES LABELS "unit")
    add_test(NAME adqt-popover-opening-lifecycle-tests
        COMMAND adqt-qt-tool-popup-tests popoverOpeningPrecedesSurfaceVisibility
                popoverOpeningObserverAllowsOwnerDeletion -platform offscreen)
    set_tests_properties(adqt-popover-opening-lifecycle-tests PROPERTIES LABELS "unit")
    add_test(NAME adqt-popup-delegate-destruction-tests
        COMMAND adqt-qt-tool-popup-tests popoverDestructionAllowsUiEvents
                datePickerDestructionAllowsUiEvents
                datePickerPopupReplacementAllowsOwnerDeletion
                tooltipDestructionAllowsUiEvents -platform offscreen)
    set_tests_properties(adqt-popup-delegate-destruction-tests PROPERTIES LABELS "unit" TIMEOUT 30)
    foreach(_adqt_audio_ui_test IN ITEMS slider-meter popover-surface-guard popup-interaction-activity)
        string(REPLACE "-" "_" _adqt_audio_ui_source "${_adqt_audio_ui_test}")
        add_executable(adqt-${_adqt_audio_ui_test}-tests tests/${_adqt_audio_ui_source}_tests.cpp)
        target_link_libraries(adqt-${_adqt_audio_ui_test}-tests PRIVATE adqt::widgets Qt6::Test)
        if(TARGET Qt6::QOffscreenIntegrationPlugin AND adqt_qt_core_type STREQUAL "STATIC_LIBRARY")
            target_link_libraries(adqt-${_adqt_audio_ui_test}-tests PRIVATE Qt6::QOffscreenIntegrationPlugin)
            qt_import_plugins(adqt-${_adqt_audio_ui_test}-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
        endif()
        add_test(NAME adqt-${_adqt_audio_ui_test}-tests COMMAND adqt-${_adqt_audio_ui_test}-tests)
        set_tests_properties(adqt-${_adqt_audio_ui_test}-tests PROPERTIES
            LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endforeach()
    add_executable(adqt-popup-hover-geometry-tests tests/popup_hover_geometry_tests.cpp)
    add_executable(adqt-pointer-hover-tests tests/pointer_hover_tests.cpp)
    target_link_libraries(adqt-pointer-hover-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin AND adqt_qt_core_type STREQUAL "STATIC_LIBRARY")
        target_link_libraries(adqt-pointer-hover-tests PRIVATE Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-pointer-hover-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-pointer-hover-tests COMMAND adqt-pointer-hover-tests)
    set_tests_properties(adqt-pointer-hover-tests PROPERTIES LABELS "unit")
    target_link_libraries(adqt-popup-hover-geometry-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin AND adqt_qt_core_type STREQUAL "STATIC_LIBRARY")
        target_link_libraries(adqt-popup-hover-geometry-tests PRIVATE Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-popup-hover-geometry-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-popup-hover-geometry-tests COMMAND adqt-popup-hover-geometry-tests)
    add_test(NAME adqt-popup-relayout-tests COMMAND adqt-qt-tool-popup-tests
        stationaryPopoverStopsRelayout visiblePopoverRelayoutDoesNotRaise -platform offscreen)
    set_tests_properties(adqt-popup-relayout-tests PROPERTIES LABELS "unit")
    set_tests_properties(adqt-popup-hover-geometry-tests PROPERTIES LABELS "unit")
    add_test(NAME adqt-qt-tool-popup-tests COMMAND adqt-qt-tool-popup-tests)
    if(WIN32)
        set_tests_properties(adqt-qt-tool-popup-tests PROPERTIES
            # Native popup windows only settle reliably on an interactive
            # desktop; the popup logic itself is platform-neutral, so the
            # suite runs offscreen like its sibling recovery entry.
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        )
    else()
        set_tests_properties(adqt-qt-tool-popup-tests PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()

    add_executable(adqt-date-picker-performance-tests
        packages/ant_design_qt/tests/tst_date_picker_performance.cpp)
    set_target_properties(adqt-date-picker-performance-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-date-picker-performance-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-date-picker-performance-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-date-picker-performance-tests COMMAND adqt-date-picker-performance-tests)
    set_tests_properties(adqt-date-picker-performance-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(adqt-locale-manager-tests
        packages/ant_design_qt/tests/locale_manager_tests.cpp)
    target_link_libraries(adqt-locale-manager-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-locale-manager-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-locale-manager-tests COMMAND adqt-locale-manager-tests)
    set_tests_properties(adqt-locale-manager-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(adqt-background-opacity-tests
        tests/background_opacity_tests.cpp tests/auxiliary_background_opacity_tests.cpp
        tests/date_picker_background_opacity_tests.cpp)
    target_link_libraries(adqt-background-opacity-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-background-opacity-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-background-opacity-tests COMMAND adqt-background-opacity-tests)
    set_tests_properties(adqt-background-opacity-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(adqt-theme-typography-tests
        packages/ant_design_qt/tests/theme_typography_tests.cpp)
    target_link_libraries(adqt-theme-typography-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        # Qt imports static plugins; shared plugins are loaded at runtime.
        qt_import_plugins(adqt-theme-typography-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-theme-typography-tests COMMAND adqt-theme-typography-tests)
    set_tests_properties(adqt-theme-typography-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(adqt-registration-lifecycle-tests
        packages/ant_design_qt/tests/registration_lifecycle_tests.cpp)
    target_link_libraries(adqt-registration-lifecycle-tests PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-registration-lifecycle-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-registration-lifecycle-tests COMMAND adqt-registration-lifecycle-tests)
    set_tests_properties(adqt-registration-lifecycle-tests PROPERTIES
        LABELS "unit" ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    if(APPLE)
        add_executable(adqt-widget-surface-lifecycle-tests
            packages/ant_design_qt/tests/widget_surface_lifecycle_tests.mm)
        target_link_libraries(adqt-widget-surface-lifecycle-tests PRIVATE adqt::widgets
            Qt6::Widgets "-framework AppKit")
        add_test(NAME adqt-widget-surface-lifecycle-tests
            COMMAND adqt-widget-surface-lifecycle-tests -platform offscreen)
        add_test(NAME adqt-widget-surface-lifecycle-native-tests
            COMMAND adqt-widget-surface-lifecycle-tests -platform cocoa)
        set_tests_properties(adqt-widget-surface-lifecycle-tests PROPERTIES LABELS "unit;macos")
        set_tests_properties(adqt-widget-surface-lifecycle-native-tests PROPERTIES
            LABELS "unit;macos" RUN_SERIAL TRUE)
        add_executable(adqt-widget-accessibility-repair-tests
            packages/ant_design_qt/tests/widget_accessibility_repair_tests.mm)
        target_link_libraries(adqt-widget-accessibility-repair-tests PRIVATE adqt::widgets Qt6::Widgets)
        add_test(NAME adqt-widget-accessibility-repair-tests
            COMMAND adqt-widget-accessibility-repair-tests)
        set_tests_properties(adqt-widget-accessibility-repair-tests PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()

    add_executable(adqt-divider-tests packages/ant_design_qt/tests/tst_divider.cpp)
    set_target_properties(adqt-divider-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(adqt-divider-tests PRIVATE adqt::widgets Qt6::Test)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-divider-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-divider-tests COMMAND adqt-divider-tests)
    set_tests_properties(adqt-divider-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(ADQT_BUILD_BENCHMARKS)
    add_executable(adqt-interaction-overlay-benchmark
        tests/interaction_overlay_performance_benchmark.cpp)
    target_link_libraries(adqt-interaction-overlay-benchmark PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-interaction-overlay-benchmark INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-interaction-overlay-benchmark COMMAND adqt-interaction-overlay-benchmark
        CONFIGURATIONS Release)
    set_tests_properties(adqt-interaction-overlay-benchmark PROPERTIES
        LABELS "benchmark" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(adqt-context-menu-performance-benchmark
        tests/context_menu_performance_benchmark.cpp)
    target_link_libraries(adqt-context-menu-performance-benchmark PRIVATE adqt::widgets Qt6::Widgets)
    if(WIN32)
        target_link_libraries(adqt-context-menu-performance-benchmark PRIVATE psapi)
    endif()
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-context-menu-performance-benchmark INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-context-menu-performance-benchmark
        COMMAND adqt-context-menu-performance-benchmark)
    set_tests_properties(adqt-context-menu-performance-benchmark PROPERTIES
        LABELS "benchmark" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(adqt-progress-benchmark tests/progress_performance_benchmark.cpp)
    target_link_libraries(adqt-progress-benchmark PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-progress-benchmark INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-progress-benchmark COMMAND adqt-progress-benchmark)
    set_tests_properties(adqt-progress-benchmark PROPERTIES
        LABELS "benchmark" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(adqt-result-performance-benchmark tests/result_performance_benchmark.cpp)
    target_link_libraries(adqt-result-performance-benchmark PRIVATE adqt::widgets Qt6::Widgets)
    target_compile_definitions(adqt-result-performance-benchmark PRIVATE
        "$<$<CONFIG:Release>:ADQT_RESULT_BENCHMARK_RELEASE>")
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-result-performance-benchmark INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
    add_test(NAME adqt-result-performance-benchmark COMMAND adqt-result-performance-benchmark
        CONFIGURATIONS Release)
    set_tests_properties(adqt-result-performance-benchmark PROPERTIES
        LABELS "benchmark" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_executable(adqt-date-picker-perf tools/date-picker-perf/main.cpp)
    target_link_libraries(adqt-date-picker-perf PRIVATE adqt::widgets Qt6::Widgets)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        qt_import_plugins(adqt-date-picker-perf INCLUDE Qt6::QOffscreenIntegrationPlugin)
    endif()
endif()
