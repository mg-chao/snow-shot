snow_embed_sparkle(snow_shot snow_shot.app SnowShot)
# The Rust static archive does not propagate Cargo's native link metadata to CMake.
find_package(PkgConfig REQUIRED)
set(_snow_saved_pkg_config_path "$ENV{PKG_CONFIG_PATH}")
set(ENV{PKG_CONFIG_PATH} "${SNOW_FFMPEG_ROOT}/lib/pkgconfig")
set(_snow_saved_pkg_config_argn "${PKG_CONFIG_ARGN}")
if(SNOW_SHOT_RELEASE_STATIC)
    set(PKG_CONFIG_ARGN --static)
endif()
pkg_check_modules(SNOW_SHOT_FFMPEG REQUIRED IMPORTED_TARGET GLOBAL
    libavfilter libavformat libavcodec libswresample libswscale libavutil)
set(PKG_CONFIG_ARGN "${_snow_saved_pkg_config_argn}")
set(ENV{PKG_CONFIG_PATH} "${_snow_saved_pkg_config_path}")

# FindPkgConfig places Apple's two-token `-framework Name` pairs in
# INTERFACE_LINK_OPTIONS. CMake de-duplicates repeated options, which can leave
# later framework names as bare linker inputs. The complete framework closure
# is resolved with find_library below, so remove the unsafe pkg-config pairs
# while preserving unrelated options such as -pthread.
include("${CMAKE_CURRENT_LIST_DIR}/SnowPkgConfigAppleFrameworks.cmake")
get_target_property(_snow_ffmpeg_link_options
    PkgConfig::SNOW_SHOT_FFMPEG INTERFACE_LINK_OPTIONS)
if(_snow_ffmpeg_link_options)
    snow_strip_pkg_config_apple_framework_options(
        _snow_ffmpeg_link_options ${_snow_ffmpeg_link_options})
    set_property(TARGET PkgConfig::SNOW_SHOT_FFMPEG PROPERTY
        INTERFACE_LINK_OPTIONS "${_snow_ffmpeg_link_options}")
endif()
set(_snow_native_libraries PkgConfig::SNOW_SHOT_FFMPEG objc)
foreach(_framework IN ITEMS AppKit ApplicationServices AVFoundation AudioToolbox
        Carbon CoreAudio CoreFoundation CoreGraphics CoreImage CoreMedia CoreVideo
        Foundation IOSurface Metal ScreenCaptureKit Security VideoToolbox)
    find_library(SNOW_MACOS_${_framework} NAMES ${_framework} REQUIRED)
    list(APPEND _snow_native_libraries "${SNOW_MACOS_${_framework}}")
endforeach()
if(TARGET snow_shot_rust_ffi_bundle)
    # Each feature variant is a complete Rust archive. Full hosts omit the
    # default archive, so both variants need their native dependency closure.
    foreach(_snow_rust_bundle IN ITEMS
            snow_shot_rust_ffi_bundle snow_shot_full_rust_ffi_bundle)
        if(TARGET ${_snow_rust_bundle})
            target_link_libraries(${_snow_rust_bundle} INTERFACE ${_snow_native_libraries})
        endif()
    endforeach()
else()
    target_link_libraries(snow_recording_c INTERFACE ${_snow_native_libraries})
    target_link_libraries(snow_capture_c INTERFACE ${_snow_native_libraries})
endif()

set_target_properties(snow_shot PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/macos/Info.plist.in"
    MACOSX_BUNDLE_BUNDLE_NAME "Snow Shot"
    MACOSX_BUNDLE_BUNDLE_VERSION "${SNOW_SHOT_VERSION_NUMERIC}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${SNOW_SHOT_VERSION_NUMERIC}"
    MACOSX_BUNDLE_ICON_FILE "snow-shot.icns"
    INSTALL_RPATH "@executable_path/../Frameworks"
    INSTALL_RPATH_USE_LINK_PATH TRUE)

