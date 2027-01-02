if(NOT APPLE AND NOT SNOW_SHOT_DISTRIBUTION_CHANNEL STREQUAL "store")
    # Full and Mini build the same pinned updater with different Cargo features.
    set(_snow_shot_updater_manifest_dir
        "${CMAKE_CURRENT_SOURCE_DIR}/rust/snow-shot-updater")
    set(_layout_path "${_snow_shot_updater_manifest_dir}/resources/installation-layout.json")
    if(NOT EXISTS "${_snow_shot_updater_manifest_dir}/Cargo.toml" OR NOT EXISTS "${_layout_path}")
        message(FATAL_ERROR
            "The Snow Updater submodule is missing or out of date. Run "
            "git submodule update --init --recursive -- snow_shot/rust/snow-shot-updater")
    endif()
    # Use the updater's own layout for the desktop no-journal fast path.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_layout_path}")
    file(READ "${_layout_path}" _layout)
    foreach(_key IN ITEMS full mini journal)
        string(JSON _update_${_key} GET "${_layout}" ${_key})
    endforeach()
    configure_file(src/update/installationlayout.h.in
        "${CMAKE_CURRENT_BINARY_DIR}/generated/installationlayout.h" @ONLY)
    set(_snow_shot_updater_environment
        ${SNOW_UPDATER_CRASH_ENVIRONMENT}
        "SNOW_SHOT_UPDATE_KEYS_PATH=${_snow_shot_updater_manifest_dir}/resources/update-trusted-keys.json"
        "SNOW_SHOT_VERSION=${SNOW_SHOT_VERSION}"
        "SNOW_SHOT_ICON_PATH=${CMAKE_CURRENT_SOURCE_DIR}/resources/app-icon.ico")
    snow_add_rust_executable(snow-shot-updater-binary
        PACKAGE snow-shot-updater
        MANIFEST_DIR "${_snow_shot_updater_manifest_dir}"
        OUTPUT_NAME snow-shot-updater
        PRODUCTION_PROFILE release-size
        REPRODUCIBLE
        SIZE_OPTIMIZED
        FEATURES ${SNOW_UPDATER_CRASH_FEATURE}
        ENVIRONMENT ${_snow_shot_updater_environment}
    )
    if(TARGET snow_ocr_diagnostics_bridge)
        add_dependencies(snow-shot-updater-binary_build snow_ocr_diagnostics_bridge)
    endif()
    # Imported executable targets do not create build-system targets. Keep the
    # public snow-shot-updater target used by scripts and release automation as a
    # real proxy for the Cargo build while the imported target supplies its path.
    # Also materialize the traditional build-tree output when this target is built
    # directly, rather than only as a dependency of snow_shot.
    add_custom_target(snow-shot-updater
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:snow_shot>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:snow-shot-updater-binary>"
            "$<TARGET_FILE_DIR:snow_shot>/$<TARGET_FILE_NAME:snow-shot-updater-binary>"
        DEPENDS snow-shot-updater-binary_build
        VERBATIM)

endif()

if(APPLE)
    include("${CMAKE_CURRENT_LIST_DIR}/SnowShotSparkle.cmake")
    set(_snow_update_source src/update/macosupdateservice.cpp)
else()
    set(_snow_update_source src/update/updateservice.cpp)
endif()

add_library(snow_shot_updates STATIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include/snow_shot/update/updateservice.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/snow_shot/update/startupupdate.h"
    ${_snow_update_source}
    src/update/startupupdate.cpp
    # This file is an extraction-only inventory for stable translated Rust error messages.
    src/update/updateerrors.cpp)
