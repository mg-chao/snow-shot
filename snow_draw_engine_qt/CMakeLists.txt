cmake_minimum_required(VERSION 3.22)

project(snow_draw_engine_qt VERSION 0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(MSVC)
    add_compile_options(/Zc:__cplusplus /permissive-)
endif()
option(SNOW_DRAW_ENGINE_QT_BUILD_DEMO "Build the Snow Draw Engine Qt demo executable." ON)
option(SNOW_DRAW_ENGINE_QT_BUILD_TESTS "Build the Snow Draw Engine Qt test executables." ON)
option(SNOW_DRAW_ENGINE_QT_BUILD_BENCHMARKS "Build opt-in Snow Draw Engine Qt benchmarks." OFF)
option(SNOW_DRAW_ENGINE_QT_STRICT_COMPILE "Treat Snow Draw Engine Qt warnings as errors." ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../cmake")
include(RustStaticLibrary)
snow_configure_windows_architecture()
include(ProjectWarnings)
include(SnowPixelBuffer)
include(SnowQtOffscreenTest)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/SnowCanvasQtSources.cmake")
if(SNOW_DRAW_ENGINE_QT_STRICT_COMPILE)
    snow_enable_strict_warnings()
endif()
snow_enable_clang_tidy()

set(CMAKE_DISABLE_FIND_PACKAGE_WrapVulkanHeaders TRUE)
include(SnowQt)
snow_find_qt(COMPONENTS Widgets Svg)
if(DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
    set(OpenCV_DIR "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/opencv4" CACHE PATH "OpenCV package directory" FORCE)
endif()
find_package(OpenCV CONFIG REQUIRED COMPONENTS core imgproc)
include(SnowTestCliGuard)
include(SnowQtOffscreenTest)
qt_standard_project_setup()

if(NOT TARGET adqt::icons)
    set(SNOW_DRAW_ENGINE_ADQT_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/../ant_design_qt"
        CACHE PATH "Path to the ant_design_qt repository")
    if(NOT EXISTS "${SNOW_DRAW_ENGINE_ADQT_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "Unable to locate ant_design_qt relative to this project. Set SNOW_DRAW_ENGINE_ADQT_DIR for an external checkout.")
    endif()
    add_subdirectory("${SNOW_DRAW_ENGINE_ADQT_DIR}"
                     "${CMAKE_CURRENT_BINARY_DIR}/ant_design_qt")
endif()

if(NOT TARGET snow_draw_engine_c)
    snow_add_rust_static_library(snow_draw_engine_c
        PACKAGE snow-draw-engine-c
        MANIFEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_NAME snow_draw_engine_c
        STRIP_MSVC_DIRECTIVES
    )
endif()
target_include_directories(snow_draw_engine_c INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")

add_library(snow_canvas_image STATIC
    src/rendering/snow_canvas_image.cpp
    include/snow_draw_engine_qt/snow_canvas_image.h)
target_include_directories(snow_canvas_image PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(snow_canvas_image PUBLIC Qt6::Gui $<BUILD_INTERFACE:snow_pixel_buffer>)

qt_add_library(snow_draw_engine_qt_canvas STATIC
    ${SNOW_CANVAS_QT_SOURCES}
    src/icons/draw_engine_icons.cpp
    src/icons/draw_engine_icons.h
)

include(SnowSimd)
snow_configure_avx2_sources(
    src/rendering/snow_canvas_filter_avx2.cpp
    src/rendering/snow_canvas_pen_mask_avx2.cpp)

target_include_directories(snow_draw_engine_qt_canvas
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
)

target_link_libraries(snow_draw_engine_qt_canvas
    PUBLIC
        Qt6::Widgets
        $<BUILD_INTERFACE:snow_pixel_buffer>
    PRIVATE
        snow_canvas_image
        Qt6::Svg
        opencv_core
        opencv_imgproc
        adqt::icons
        adqt::theme
        snow_draw_engine_c
)
if(WIN32)
    target_link_libraries(snow_draw_engine_qt_canvas PRIVATE
        advapi32
        bcrypt
        ntdll
        shell32
        userenv
        ws2_32
    )
endif()
target_precompile_headers(snow_draw_engine_qt_canvas PRIVATE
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
snow_enable_unity_build(snow_draw_engine_qt_canvas)

if(SNOW_DRAW_ENGINE_QT_BUILD_DEMO)
    add_subdirectory(qt-demo)
endif()

if(SNOW_DRAW_ENGINE_QT_BUILD_BENCHMARKS)
    add_executable(snow-canvas-magnifier-benchmark tests/snow_canvas_magnifier_benchmark.cpp)
    target_include_directories(snow-canvas-magnifier-benchmark PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-magnifier-benchmark PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-magnifier-benchmark)
    add_executable(snow-canvas-image-memory-benchmark
        tests/snow_canvas_image_memory_benchmark.cpp)
    target_link_libraries(snow-canvas-image-memory-benchmark PRIVATE snow_canvas_image)
    if(WIN32)
        target_link_libraries(snow-canvas-image-memory-benchmark PRIVATE psapi)
    endif()
    add_executable(snow-canvas-eraser-benchmark tests/snow_canvas_eraser_benchmark.cpp)
    target_include_directories(snow-canvas-eraser-benchmark PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-eraser-benchmark PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-eraser-benchmark)
    add_executable(snow-canvas-reference-scene-benchmark
        tests/snow_canvas_reference_scene_benchmark.cpp
    )
    target_include_directories(snow-canvas-reference-scene-benchmark PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-reference-scene-benchmark PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-reference-scene-benchmark)

    add_executable(snow-canvas-stroke-filter-benchmark tests/snow_canvas_stroke_filter_benchmark.cpp)
    target_link_libraries(snow-canvas-stroke-filter-benchmark PRIVATE snow_draw_engine_qt_canvas)

    add_executable(snow-canvas-speech-bubble-benchmark tests/snow_canvas_speech_bubble_benchmark.cpp)
    target_include_directories(snow-canvas-speech-bubble-benchmark PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-speech-bubble-benchmark PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-speech-bubble-benchmark)

    add_executable(snow-canvas-outlined-text-benchmark tests/snow_canvas_outlined_text_benchmark.cpp)
    target_include_directories(snow-canvas-outlined-text-benchmark PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-outlined-text-benchmark PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-outlined-text-benchmark)

    add_executable(snow-canvas-arrow-text-benchmark tests/snow_canvas_arrow_text_benchmark.cpp)
    target_link_libraries(snow-canvas-arrow-text-benchmark PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-arrow-text-benchmark)

    add_executable(snow-canvas-distance-benchmark tests/snow_canvas_distance_benchmark.cpp)
    target_link_libraries(snow-canvas-distance-benchmark PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-distance-benchmark)

    add_executable(snow-canvas-bracket-benchmark tests/snow_canvas_bracket_benchmark.cpp)
    target_include_directories(snow-canvas-bracket-benchmark PRIVATE
        src/rendering crates/snow-draw-engine-c/include)
    target_link_libraries(snow-canvas-bracket-benchmark PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-bracket-benchmark)

    add_executable(snow-canvas-angle-benchmark tests/snow_canvas_angle_benchmark.cpp)
    target_link_libraries(snow-canvas-angle-benchmark PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-angle-benchmark)

    snow_add_rust_executable(snow-scene-order-benchmark
        PACKAGE snow-draw-engine-scene
        MANIFEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_NAME snow-scene-order-benchmark
    )
    add_executable(snow-canvas-smart-erase-benchmark
        tests/snow_canvas_smart_erase_benchmark.cpp)
    target_include_directories(snow-canvas-smart-erase-benchmark PRIVATE
        include
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../test-support"
    )
    target_link_libraries(snow-canvas-smart-erase-benchmark PRIVATE
        snow_draw_engine_qt_canvas opencv_core opencv_imgproc
    )
    if(WIN32)
        target_link_libraries(snow-canvas-smart-erase-benchmark PRIVATE psapi)
    endif()
    add_executable(snow-canvas-rectangle-benchmark
        tests/snow_canvas_rectangle_benchmark.cpp
    )
    target_include_directories(snow-canvas-rectangle-benchmark PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-rectangle-benchmark PRIVATE
        snow_draw_engine_qt_canvas
    )

    add_executable(snow-canvas-stroke-rendering-benchmark
        tests/snow_canvas_stroke_rendering_benchmark.cpp)
    target_include_directories(snow-canvas-stroke-rendering-benchmark PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-stroke-rendering-benchmark PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-stroke-rendering-benchmark)

    add_executable(snow-canvas-filter-benchmark
        tests/snow_canvas_filter_benchmark.cpp
    )
    target_include_directories(snow-canvas-filter-benchmark PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../test-support"
    )
    target_link_libraries(snow-canvas-filter-benchmark PRIVATE
        snow_draw_engine_qt_canvas
    )
    if(WIN32)
        target_link_libraries(snow-canvas-filter-benchmark PRIVATE psapi)
    endif()
    snow_shot_import_offscreen_platform(snow-canvas-filter-benchmark)

    add_executable(snow-canvas-pen-filter-pipeline-benchmark
        tests/snow_canvas_pen_filter_pipeline_benchmark.cpp
    )
    target_include_directories(snow-canvas-pen-filter-pipeline-benchmark PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-pen-filter-pipeline-benchmark PRIVATE
        snow_draw_engine_qt_canvas
    )

    add_executable(snow-canvas-pressure-brush-benchmark
        tests/snow_canvas_pressure_brush_benchmark.cpp)
    target_include_directories(snow-canvas-pressure-brush-benchmark PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-pressure-brush-benchmark PRIVATE snow_draw_engine_qt_canvas)
    target_compile_definitions(snow-canvas-pressure-brush-benchmark PRIVATE
        $<$<NOT:$<CONFIG:Release>>:SNOW_PRESSURE_BENCHMARK_NOT_RELEASE>)
    if(WIN32)
        target_link_libraries(snow-canvas-pressure-brush-benchmark PRIVATE psapi)
    endif()
    snow_shot_import_offscreen_platform(snow-canvas-pressure-brush-benchmark)

    add_executable(snow-canvas-watermark-benchmark
        tests/snow_canvas_watermark_benchmark.cpp
    )
    target_include_directories(snow-canvas-watermark-benchmark PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-watermark-benchmark PRIVATE
        snow_draw_engine_qt_canvas
    )

    add_executable(snow-canvas-spotlight-benchmark
        tests/snow_canvas_spotlight_benchmark.cpp
    )
    target_include_directories(snow-canvas-spotlight-benchmark PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-spotlight-benchmark PRIVATE
        snow_draw_engine_qt_canvas
    )
endif()

if(SNOW_DRAW_ENGINE_QT_BUILD_TESTS)
    enable_testing()
    add_executable(snow-canvas-abi-layout-tests tests/snow_canvas_abi_layout_tests.cpp)
    target_include_directories(snow-canvas-abi-layout-tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    set_target_properties(snow-canvas-abi-layout-tests PROPERTIES
        AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
    add_test(NAME snow-canvas-abi-layout-tests COMMAND snow-canvas-abi-layout-tests)
    set_tests_properties(snow-canvas-abi-layout-tests PROPERTIES LABELS "unit" TIMEOUT 30)

    add_executable(snow-canvas-snapping-tests tests/snow_canvas_snapping_tests.cpp)
    target_include_directories(snow-canvas-snapping-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-snapping-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-snapping-tests)
    add_test(NAME snow-canvas-snapping-tests COMMAND snow-canvas-snapping-tests -platform offscreen)
    set_tests_properties(snow-canvas-snapping-tests PROPERTIES LABELS "unit" TIMEOUT 60)
    add_executable(snow-canvas-pressure-mask-tests tests/snow_canvas_pressure_mask_tests.cpp)
    target_include_directories(snow-canvas-pressure-mask-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-pressure-mask-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-pressure-mask-tests)
    add_test(NAME snow-canvas-pressure-mask-tests COMMAND snow-canvas-pressure-mask-tests)
    snow_shot_offscreen_qpa_environment(_snow_canvas_pressure_mask_qpa_environment)
    set_tests_properties(snow-canvas-pressure-mask-tests PROPERTIES
        LABELS "unit" TIMEOUT 60
        ENVIRONMENT "${_snow_canvas_pressure_mask_qpa_environment}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    if(MSVC AND WIN32)
        # Compile the production atlas independently so unrelated renderer TLS
        # initializers cannot obscure its behavior before CRT startup.
        add_executable(snow-canvas-pressure-mask-startup-tests
            tests/snow_canvas_pressure_mask_startup_tests.cpp
            ../test-support/windows_early_tls.cpp
            src/rendering/snow_canvas_pressure_mask_atlas.cpp)
        target_include_directories(snow-canvas-pressure-mask-startup-tests PRIVATE
            ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
            "${CMAKE_CURRENT_SOURCE_DIR}/../test-support"
            "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
        target_link_libraries(snow-canvas-pressure-mask-startup-tests PRIVATE Qt6::Widgets)
        add_test(NAME snow-canvas-pressure-mask-startup-tests
            COMMAND snow-canvas-pressure-mask-startup-tests)
        set_tests_properties(snow-canvas-pressure-mask-startup-tests PROPERTIES
            LABELS "unit;windows" TIMEOUT 30
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        add_executable(snow-canvas-watermark-startup-tests
            tests/snow_canvas_watermark_startup_tests.cpp
            ../test-support/windows_early_tls.cpp)
        target_include_directories(snow-canvas-watermark-startup-tests PRIVATE
            ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
            "${CMAKE_CURRENT_SOURCE_DIR}/../test-support"
            "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
        target_link_libraries(snow-canvas-watermark-startup-tests PRIVATE snow_draw_engine_qt_canvas)
        add_test(NAME snow-canvas-watermark-startup-tests COMMAND snow-canvas-watermark-startup-tests)
        set_tests_properties(snow-canvas-watermark-startup-tests PROPERTIES
            LABELS "unit;windows" TIMEOUT 30
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_executable(snow-canvas-pressure-brush-render-tests
        tests/snow_canvas_pressure_brush_render_tests.cpp)
    target_include_directories(snow-canvas-pressure-brush-render-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-pressure-brush-render-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-pressure-brush-render-tests)
    add_test(NAME snow-canvas-pressure-brush-render-tests
        COMMAND snow-canvas-pressure-brush-render-tests -platform offscreen)
    snow_shot_offscreen_qpa_environment(_snow_canvas_pressure_qpa_environment)
    set_tests_properties(snow-canvas-pressure-brush-render-tests PROPERTIES
        LABELS "unit" TIMEOUT 60
        ENVIRONMENT "${_snow_canvas_pressure_qpa_environment}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_executable(snow-canvas-tablet-input-tests tests/snow_canvas_tablet_input_tests.cpp)
    target_include_directories(snow-canvas-tablet-input-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-tablet-input-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-tablet-input-tests)
    add_test(NAME snow-canvas-tablet-input-tests COMMAND snow-canvas-tablet-input-tests)
    snow_shot_offscreen_qpa_environment(_snow_canvas_tablet_qpa_environment)
    set_tests_properties(snow-canvas-tablet-input-tests PROPERTIES
        ENVIRONMENT "${_snow_canvas_tablet_qpa_environment}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "unit" TIMEOUT 30)
    add_executable(snow-canvas-lifetime-tests tests/snow_canvas_lifetime_tests.cpp)
    target_include_directories(snow-canvas-lifetime-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-lifetime-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-lifetime-tests)
    add_test(NAME snow-canvas-lifetime-tests COMMAND snow-canvas-lifetime-tests)
    snow_shot_offscreen_qpa_environment(_snow_canvas_lifetime_qpa_environment)
    set_tests_properties(snow-canvas-lifetime-tests PROPERTIES
        LABELS "unit" TIMEOUT 60
        ENVIRONMENT "${_snow_canvas_lifetime_qpa_environment}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_executable(snow-canvas-rounded-diamond-tests tests/snow_canvas_rounded_diamond_tests.cpp)
    target_include_directories(snow-canvas-rounded-diamond-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-rounded-diamond-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-rounded-diamond-tests)
    add_test(NAME snow-canvas-rounded-diamond-tests COMMAND snow-canvas-rounded-diamond-tests)
    snow_shot_offscreen_qpa_environment(_snow_canvas_diamond_qpa_environment)
    set_tests_properties(snow-canvas-rounded-diamond-tests PROPERTIES
        LABELS "unit" TIMEOUT 60
        ENVIRONMENT "${_snow_canvas_diamond_qpa_environment}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_executable(snow-canvas-magnifier-render-tests tests/snow_canvas_magnifier_render_tests.cpp)
    target_include_directories(snow-canvas-magnifier-render-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-magnifier-render-tests PRIVATE
        snow_draw_engine_qt_canvas snow_test_cli_guard_qt)
    snow_shot_import_offscreen_platform(snow-canvas-magnifier-render-tests)
    add_test(NAME snow-canvas-magnifier-render-tests COMMAND snow-canvas-magnifier-render-tests)
    add_test(NAME snow-canvas-magnifier-sampling-tests
        COMMAND snow-canvas-magnifier-render-tests --sampling-only)
    add_test(NAME snow-canvas-selection-guide-tests
        COMMAND snow-canvas-magnifier-render-tests --selection-guides-only)
    add_test(NAME snow-canvas-magnifier-damage-tests
        COMMAND snow-canvas-magnifier-render-tests --gradient-damage-only)
    snow_shot_offscreen_qpa_environment(_snow_canvas_magnifier_qpa_environment)
    set_tests_properties(snow-canvas-magnifier-render-tests snow-canvas-magnifier-damage-tests
        snow-canvas-magnifier-sampling-tests snow-canvas-selection-guide-tests PROPERTIES
        LABELS "unit" TIMEOUT 60
        ENVIRONMENT "${_snow_canvas_magnifier_qpa_environment}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_executable(snow-canvas-magnifier-interaction-tests
        tests/snow_canvas_magnifier_interaction_tests.cpp)
    target_link_libraries(snow-canvas-magnifier-interaction-tests PRIVATE
        snow_draw_engine_qt_canvas snow_test_cli_guard_qt)
    snow_shot_import_offscreen_platform(snow-canvas-magnifier-interaction-tests)
    add_test(NAME snow-canvas-magnifier-interaction-tests
        COMMAND snow-canvas-magnifier-interaction-tests)
    set_tests_properties(snow-canvas-magnifier-interaction-tests PROPERTIES
        LABELS "unit" TIMEOUT 60
        ENVIRONMENT "${_snow_canvas_magnifier_qpa_environment}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_executable(snow-canvas-image-tests tests/snow_canvas_image_tests.cpp)
    target_link_libraries(snow-canvas-image-tests PRIVATE snow_canvas_image snow_pixel_buffer)
    add_test(NAME snow-canvas-image-tests COMMAND snow-canvas-image-tests)
    set_tests_properties(snow-canvas-image-tests PROPERTIES LABELS "unit" TIMEOUT 30)
    # Test binaries must report failures as stderr output plus a non-zero
    # exit code instead of blocking on modal dialogs.
    snow_link_test_cli_guard(qt)

    add_executable(snow-canvas-path-geometry-tests tests/snow_canvas_path_geometry_tests.cpp)
    target_link_libraries(snow-canvas-path-geometry-tests PRIVATE snow_draw_engine_qt_canvas)
    add_test(NAME snow-canvas-path-geometry-tests COMMAND snow-canvas-path-geometry-tests)
    set_tests_properties(snow-canvas-path-geometry-tests PROPERTIES LABELS "unit" TIMEOUT 30)

    add_executable(snow-canvas-stroke-rendering-tests tests/snow_canvas_stroke_rendering_tests.cpp)
    target_include_directories(snow-canvas-stroke-rendering-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-stroke-rendering-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-stroke-rendering-tests)
    add_test(NAME snow-canvas-stroke-rendering-tests
        COMMAND snow-canvas-stroke-rendering-tests -platform offscreen)
    set_tests_properties(snow-canvas-stroke-rendering-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen" LABELS "unit" TIMEOUT 120)

    add_executable(snow-canvas-fill-render-tests tests/snow_canvas_fill_render_tests.cpp)
    target_include_directories(snow-canvas-fill-render-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-fill-render-tests PRIVATE snow_draw_engine_qt_canvas)
    qt_import_plugins(snow-canvas-fill-render-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    add_test(NAME snow-canvas-fill-render-tests COMMAND snow-canvas-fill-render-tests)
    set_tests_properties(snow-canvas-fill-render-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        LABELS "unit"
    )

    add_executable(snow-canvas-automatic-selection-tests tests/snow_canvas_automatic_selection_tests.cpp)
    target_link_libraries(snow-canvas-automatic-selection-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-automatic-selection-tests)
    add_test(NAME snow-canvas-automatic-selection-tests COMMAND snow-canvas-automatic-selection-tests -platform offscreen)
    set_tests_properties(snow-canvas-automatic-selection-tests PROPERTIES LABELS "unit" TIMEOUT 60)
    add_test(NAME snow-canvas-text-dismiss-tests
        COMMAND snow-canvas-automatic-selection-tests --text-dismiss-only -platform offscreen)
    set_tests_properties(snow-canvas-text-dismiss-tests PROPERTIES LABELS "unit" TIMEOUT 60)

    add_executable(snow-canvas-quick-selection-tests tests/snow_canvas_quick_selection_tests.cpp)
    target_link_libraries(snow-canvas-quick-selection-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-quick-selection-tests)
    add_test(NAME snow-canvas-quick-selection-tests COMMAND snow-canvas-quick-selection-tests -platform offscreen)
    set_tests_properties(snow-canvas-quick-selection-tests PROPERTIES LABELS "unit" TIMEOUT 60)

    add_executable(snow-canvas-text-draft-tests
        tests/snow_canvas_text_draft_tests.cpp
    )
    target_include_directories(snow-canvas-text-draft-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/qt-demo"
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-text-draft-tests PRIVATE
        snow_draw_engine_qt_canvas
    )
    qt_import_plugins(snow-canvas-text-draft-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    add_test(NAME snow-canvas-text-draft-tests COMMAND snow-canvas-text-draft-tests)
    add_test(NAME snow-canvas-watermark-tests
        COMMAND snow-canvas-text-draft-tests --watermark-only -platform offscreen)
    set_tests_properties(snow-canvas-watermark-tests PROPERTIES LABELS "unit" TIMEOUT 60)
    add_test(NAME snow-canvas-serial-number-render-tests
        COMMAND snow-canvas-text-draft-tests --serial-number-only -platform offscreen)
    set_tests_properties(snow-canvas-serial-number-render-tests PROPERTIES LABELS "unit" TIMEOUT 60)
    add_test(NAME snow-canvas-text-render-cache-tests
        COMMAND snow-canvas-text-draft-tests --text-render-cache-only -platform offscreen)
    set_tests_properties(snow-canvas-text-render-cache-tests PROPERTIES LABELS "unit" TIMEOUT 60)
    add_test(NAME snow-canvas-text-wrap-tests
        COMMAND snow-canvas-text-draft-tests --text-wrap-only -platform offscreen)
    set_tests_properties(snow-canvas-text-wrap-tests PROPERTIES LABELS "unit" TIMEOUT 60)

    set_tests_properties(snow-canvas-text-draft-tests snow-canvas-text-render-cache-tests
        snow-canvas-watermark-tests
        snow-canvas-text-wrap-tests PROPERTIES
        ENVIRONMENT
            "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QOffscreenIntegrationPlugin>"
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
    )

    add_test(NAME snow-canvas-text-delete-input-tests
        COMMAND snow-canvas-text-draft-tests --delete-text-only -platform offscreen)
    set_tests_properties(snow-canvas-text-delete-input-tests PROPERTIES LABELS unit TIMEOUT 30)

    add_test(NAME snow-canvas-text-input-tests
        COMMAND snow-canvas-text-draft-tests --text-input-only -platform offscreen)
    set_tests_properties(snow-canvas-text-input-tests PROPERTIES LABELS unit TIMEOUT 30)

    add_test(NAME snow-canvas-text-export-tests
        COMMAND snow-canvas-text-draft-tests --text-export-only -platform offscreen)
    set_tests_properties(snow-canvas-text-export-tests PROPERTIES LABELS unit TIMEOUT 60)

    add_executable(snow-canvas-outlined-text-tests tests/snow_canvas_outlined_text_tests.cpp)
    target_include_directories(snow-canvas-outlined-text-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-outlined-text-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-outlined-text-tests)
    add_test(NAME snow-canvas-outlined-text-tests COMMAND snow-canvas-outlined-text-tests -platform offscreen)
    set_tests_properties(snow-canvas-outlined-text-tests PROPERTIES LABELS unit TIMEOUT 60
        ENVIRONMENT "QT_QPA_FONTDIR=${CMAKE_CURRENT_SOURCE_DIR}/../test-support/fonts")
    if(WIN32)
        # The Windows raster engine also exercises destination-dependent LCD text blending.
        add_test(NAME snow-canvas-outlined-text-native-tests
            COMMAND snow-canvas-outlined-text-tests -platform windows)
        set_tests_properties(snow-canvas-outlined-text-native-tests PROPERTIES LABELS "unit;windows" TIMEOUT 60)
    endif()

    add_executable(snow-canvas-text-emphasis-tests tests/snow_canvas_text_emphasis_tests.cpp)
    target_include_directories(snow-canvas-text-emphasis-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-text-emphasis-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-text-emphasis-tests)
    add_test(NAME snow-canvas-text-emphasis-tests COMMAND snow-canvas-text-emphasis-tests -platform offscreen)
    set_tests_properties(snow-canvas-text-emphasis-tests PROPERTIES LABELS "unit" TIMEOUT 60)

    add_executable(snow-canvas-text-overlay-tests tests/snow_canvas_text_overlay_tests.cpp)
    target_include_directories(snow-canvas-text-overlay-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-text-overlay-tests PRIVATE snow_draw_engine_qt_canvas)
    qt_import_plugins(snow-canvas-text-overlay-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    add_test(NAME snow-canvas-text-overlay-tests COMMAND snow-canvas-text-overlay-tests)
    set_tests_properties(snow-canvas-text-overlay-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        LABELS "unit"
    )

    add_executable(snow-canvas-speech-bubble-tests tests/snow_canvas_speech_bubble_tests.cpp)
    target_include_directories(snow-canvas-speech-bubble-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-speech-bubble-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-speech-bubble-tests)
    add_test(NAME snow-canvas-speech-bubble-tests COMMAND snow-canvas-speech-bubble-tests -platform offscreen)
    set_tests_properties(snow-canvas-speech-bubble-tests PROPERTIES LABELS "unit" TIMEOUT 90)

    add_executable(snow-canvas-arrow-text-tests tests/snow_canvas_arrow_text_tests.cpp)
    target_include_directories(snow-canvas-arrow-text-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-arrow-text-tests PRIVATE snow_draw_engine_qt_canvas)
    qt_import_plugins(snow-canvas-arrow-text-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    add_test(NAME snow-canvas-arrow-text-tests COMMAND snow-canvas-arrow-text-tests)
    add_test(NAME snow-canvas-arrow-control-hover-tests
        COMMAND snow-canvas-arrow-text-tests --control-hover-only -platform offscreen)
    set_tests_properties(snow-canvas-arrow-control-hover-tests PROPERTIES LABELS unit TIMEOUT 60)
    add_test(NAME snow-canvas-arrow-outline-rendering-tests COMMAND snow-canvas-stroke-rendering-tests --arrow-outline-only -platform offscreen)
    set_tests_properties(snow-canvas-arrow-outline-rendering-tests PROPERTIES LABELS "unit" TIMEOUT 60 SNOW_TEST_CROSS_PLATFORM TRUE)
    add_test(NAME snow-canvas-arrow-outline-tests COMMAND snow-canvas-arrow-text-tests --arrow-outline-only -platform offscreen)
    set_tests_properties(snow-canvas-arrow-outline-tests PROPERTIES LABELS "unit" TIMEOUT 60 SNOW_TEST_CROSS_PLATFORM TRUE)
    add_test(NAME snow-canvas-text-delete-tests
        COMMAND snow-canvas-arrow-text-tests --delete-text-only -platform offscreen)
    set_tests_properties(snow-canvas-text-delete-tests PROPERTIES LABELS unit TIMEOUT 60)
    set_tests_properties(snow-canvas-arrow-text-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        LABELS "unit"
    )

    add_executable(snow-canvas-angle-tests tests/snow_canvas_angle_tests.cpp)
    target_include_directories(snow-canvas-angle-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-angle-tests PRIVATE snow_draw_engine_qt_canvas)
    qt_import_plugins(snow-canvas-angle-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    add_test(NAME snow-canvas-angle-tests COMMAND snow-canvas-angle-tests)
    set_tests_properties(snow-canvas-angle-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        LABELS "unit"
    )

    add_executable(snow-canvas-bracket-tests tests/snow_canvas_bracket_tests.cpp)
    target_include_directories(snow-canvas-bracket-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-bracket-tests PRIVATE snow_draw_engine_qt_canvas)
    qt_import_plugins(snow-canvas-bracket-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    add_test(NAME snow-canvas-bracket-tests COMMAND snow-canvas-bracket-tests)
    set_tests_properties(snow-canvas-bracket-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        LABELS "unit"
    )

    add_executable(snow-canvas-distance-tests tests/snow_canvas_distance_tests.cpp)
    target_include_directories(snow-canvas-distance-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-distance-tests PRIVATE snow_draw_engine_qt_canvas)
    qt_import_plugins(snow-canvas-distance-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    add_test(NAME snow-canvas-distance-tests COMMAND snow-canvas-distance-tests)
    set_tests_properties(snow-canvas-distance-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        LABELS "unit"
    )

    add_executable(snow-canvas-shape-text-tests tests/snow_canvas_shape_text_tests.cpp)
    target_include_directories(snow-canvas-shape-text-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-shape-text-tests PRIVATE snow_draw_engine_qt_canvas)
    qt_import_plugins(snow-canvas-shape-text-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    add_test(NAME snow-canvas-shape-text-tests COMMAND snow-canvas-shape-text-tests)
    add_test(NAME snow-canvas-shape-text-delete-tests
        COMMAND snow-canvas-shape-text-tests --delete-text-only -platform offscreen)
    set_tests_properties(snow-canvas-shape-text-delete-tests PROPERTIES LABELS unit TIMEOUT 30)
    set_tests_properties(snow-canvas-shape-text-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        LABELS "unit"
    )

    add_executable(snow-canvas-serial-number-cursor-tests tests/snow_canvas_serial_number_cursor_tests.cpp)
    target_include_directories(snow-canvas-serial-number-cursor-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-serial-number-cursor-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-serial-number-cursor-tests)
    add_test(NAME snow-canvas-serial-number-cursor-tests
        COMMAND snow-canvas-serial-number-cursor-tests -platform offscreen)
    set_tests_properties(snow-canvas-serial-number-cursor-tests PROPERTIES LABELS "unit" TIMEOUT 60)

    add_executable(snow-canvas-serial-number-drag-tests tests/snow_canvas_serial_number_drag_tests.cpp)
    target_include_directories(snow-canvas-serial-number-drag-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-serial-number-drag-tests PRIVATE snow_draw_engine_qt_canvas)
    qt_import_plugins(snow-canvas-serial-number-drag-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    add_test(NAME snow-canvas-serial-number-drag-tests COMMAND snow-canvas-serial-number-drag-tests)
    set_tests_properties(snow-canvas-serial-number-drag-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        LABELS "unit"
    )

    add_executable(snow-canvas-duplicate-drag-tests tests/snow_canvas_duplicate_drag_tests.cpp)
    target_include_directories(snow-canvas-duplicate-drag-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-duplicate-drag-tests PRIVATE snow_draw_engine_qt_canvas)
    qt_import_plugins(snow-canvas-duplicate-drag-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    add_test(NAME snow-canvas-duplicate-drag-tests COMMAND snow-canvas-duplicate-drag-tests)
    set_tests_properties(snow-canvas-duplicate-drag-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        LABELS "unit"
    )

    add_executable(snow-canvas-align-tests tests/snow_canvas_align_tests.cpp)
    target_include_directories(snow-canvas-align-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-align-tests PRIVATE snow_draw_engine_qt_canvas)
    qt_import_plugins(snow-canvas-align-tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
    add_test(NAME snow-canvas-align-tests COMMAND snow-canvas-align-tests)
    set_tests_properties(snow-canvas-align-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        LABELS "unit"
    )

    add_executable(snow-canvas-custom-renderer-tests
        tests/snow_canvas_custom_renderer_tests.cpp
    )
    target_include_directories(snow-canvas-custom-renderer-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-custom-renderer-tests PRIVATE
        snow_draw_engine_qt_canvas
        adqt::icons
        adqt::theme
        Qt6::Svg
    )
    add_test(
        NAME snow-canvas-custom-renderer-tests
        COMMAND snow-canvas-custom-renderer-tests
    )
    add_test(
        NAME snow-canvas-document-reset-tests
        COMMAND snow-canvas-custom-renderer-tests --document-reset-only
    )
    add_test(
        NAME snow-canvas-render-state-tests
        COMMAND snow-canvas-custom-renderer-tests --render-state-only
    )
    add_test(
        NAME snow-canvas-filter-creation-tests
        COMMAND snow-canvas-custom-renderer-tests --filter-creation-only
    )
    add_test(NAME snow-canvas-eraser-widget-tests
        COMMAND snow-canvas-custom-renderer-tests --eraser-only)
    add_test(NAME snow-canvas-free-draw-continuation-tests
        COMMAND snow-canvas-custom-renderer-tests --free-draw-continuation-only)
    set_tests_properties(snow-canvas-free-draw-continuation-tests PROPERTIES
        LABELS "unit" TIMEOUT 60)
    snow_shot_import_offscreen_platform(snow-canvas-custom-renderer-tests)
    snow_shot_offscreen_qpa_environment(_snow_canvas_reset_qpa_environment)
    add_test(NAME snow-canvas-serial-toolbar-icon-tests
        COMMAND snow-canvas-custom-renderer-tests --serial-toolbar-icons-only)
    add_test(NAME snow-canvas-serial-toolbar-interaction-tests
        COMMAND snow-canvas-custom-renderer-tests --serial-toolbar-interaction-only)
    set_tests_properties(snow-canvas-serial-toolbar-icon-tests
        snow-canvas-serial-toolbar-interaction-tests PROPERTIES
        LABELS "unit" TIMEOUT 30 SNOW_TEST_CROSS_PLATFORM TRUE)
    add_test(NAME snow-canvas-crosshair-factory-tests
        COMMAND snow-canvas-custom-renderer-tests --crosshair-factory-only)
    set_tests_properties(snow-canvas-crosshair-factory-tests PROPERTIES
        ENVIRONMENT "${_snow_canvas_reset_qpa_environment}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "unit" TIMEOUT 60)
    add_test(NAME snow-canvas-background-coverage-tests
        COMMAND snow-canvas-custom-renderer-tests --background-coverage-only)
    set_tests_properties(snow-canvas-background-coverage-tests PROPERTIES
        ENVIRONMENT "${_snow_canvas_reset_qpa_environment}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "unit" TIMEOUT 60)
    add_test(NAME snow-canvas-path-culling-tests
        COMMAND snow-canvas-custom-renderer-tests --path-culling-only)
    set_tests_properties(snow-canvas-path-culling-tests PROPERTIES
        ENVIRONMENT "${_snow_canvas_reset_qpa_environment}"
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "unit")
    set_tests_properties(snow-canvas-serial-toolbar-icon-tests
        snow-canvas-serial-toolbar-interaction-tests
        snow-canvas-document-reset-tests snow-canvas-render-state-tests
        snow-canvas-filter-creation-tests snow-canvas-eraser-widget-tests
        snow-canvas-free-draw-continuation-tests PROPERTIES
        ENVIRONMENT "${_snow_canvas_reset_qpa_environment}"
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
    )
    if(WIN32)
        set_tests_properties(snow-canvas-custom-renderer-tests PROPERTIES
            ENVIRONMENT
                "QT_QPA_PLATFORM=windows;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QWindowsIntegrationPlugin>"
            ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        )
    else()
        set_tests_properties(snow-canvas-custom-renderer-tests PROPERTIES
            ENVIRONMENT
                "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QOffscreenIntegrationPlugin>"
            ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        )
    endif()

    add_executable(snow-canvas-state-tests
        tests/snow_canvas_state_tests.cpp
    )
    target_include_directories(snow-canvas-state-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-state-tests PRIVATE
        snow_draw_engine_qt_canvas
    )
    add_test(NAME snow-canvas-state-tests COMMAND snow-canvas-state-tests)
    add_test(NAME snow-canvas-stroke-rendering-state-tests
        COMMAND snow-canvas-state-tests --stroke-rendering-only)
    set_tests_properties(snow-canvas-stroke-rendering-state-tests PROPERTIES LABELS "unit")

    add_executable(snow-canvas-filter-safety-tests
        tests/snow_canvas_filter_safety_tests.cpp
        src/rendering/snow_canvas_filter_avx2.cpp
        src/rendering/snow_canvas_filter_neon.cpp
        src/rendering/snow_canvas_render_diagnostics.cpp
    )
    target_link_libraries(snow-canvas-filter-safety-tests PRIVATE
        snow_canvas_image snow_pixel_buffer Qt6::Gui)
    add_test(NAME snow-canvas-filter-barrier-safety-tests
        COMMAND snow-canvas-filter-safety-tests barrier)
    add_test(NAME snow-canvas-filter-worker-expiry-tests
        COMMAND snow-canvas-filter-safety-tests worker-expiry)
    add_test(NAME snow-canvas-filter-cache-safety-tests
        COMMAND snow-canvas-filter-safety-tests cache)
    add_test(NAME snow-canvas-filter-caller-failure-safety-tests
        COMMAND snow-canvas-filter-safety-tests caller-failure)
    add_test(NAME snow-canvas-filter-worker-failure-safety-tests
        COMMAND snow-canvas-filter-safety-tests worker-failure)
    set_tests_properties(
        snow-canvas-filter-barrier-safety-tests snow-canvas-filter-worker-expiry-tests
        snow-canvas-filter-cache-safety-tests
        snow-canvas-filter-caller-failure-safety-tests
        snow-canvas-filter-worker-failure-safety-tests
        PROPERTIES TIMEOUT 30 LABELS unit
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
    )

    add_executable(snow-canvas-smart-erase-tests tests/snow_canvas_smart_erase_tests.cpp)
    target_include_directories(snow-canvas-smart-erase-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-smart-erase-tests PRIVATE
        snow_draw_engine_qt_canvas snow_canvas_image opencv_core opencv_imgproc)
    snow_shot_import_offscreen_platform(snow-canvas-smart-erase-tests)
    add_test(NAME snow-canvas-smart-erase-tests COMMAND snow-canvas-smart-erase-tests)
    set_tests_properties(snow-canvas-smart-erase-tests PROPERTIES TIMEOUT 90 LABELS unit
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:opencv_core>")

    add_executable(snow-canvas-smart-erase-quality-tests
        tests/snow_canvas_smart_erase_quality_tests.cpp)
    target_include_directories(snow-canvas-smart-erase-quality-tests PRIVATE
        include ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include")
    target_link_libraries(snow-canvas-smart-erase-quality-tests PRIVATE
        snow_draw_engine_qt_canvas)
    add_test(NAME snow-canvas-smart-erase-quality-tests COMMAND snow-canvas-smart-erase-quality-tests)
    set_tests_properties(snow-canvas-smart-erase-quality-tests PROPERTIES TIMEOUT 180 LABELS unit
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:opencv_core>")

    add_executable(snow-canvas-reference-scene-tests tests/snow_canvas_reference_scene_tests.cpp)
    target_include_directories(snow-canvas-reference-scene-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-reference-scene-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-reference-scene-tests)
    add_test(NAME snow-canvas-reference-scene-tests COMMAND snow-canvas-reference-scene-tests)
    set_tests_properties(snow-canvas-reference-scene-tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QOffscreenIntegrationPlugin>"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
    )

    add_executable(snow-canvas-eraser-render-tests tests/snow_canvas_eraser_render_tests.cpp)
    target_include_directories(snow-canvas-eraser-render-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-eraser-render-tests PRIVATE snow_draw_engine_qt_canvas)
    snow_shot_import_offscreen_platform(snow-canvas-eraser-render-tests)
    add_test(NAME snow-canvas-eraser-render-tests COMMAND snow-canvas-eraser-render-tests)
    snow_shot_offscreen_qpa_environment(_snow_canvas_eraser_qpa_environment)
    set_tests_properties(snow-canvas-eraser-render-tests PROPERTIES
        ENVIRONMENT "${_snow_canvas_eraser_qpa_environment}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
    )

    add_executable(snow-canvas-filter-render-tests
        tests/snow_canvas_filter_render_tests.cpp
    )
    target_include_directories(snow-canvas-filter-render-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-filter-render-tests PRIVATE
        snow_pixel_buffer snow_canvas_image
        snow_draw_engine_qt_canvas
    )
    snow_shot_import_offscreen_platform(snow-canvas-filter-render-tests)
    add_test(NAME snow-canvas-filter-render-tests COMMAND snow-canvas-filter-render-tests)
    add_test(NAME snow-canvas-filter-background-alpha-tests
        COMMAND snow-canvas-filter-render-tests --background-alpha-only)
    add_test(NAME snow-canvas-export-tests COMMAND snow-canvas-filter-render-tests --export-only)
    add_test(NAME snow-canvas-filter-simd-tests COMMAND snow-canvas-filter-render-tests --simd-only)
    add_test(NAME snow-canvas-serial-number-font-tests
        COMMAND snow-canvas-filter-render-tests --serial-number-font-only)
    add_test(NAME snow-canvas-retained-filter-paint-tests
        COMMAND snow-canvas-filter-render-tests --retained-filter-paint-only)
    add_test(NAME snow-canvas-sparse-filter-damage-tests
        COMMAND snow-canvas-filter-render-tests --sparse-filter-damage-only)
    add_test(NAME snow-canvas-rectangle-filter-outline-tests
        COMMAND snow-canvas-filter-render-tests --rectangle-filter-outline-only)
    set_tests_properties(
        snow-canvas-filter-render-tests snow-canvas-filter-background-alpha-tests
        snow-canvas-export-tests snow-canvas-filter-simd-tests snow-canvas-retained-filter-paint-tests
        snow-canvas-sparse-filter-damage-tests snow-canvas-serial-number-font-tests
        snow-canvas-rectangle-filter-outline-tests PROPERTIES
        ENVIRONMENT
            "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QOffscreenIntegrationPlugin>"
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
    )
    set_tests_properties(snow-canvas-sparse-filter-damage-tests PROPERTIES LABELS "unit")
    set_tests_properties(snow-canvas-serial-number-font-tests PROPERTIES LABELS "unit" TIMEOUT 60)

    add_executable(snow-canvas-spotlight-render-tests
        tests/snow_canvas_spotlight_render_tests.cpp
    )
    target_include_directories(snow-canvas-spotlight-render-tests PRIVATE
        ${SNOW_CANVAS_QT_PRIVATE_SOURCE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/crates/snow-draw-engine-c/include"
    )
    target_link_libraries(snow-canvas-spotlight-render-tests PRIVATE
        snow_draw_engine_qt_canvas
    )
    snow_shot_import_offscreen_platform(snow-canvas-spotlight-render-tests)
    add_test(
        NAME snow-canvas-spotlight-render-tests
        COMMAND snow-canvas-spotlight-render-tests
    )
    set_tests_properties(snow-canvas-spotlight-render-tests PROPERTIES
        ENVIRONMENT
            "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QOffscreenIntegrationPlugin>"
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
    )
endif()