foreach(_snow_bundle_language IN ITEMS en zh-Hans zh-Hant ru)
    set(_snow_bundle_strings
        "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/macos/${_snow_bundle_language}.lproj/InfoPlist.strings")
    set_source_files_properties("${_snow_bundle_strings}" PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources/${_snow_bundle_language}.lproj")
    target_sources(snow_shot PRIVATE "${_snow_bundle_strings}")
endforeach()

set(_snow_macos_icon_artwork
    "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/resources/app-icon.svg")
set(_snow_macos_icon "${CMAKE_CURRENT_BINARY_DIR}/macos/snow-shot.icns")
add_custom_command(
    OUTPUT "${_snow_macos_icon}"
    COMMAND "${CMAKE_COMMAND}"
        -DSNOW_MACOS_ICON_ARTWORK=${_snow_macos_icon_artwork}
        -DSNOW_MACOS_ICON_OUTPUT=${_snow_macos_icon}
        -P "${CMAKE_CURRENT_LIST_DIR}/GenerateMacOSIcon.cmake"
    DEPENDS
        "${_snow_macos_icon_artwork}"
        "${CMAKE_CURRENT_LIST_DIR}/GenerateMacOSIcon.cmake"
    COMMENT "Generating the Snow Shot macOS application icon"
    VERBATIM)
set(_snow_macos_icons "${_snow_macos_icon}")
# Icon Composer adds system-rendered appearances. Keep the full-size ICNS for
# older macOS releases and for builds using only the Command Line Tools.
execute_process(COMMAND xcrun --find actool
    OUTPUT_VARIABLE _snow_actool OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND xcrun --sdk macosx --show-sdk-version
    OUTPUT_VARIABLE _snow_sdk_version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
set(SNOW_SHOT_ICON_PLIST_ENTRY "")
if(_snow_actool AND _snow_sdk_version VERSION_GREATER_EQUAL 26)
    set(_snow_icon_source "${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/snow-shot.icon")
    set(_snow_catalog_dir "${CMAKE_CURRENT_BINARY_DIR}/macos/catalog")
    add_custom_command(
        OUTPUT "${_snow_catalog_dir}/Assets.car"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_snow_catalog_dir}"
        COMMAND "${_snow_actool}" --compile "${_snow_catalog_dir}" --platform macosx
            --minimum-deployment-target "${CMAKE_OSX_DEPLOYMENT_TARGET}"
            --app-icon snow-shot --output-partial-info-plist "${_snow_catalog_dir}/icon.plist"
            "${_snow_icon_source}"
        DEPENDS "${_snow_icon_source}/icon.json" "${_snow_icon_source}/Assets/SnowShot.svg"
        COMMENT "Compiling Snow Shot macOS icon appearances"
        VERBATIM)
    list(APPEND _snow_macos_icons "${_snow_catalog_dir}/Assets.car")
    set(SNOW_SHOT_ICON_PLIST_ENTRY "<key>CFBundleIconName</key><string>snow-shot</string>")
endif()
set_source_files_properties(${_snow_macos_icons} PROPERTIES
    GENERATED TRUE
    MACOSX_PACKAGE_LOCATION Resources)
target_sources(snow_shot PRIVATE ${_snow_macos_icons})
if(TARGET snow_shot_image_codec_backend)
    set_target_properties(snow_shot_image_codec_backend PROPERTIES
        INSTALL_RPATH "@loader_path" INSTALL_RPATH_USE_LINK_PATH TRUE)
endif()
target_link_options(snow_shot PRIVATE -Wl,-headerpad_max_install_names)

if(SNOW_SHOT_RELEASE_STATIC)
    get_filename_component(_snow_static_qt_prefix "${Qt6_DIR}/../../.." ABSOLUTE)
    set(_snow_static_qt_licenses "${_snow_static_qt_prefix}/share/snow-apps/qt-licenses")
    if(NOT IS_DIRECTORY "${_snow_static_qt_licenses}")
        message(FATAL_ERROR
            "The audited static Qt license bundle is missing: ${_snow_static_qt_licenses}")
    endif()
    install(DIRECTORY "${_snow_static_qt_licenses}/"
        DESTINATION "snow_shot.app/Contents/Resources/snow-shot/licenses/third-party/qt"
        COMPONENT SnowShot)
    install(DIRECTORY "${SNOW_FFMPEG_ROOT}/share/"
        DESTINATION "snow_shot.app/Contents/Resources/snow-shot/licenses/third-party/vcpkg"
        COMPONENT SnowShot FILES_MATCHING PATTERN "copyright")
endif()

# Keep the crash collector inside the app, beside the main executable and worker.
set(_snow_handler_zlib "")
if(NOT SNOW_SHOT_RELEASE_STATIC)
    set(_snow_handler_zlib "$<TARGET_FILE:ZLIB::ZLIB>")
endif()
add_custom_command(TARGET snow_shot POST_BUILD
    COMMAND "${CMAKE_COMMAND}"
        "-DSNOW_HANDLER_SOURCE=${SNOW_CRASHPAD_HANDLER}"
        "-DSNOW_HANDLER_DIRECTORY=$<TARGET_FILE_DIR:snow_shot>"
        "-DSNOW_HANDLER_ZLIB=${_snow_handler_zlib}"
        -P "${CMAKE_CURRENT_LIST_DIR}/StageSnowShotCrashHandler.cmake"
    VERBATIM)
install(PROGRAMS "${SNOW_CRASHPAD_HANDLER}"
    DESTINATION "snow_shot.app/Contents/MacOS" COMPONENT SnowShot)

# Archive UUID-matched symbols outside the app bundle for offline symbolication.
find_program(SNOW_DSYMUTIL dsymutil REQUIRED)
if(TARGET snow_ocr_process)
    configure_file("${CMAKE_CURRENT_LIST_DIR}/GenerateSnowShotDiagnosticsSymbols.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/GenerateSnowShotDiagnosticsSymbols.cmake.in" @ONLY)
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/GenerateSnowShotDiagnosticsSymbols-$<CONFIG>.cmake"
        INPUT "${CMAKE_CURRENT_BINARY_DIR}/GenerateSnowShotDiagnosticsSymbols.cmake.in")
    add_custom_target(snow-shot-diagnostics-symbols
        COMMAND "${CMAKE_COMMAND}" -P
            "${CMAKE_CURRENT_BINARY_DIR}/GenerateSnowShotDiagnosticsSymbols-$<CONFIG>.cmake"
        DEPENDS snow_shot snow_ocr_process
        VERBATIM)