target_include_directories(snow_shot_updates PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(snow_shot_updates PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(snow_shot_updates PUBLIC Qt6::Core)
target_link_libraries(snow_shot_updates PRIVATE snow_shot_distribution)
if(APPLE)
    target_sources(snow_shot_updates PRIVATE src/update/sparkleupdatedriver.mm)
    set_source_files_properties(src/update/sparkleupdatedriver.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(snow_shot_updates PRIVATE SnowSparkle "-framework Foundation")
    target_compile_definitions(snow_shot_updates PRIVATE SNOW_SHOT_VERSION="${SNOW_SHOT_VERSION}")
else()
    target_link_libraries(snow_shot_updates PRIVATE snow_shot_diagnostics)
endif()
target_link_libraries(snow_shot_settings PUBLIC snow_shot_updates)

target_link_libraries(snow_shot PRIVATE snow_shot_updates)
if(APPLE)
    # An incremental build may still contain the helper copied by an older configuration.
    add_custom_command(TARGET snow_shot POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E rm -f "$<TARGET_FILE_DIR:snow_shot>/snow-shot-updater")
endif()
if(NOT APPLE AND NOT SNOW_SHOT_DISTRIBUTION_CHANNEL STREQUAL "store")
    add_dependencies(snow_shot snow-shot-updater)
    add_custom_command(TARGET snow_shot POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:snow-shot-updater-binary>"
            "$<TARGET_FILE_DIR:snow_shot>/$<TARGET_FILE_NAME:snow-shot-updater-binary>")

    install(PROGRAMS "$<TARGET_FILE:snow-shot-updater-binary>"
        DESTINATION bin COMPONENT SnowShot)
elseif(SNOW_SHOT_DISTRIBUTION_CHANNEL STREQUAL "store")
    # A reused build directory must not carry executable self-update code into MSIX.
    add_custom_command(TARGET snow_shot POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E rm -f
            "$<TARGET_FILE_DIR:snow_shot>/snow-shot-updater${CMAKE_EXECUTABLE_SUFFIX}"
            "$<TARGET_FILE_DIR:snow_shot>/snow-shot-mini-updater${CMAKE_EXECUTABLE_SUFFIX}")
endif()

option(SNOW_SHOT_BUILD_UPDATE_TESTS "Build focused update tests without unrelated test targets"
    ${SNOW_SHOT_BUILD_TESTS})
if(SNOW_SHOT_BUILD_UPDATE_TESTS)
    enable_testing()
    add_executable(snow-shot-update-probe-tests tests/update_probe_tests.cpp)
    target_link_libraries(snow-shot-update-probe-tests PRIVATE Qt6::Core)
    add_test(NAME snow-shot-update-probe-tests COMMAND snow-shot-update-probe-tests)
    set_tests_properties(snow-shot-update-probe-tests PROPERTIES LABELS "unit" TIMEOUT 10)
    if(WIN32 AND SNOW_SHOT_BUILD_TESTS AND NOT SNOW_SHOT_DISTRIBUTION_CHANNEL STREQUAL "store")
        add_test(NAME snow-shot-update-probe-cli-tests
            COMMAND snow-shot-update-probe-tests --application "$<TARGET_FILE:snow_shot>" "${SNOW_SHOT_VERSION}")
        set_tests_properties(snow-shot-update-probe-cli-tests PROPERTIES LABELS "unit;windows" TIMEOUT 90)
    endif()
    if(APPLE)
        add_executable(snow-shot-sparkle-fixture MACOSX_BUNDLE tests/macos_sparkle_fixture.cpp)
        target_link_libraries(snow-shot-sparkle-fixture PRIVATE snow_shot_updates Qt6::Widgets)
        set_target_properties(snow-shot-sparkle-fixture PROPERTIES
            MACOSX_BUNDLE_GUI_IDENTIFIER "com.snowshot.tests.sparkle-fixture")
        add_custom_command(TARGET snow-shot-sparkle-fixture POST_BUILD
            COMMAND /usr/bin/ditto "${SNOW_SPARKLE_FRAMEWORK}"
                "$<TARGET_BUNDLE_DIR:snow-shot-sparkle-fixture>/Contents/Frameworks/Sparkle.framework")
        add_executable(snow-shot-update-adapter-tests tests/macos_update_tests.cpp)
        target_link_libraries(snow-shot-update-adapter-tests PRIVATE Qt6::Network)
    else()
        add_executable(snow-shot-macos-update-tests tests/macos_update_tests.cpp
            src/update/macosupdateservice.cpp include/snow_shot/update/updateservice.h)
        target_include_directories(snow-shot-macos-update-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
        target_link_libraries(snow-shot-macos-update-tests PRIVATE Qt6::Core)
        add_test(NAME snow-shot-macos-update-tests COMMAND snow-shot-macos-update-tests)
        set_tests_properties(snow-shot-macos-update-tests PROPERTIES LABELS "unit" TIMEOUT 30)
        add_executable(snow-shot-update-adapter-tests tests/update_adapter_tests.cpp)
        add_executable(snow-shot-startup-update-tests tests/startup_update_tests.cpp
            src/app/startuplaunch.cpp src/app/shelllaunchcoordinator.cpp src/app/screencliplaunch.cpp
            src/app/singleinstancecoordinator.cpp
            include/snow_shot/app/singleinstancecoordinator.h)
        target_link_libraries(snow-shot-startup-update-tests PRIVATE
            snow_shot_updates Qt6::Core Qt6::Network)
        add_test(NAME snow-shot-startup-update-tests COMMAND snow-shot-startup-update-tests)
        set_tests_properties(snow-shot-startup-update-tests PROPERTIES LABELS "unit" TIMEOUT 30)
    endif()
    target_link_libraries(snow-shot-update-adapter-tests PRIVATE snow_shot_updates Qt6::Core)
    add_test(NAME snow-shot-update-adapter-tests COMMAND snow-shot-update-adapter-tests)
    # This process fixture launches a helper for each operation and policy case.
    # Leave headroom for debug process startup while each assertion keeps its own deadline.
    set_tests_properties(snow-shot-update-adapter-tests PROPERTIES LABELS "unit" TIMEOUT 60)
endif()