endif()
target_compile_options(snow_shot PRIVATE -g)
foreach(_snow_diagnostics_target snow_shot_diagnostics snow_shot_crash_bridge snow_ocr_diagnostics_bridge)
    if(TARGET ${_snow_diagnostics_target})
        target_compile_options(${_snow_diagnostics_target} PRIVATE -g)
    endif()
endforeach()

set(SNOW_MACOS_OCR_ASSETS_ENABLED OFF)
if(CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
    set(SNOW_MACOS_OCR_ARCH x64)
else()
    set(SNOW_MACOS_OCR_ARCH arm64)
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(SNOW_MACOS_OCR_TOOL "${CMAKE_CURRENT_LIST_DIR}/../scripts/snow-shot-macos-ocr.py")
set(SNOW_MACOS_OCR_MANIFEST "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/snow-shot-ocr-asset-manifest.json")
if(CMAKE_OSX_ARCHITECTURES MATCHES "^(arm64|x86_64)$" AND TARGET snow_ocr_process)
    set(SNOW_MACOS_OCR_ASSETS_ENABLED ON)
    set(_snow_macos_ocr_runtime_arguments)
    if(NOT SNOW_SHOT_RELEASE_STATIC)
        list(APPEND _snow_macos_ocr_runtime_arguments --library-dir "${SNOW_FFMPEG_ROOT}/lib")
    endif()
    foreach(_host IN ITEMS snow_shot snow-shot-ocr-recognition-service-tests)
        if(TARGET ${_host})
            # Always check the content hashes: Cargo can rebuild the worker without
            # relinking its Qt host. A host POST_BUILD hook would miss that update.
            add_custom_target(${_host}-ocr-assets
                COMMAND "${Python3_EXECUTABLE}" "${SNOW_MACOS_OCR_TOOL}" stage
                    --arch "${SNOW_MACOS_OCR_ARCH}"
                    --manifest "${SNOW_MACOS_OCR_MANIFEST}"
                    --runtime-dir "$<TARGET_FILE_DIR:${_host}>"
                    --worker "$<TARGET_FILE:snow_ocr_process>"
                    ${_snow_macos_ocr_runtime_arguments}
                DEPENDS snow_ocr_process
                    "${SNOW_MACOS_OCR_TOOL}" "${SNOW_MACOS_OCR_MANIFEST}"
                VERBATIM)
            add_dependencies(${_host} ${_host}-ocr-assets)
        endif()
    endforeach()
    install(DIRECTORY "$<TARGET_FILE_DIR:snow_shot>/assets/ocr"
        DESTINATION "snow_shot.app/Contents/MacOS/assets" COMPONENT SnowShot)
endif()

if(NOT SNOW_SHOT_QT_STATIC)
    include("${CMAKE_CURRENT_LIST_DIR}/SnowQt.cmake")
    snow_qt_bin_directory(_snow_qt_bin)
    if(NOT TARGET Qt6::QOffscreenIntegrationPlugin)
        message(FATAL_ERROR "The selected Qt kit does not provide the offscreen platform plugin")
    endif()
    install(FILES "$<TARGET_FILE:Qt6::QOffscreenIntegrationPlugin>"
        DESTINATION "snow_shot.app/Contents/PlugIns/platforms" COMPONENT SnowShot)
    find_program(SNOW_MACDEPLOYQT NAMES macdeployqt HINTS "${_snow_qt_bin}"
        NO_DEFAULT_PATH REQUIRED)
else()
    set(SNOW_MACDEPLOYQT "")
endif()
set(SNOW_MACOS_CODESIGN_IDENTITY "-" CACHE STRING
    "PROJECT requires the persistent release certificate; AUTO provisions a development identity; '-' uses ad-hoc signing")
if(SNOW_MACOS_CODESIGN_IDENTITY STREQUAL "")
    message(FATAL_ERROR "SNOW_MACOS_CODESIGN_IDENTITY must be PROJECT, AUTO, a certificate identity, or '-'")
elseif(SNOW_MACOS_CODESIGN_IDENTITY STREQUAL "PROJECT" OR SNOW_APPS_PACKAGE_SNOW_SHOT)
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../scripts/snow-shot-macos-signing.py" identity
        RESULT_VARIABLE _snow_release_identity_result
        OUTPUT_VARIABLE _snow_release_identity
        ERROR_VARIABLE _snow_release_identity_error
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT _snow_release_identity_result EQUAL 0)
        message(FATAL_ERROR "Project release signing identity unavailable: ${_snow_release_identity_error}")
    endif()
    if(NOT SNOW_MACOS_CODESIGN_IDENTITY STREQUAL "PROJECT" AND
       NOT SNOW_MACOS_CODESIGN_IDENTITY STREQUAL "${_snow_release_identity}")
        message(FATAL_ERROR "Distributable DMGs must use the project release signing identity")
    endif()
    set(SNOW_MACOS_CODESIGN_IDENTITY "${_snow_release_identity}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/macos/release-signing.pem"
        "${CMAKE_CURRENT_LIST_DIR}/../scripts/install-snow-shot-macos.sh")
elseif(SNOW_MACOS_CODESIGN_IDENTITY STREQUAL "AUTO")
    execute_process(
        COMMAND "${CMAKE_CURRENT_LIST_DIR}/../scripts/ensure-macos-codesign-identity.sh"
        RESULT_VARIABLE _snow_codesign_result
        OUTPUT_VARIABLE SNOW_MACOS_CODESIGN_IDENTITY
        ERROR_VARIABLE _snow_codesign_error
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    string(LENGTH "${SNOW_MACOS_CODESIGN_IDENTITY}" _snow_codesign_length)
    if(NOT _snow_codesign_result EQUAL 0 OR
       NOT SNOW_MACOS_CODESIGN_IDENTITY MATCHES "^[0-9A-Fa-f]+$" OR
       NOT _snow_codesign_length EQUAL 40)
        message(FATAL_ERROR
            "Could not provision the local macOS signing identity: ${_snow_codesign_error}")
    endif()
endif()
if(NOT SNOW_MACOS_CODESIGN_IDENTITY STREQUAL "-")
    # Ninja otherwise leaves the raw executable linker/ad-hoc signed, making its
    # TCC designated requirement change on every relink during IDE debugging.
    # Sign a standalone copy because codesign treats the in-bundle executable as
    # the whole bundle, while the raw development layout keeps data under MacOS.
    add_custom_command(TARGET snow_shot POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:snow_shot>"
            "$<TARGET_FILE:snow_shot>.snow-signing"
        COMMAND /usr/bin/codesign --force --sign "${SNOW_MACOS_CODESIGN_IDENTITY}"
            --identifier com.snowshot.snow_shot "$<TARGET_FILE:snow_shot>.snow-signing"
        COMMAND /usr/bin/codesign --verify --strict "$<TARGET_FILE:snow_shot>.snow-signing"
        COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:snow_shot>.snow-signing"
            "$<TARGET_FILE:snow_shot>"
        COMMAND "${CMAKE_COMMAND}" -E rm -f "$<TARGET_FILE:snow_shot>.snow-signing"
        VERBATIM)
endif()
include("${CMAKE_CURRENT_LIST_DIR}/SnowRustLicenses.cmake")
snow_install_rust_licenses(
    COMPONENT SnowShot
    DESTINATION "snow_shot.app/Contents/Resources/snow-shot/licenses/third-party/cargo"
    TARGETS snow_shot_full_rust_ffi_bundle snow_selected_text_c snow_ocr_process snow_shot_mcp)
# Full includes its default model; Mini supplies its own runtime-only policy.
set(SNOW_MACOS_OCR_RUNTIME_ONLY OFF)
configure_file("${CMAKE_CURRENT_LIST_DIR}/DeploySnowShotMacOS.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/DeploySnowShotMacOS.cmake" @ONLY)
install(SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/DeploySnowShotMacOS.cmake" COMPONENT SnowShot)
