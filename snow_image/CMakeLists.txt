cmake_minimum_required(VERSION 3.25)

project(snow_image LANGUAGES CXX)

include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/SnowPixelBuffer.cmake")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SNOW_IMAGE_BUILD_TESTS "Build snow_image tests." ON)
option(SNOW_IMAGE_STRICT_COMPILE "Treat snow_image warnings as errors." ON)
option(SNOW_IMAGE_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer." OFF)
option(SNOW_IMAGE_BUILD_FUZZERS "Build libFuzzer codec entry points." OFF)
option(SNOW_IMAGE_BUILD_BENCHMARKS "Build the command-line codec benchmark." OFF)
option(SNOW_IMAGE_CODEC_PNG "Enable the libpng codec." OFF)
option(SNOW_IMAGE_CODEC_JPEG "Enable the libjpeg-turbo codec." OFF)
option(SNOW_IMAGE_CODEC_GIF "Enable the giflib codec." OFF)
option(SNOW_IMAGE_CODEC_ICON "Enable ICO and CUR container codecs." OFF)
option(SNOW_IMAGE_CODEC_XBITMAP "Enable XBM and XPM codecs." OFF)
option(SNOW_IMAGE_CODEC_SVG "Enable SVG and SVGZ codecs." OFF)
option(SNOW_IMAGE_CODEC_HEIF "Enable HEIF, HEIC, HIF, and AVIF codecs." OFF)
option(SNOW_IMAGE_CODEC_JXL "Enable JPEG XL codecs." OFF)
option(SNOW_IMAGE_CODEC_EXR "Enable OpenEXR codecs." OFF)
option(SNOW_IMAGE_CODEC_WEBP "Enable WebP codecs." OFF)
option(SNOW_IMAGE_CODEC_TIFF "Enable the LibTIFF codec." OFF)
option(SNOW_IMAGE_LINK_PNG_DEPENDENCIES
    "Link the PNG dependency into the static Snow Image target."
    ON
)
option(SNOW_IMAGE_LINK_JPEG_DEPENDENCIES
    "Link JPEG dependencies into the static Snow Image target."
    ON
)
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/ProjectWarnings.cmake")
if(SNOW_IMAGE_STRICT_COMPILE)
    snow_enable_strict_warnings()
endif()
snow_enable_clang_tidy()

set(SNOW_IMAGE_PUBLIC_HEADERS
    include/snow/image/animation.h
    include/snow/image/codec.h
    include/snow/image/document.h
    include/snow/image/format.h
    include/snow/image/image.h
    include/snow/image/io.h
    include/snow/image/processing.h
    include/snow/image/raster.h
    include/snow/image/result.h
    include/snow/image/resource_estimate.h
    include/snow/image/service.h
)

set(SNOW_IMAGE_SOURCES
    src/animation.cpp
    src/codec_registry.cpp
    src/codec_registry.h
    src/compression_backend.cpp
    src/codecs/bmp_codec.cpp
    src/codecs/bmp_codec.h
    src/codecs/pnm_codec.cpp
    src/codecs/pnm_codec.h
    src/format.cpp
    src/exif_orientation.cpp
    src/exif_orientation.h
    src/image.cpp
    src/io.cpp
    src/processing.cpp
    src/raster.cpp
    src/resource_estimate.cpp
    src/service.cpp
)

set(SNOW_IMAGE_PRIVATE_LIBRARIES)
set(SNOW_IMAGE_PRIVATE_DEFINITIONS)
if(SNOW_IMAGE_ENABLE_SANITIZERS)
    add_library(snow_image_sanitizers INTERFACE)
    if(MSVC)
        target_compile_options(snow_image_sanitizers INTERFACE /fsanitize=address)
        target_link_options(snow_image_sanitizers INTERFACE /INFERASANLIBS)
    else()
        target_compile_options(snow_image_sanitizers INTERFACE
            -fsanitize=address,undefined -fno-omit-frame-pointer
        )
        target_link_options(snow_image_sanitizers INTERFACE
            -fsanitize=address,undefined -fno-omit-frame-pointer
        )
    endif()
endif()

if(SNOW_IMAGE_CODEC_PNG)
    enable_language(C)
    find_package(PNG REQUIRED)
    find_package(ZLIB REQUIRED)
    include(CheckCXXSourceCompiles)
    set(_snow_image_required_libraries "${CMAKE_REQUIRED_LIBRARIES}")
    set(CMAKE_REQUIRED_LIBRARIES ZLIB::ZLIB)
    check_cxx_source_compiles(
        "#include <zlib.h>\n#ifndef ZLIBNG_VERSION\n#error zlib-ng required\n#endif\nint main() { return 0; }"
        SNOW_IMAGE_HAS_ZLIB_NG_COMPAT)
    set(CMAKE_REQUIRED_LIBRARIES "${_snow_image_required_libraries}")
    unset(_snow_image_required_libraries)
    if(NOT SNOW_IMAGE_HAS_ZLIB_NG_COMPAT)
        message(FATAL_ERROR
            "PNG support requires zlib-ng compatibility mode. Configure through the repository vcpkg overlay.")
    endif()
    add_library(SnowImage_png_jump OBJECT src/codecs/png_jump.c src/codecs/png_jump.h)
    target_link_libraries(SnowImage_png_jump PRIVATE PNG::PNG)
    set_target_properties(SnowImage_png_jump PROPERTIES POSITION_INDEPENDENT_CODE ON)
    # Directory warning options include C++-only flags. The error boundary is C
    # so libpng can jump without crossing nontrivial automatic objects.
    if(MSVC)
        set_property(TARGET SnowImage_png_jump PROPERTY COMPILE_OPTIONS
            /FS /W4 /WX /sdl /utf-8)
    else()
        set_property(TARGET SnowImage_png_jump PROPERTY COMPILE_OPTIONS
            -Wall -Wextra -Wpedantic -Werror -Wconversion -Wshadow -Wstrict-prototypes)
    endif()
    list(APPEND SNOW_IMAGE_SOURCES src/codecs/png_codec.cpp src/codecs/png_codec.h
        src/codecs/png_parallel.cpp src/codecs/png_parallel.h
        $<TARGET_OBJECTS:SnowImage_png_jump>)
    list(APPEND SNOW_IMAGE_PRIVATE_LIBRARIES PNG::PNG ZLIB::ZLIB)
    list(APPEND SNOW_IMAGE_PRIVATE_DEFINITIONS SNOW_IMAGE_HAS_PNG=1)
    if(SNOW_IMAGE_BUILD_TESTS)
        set_property(SOURCE src/codecs/png_parallel.cpp APPEND PROPERTY
            COMPILE_DEFINITIONS SNOW_IMAGE_TEST_PNG_STRIPES=1)
    endif()
endif()

if(SNOW_IMAGE_CODEC_JPEG)
    find_package(libjpeg-turbo 3.1 CONFIG REQUIRED)
    list(APPEND SNOW_IMAGE_SOURCES src/codecs/jpeg_codec.cpp src/codecs/jpeg_codec.h)
    list(APPEND SNOW_IMAGE_PRIVATE_LIBRARIES
        $<IF:$<TARGET_EXISTS:libjpeg-turbo::jpeg>,libjpeg-turbo::jpeg,libjpeg-turbo::jpeg-static>
        $<IF:$<TARGET_EXISTS:libjpeg-turbo::turbojpeg>,libjpeg-turbo::turbojpeg,libjpeg-turbo::turbojpeg-static>
    )
    list(APPEND SNOW_IMAGE_PRIVATE_DEFINITIONS SNOW_IMAGE_HAS_JPEG=1)
endif()

if(SNOW_IMAGE_CODEC_GIF)
    find_package(GIF REQUIRED)
    list(APPEND SNOW_IMAGE_SOURCES src/codecs/gif_codec.cpp src/codecs/gif_codec.h)
    list(APPEND SNOW_IMAGE_PRIVATE_LIBRARIES GIF::GIF)
    list(APPEND SNOW_IMAGE_PRIVATE_DEFINITIONS SNOW_IMAGE_HAS_GIF=1)
endif()

if(SNOW_IMAGE_CODEC_ICON)
    list(APPEND SNOW_IMAGE_SOURCES src/codecs/icon_codec.cpp src/codecs/icon_codec.h)
    list(APPEND SNOW_IMAGE_PRIVATE_DEFINITIONS SNOW_IMAGE_HAS_ICON=1)
endif()

if(SNOW_IMAGE_CODEC_XBITMAP)
    list(APPEND SNOW_IMAGE_SOURCES src/codecs/xbitmap_codec.cpp src/codecs/xbitmap_codec.h)
    list(APPEND SNOW_IMAGE_PRIVATE_DEFINITIONS SNOW_IMAGE_HAS_XBITMAP=1)
endif()

if(SNOW_IMAGE_CODEC_SVG)
    find_package(lunasvg CONFIG REQUIRED)
    find_package(ZLIB REQUIRED)
    list(APPEND SNOW_IMAGE_SOURCES src/codecs/svg_codec.cpp src/codecs/svg_codec.h)
    list(APPEND SNOW_IMAGE_PRIVATE_LIBRARIES lunasvg::lunasvg ZLIB::ZLIB)
    list(APPEND SNOW_IMAGE_PRIVATE_DEFINITIONS SNOW_IMAGE_HAS_SVG=1)
endif()

if(SNOW_IMAGE_CODEC_HEIF)
    find_package(libheif CONFIG REQUIRED)
    list(APPEND SNOW_IMAGE_SOURCES src/codecs/heif_codec.cpp src/codecs/heif_codec.h)
    list(APPEND SNOW_IMAGE_PRIVATE_LIBRARIES heif)
    list(APPEND SNOW_IMAGE_PRIVATE_DEFINITIONS SNOW_IMAGE_HAS_HEIF=1)
endif()

if(SNOW_IMAGE_CODEC_JXL)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(JXL QUIET IMPORTED_TARGET libjxl)
        pkg_check_modules(JXL_THREADS QUIET IMPORTED_TARGET libjxl_threads)
    endif()
    if(NOT WIN32 AND TARGET PkgConfig::JXL AND TARGET PkgConfig::JXL_THREADS)
        list(APPEND SNOW_IMAGE_PRIVATE_LIBRARIES PkgConfig::JXL PkgConfig::JXL_THREADS)
    else()
        find_package(hwy CONFIG REQUIRED)
        find_package(lcms2 CONFIG REQUIRED)
        find_package(unofficial-brotli CONFIG REQUIRED)
        find_path(SNOW_IMAGE_JXL_INCLUDE_DIR NAMES jxl/decode.h REQUIRED)
        find_library(SNOW_IMAGE_JXL_LIBRARY NAMES jxl REQUIRED)
        find_library(SNOW_IMAGE_JXL_CMS_LIBRARY NAMES jxl_cms REQUIRED)
        find_library(SNOW_IMAGE_JXL_THREADS_LIBRARY NAMES jxl_threads REQUIRED)
        if(NOT TARGET snow_image_dependencies::jxl_cms)
            add_library(snow_image_dependencies::jxl_cms UNKNOWN IMPORTED)
            set_target_properties(snow_image_dependencies::jxl_cms PROPERTIES
                IMPORTED_LOCATION "${SNOW_IMAGE_JXL_CMS_LIBRARY}"
                INTERFACE_COMPILE_DEFINITIONS JXL_CMS_STATIC_DEFINE
                INTERFACE_LINK_LIBRARIES lcms2::lcms2
            )
        endif()
        if(NOT TARGET snow_image_dependencies::jxl)
            add_library(snow_image_dependencies::jxl UNKNOWN IMPORTED)
            set_target_properties(snow_image_dependencies::jxl PROPERTIES
                IMPORTED_LOCATION "${SNOW_IMAGE_JXL_LIBRARY}"
                INTERFACE_INCLUDE_DIRECTORIES "${SNOW_IMAGE_JXL_INCLUDE_DIR}"
                INTERFACE_COMPILE_DEFINITIONS JXL_STATIC_DEFINE
                INTERFACE_LINK_LIBRARIES
                    "hwy::hwy;unofficial::brotli::brotlienc;unofficial::brotli::brotlidec;snow_image_dependencies::jxl_cms"
            )
        endif()
        if(NOT TARGET snow_image_dependencies::jxl_threads)
            add_library(snow_image_dependencies::jxl_threads UNKNOWN IMPORTED)
            set_target_properties(snow_image_dependencies::jxl_threads PROPERTIES
                IMPORTED_LOCATION "${SNOW_IMAGE_JXL_THREADS_LIBRARY}"
                INTERFACE_INCLUDE_DIRECTORIES "${SNOW_IMAGE_JXL_INCLUDE_DIR}"
                INTERFACE_COMPILE_DEFINITIONS JXL_THREADS_STATIC_DEFINE
            )
        endif()
        list(APPEND SNOW_IMAGE_PRIVATE_LIBRARIES
            snow_image_dependencies::jxl
            snow_image_dependencies::jxl_threads
        )
    endif()
    list(APPEND SNOW_IMAGE_SOURCES src/codecs/jxl_codec.cpp src/codecs/jxl_codec.h)
    list(APPEND SNOW_IMAGE_PRIVATE_DEFINITIONS SNOW_IMAGE_HAS_JXL=1)
endif()

if(SNOW_IMAGE_CODEC_EXR)
    find_package(OpenEXR CONFIG REQUIRED)
    list(APPEND SNOW_IMAGE_SOURCES src/codecs/exr_codec.cpp src/codecs/exr_codec.h)
    list(APPEND SNOW_IMAGE_PRIVATE_LIBRARIES OpenEXR::OpenEXR)
    list(APPEND SNOW_IMAGE_PRIVATE_DEFINITIONS SNOW_IMAGE_HAS_EXR=1)
endif()

if(SNOW_IMAGE_CODEC_WEBP)
    find_package(WebP CONFIG REQUIRED)
    list(APPEND SNOW_IMAGE_SOURCES src/codecs/webp_codec.cpp src/codecs/webp_codec.h)
    list(APPEND SNOW_IMAGE_PRIVATE_LIBRARIES WebP::webp WebP::webpdemux WebP::libwebpmux)
    list(APPEND SNOW_IMAGE_PRIVATE_DEFINITIONS SNOW_IMAGE_HAS_WEBP=1)
endif()

if(SNOW_IMAGE_CODEC_TIFF)
    find_package(TIFF 4.6.1 REQUIRED)
    find_package(lcms2 CONFIG REQUIRED)
    list(APPEND SNOW_IMAGE_SOURCES src/codecs/tiff_codec.cpp src/codecs/tiff_codec.h)
    list(APPEND SNOW_IMAGE_PRIVATE_LIBRARIES TIFF::TIFF lcms2::lcms2)
    list(APPEND SNOW_IMAGE_PRIVATE_DEFINITIONS SNOW_IMAGE_HAS_TIFF=1)
endif()

add_library(snow_image_static STATIC ${SNOW_IMAGE_PUBLIC_HEADERS} ${SNOW_IMAGE_SOURCES})
add_library(snow_image::snow_image ALIAS snow_image_static)
target_compile_features(snow_image_static PUBLIC cxx_std_20)
target_include_directories(snow_image_static
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
set_target_properties(snow_image_static PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
)
if(NOT SNOW_IMAGE_LINK_PNG_DEPENDENCIES)
    # A static Qt kit without system_png already supplies the bundled PNG
    # objects. Linking vcpkg's libpng as well creates duplicate png_*
    # definitions in the final executable. Keep ZLIB::ZLIB because SVG
    # gzip helpers require the zlib API directly.
    list(REMOVE_ITEM SNOW_IMAGE_PRIVATE_LIBRARIES PNG::PNG)
endif()
if(NOT SNOW_IMAGE_LINK_JPEG_DEPENDENCIES)
    # The bundled Qt library and its headers must be selected together.
    # Compiling with vcpkg's libjpeg-62 headers and resolving those symbols
    # to Qt's libjpeg-80 fails at jpeg_create_compress (the structs differ).
    include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/SnowQt.cmake")
    snow_find_qt(COMPONENTS Core BundledLibjpeg)
    find_path(_snow_image_qt_jpeg_include NAMES jpeglib.h
        PATHS ${Qt6Core_INCLUDE_DIRS} PATH_SUFFIXES QtJpeg
        NO_DEFAULT_PATH NO_CACHE REQUIRED)
    target_include_directories(snow_image_static BEFORE PRIVATE
        "${_snow_image_qt_jpeg_include}")
    list(FILTER SNOW_IMAGE_PRIVATE_LIBRARIES EXCLUDE
        REGEX "TARGET_EXISTS:libjpeg-turbo::jpeg>")
    list(PREPEND SNOW_IMAGE_PRIVATE_LIBRARIES Qt6::BundledLibjpeg)
endif()
target_compile_definitions(snow_image_static PRIVATE ${SNOW_IMAGE_PRIVATE_DEFINITIONS})
target_link_libraries(snow_image_static PRIVATE snow_pixel_buffer ${SNOW_IMAGE_PRIVATE_LIBRARIES})
if(SNOW_IMAGE_ENABLE_SANITIZERS)
    target_link_libraries(snow_image_static PUBLIC snow_image_sanitizers)
endif()

if(MSVC)
    target_compile_options(snow_image_static PRIVATE
        /utf-8
        /permissive-
        /Zc:__cplusplus
        /EHsc
        /W4
    )
    if(SNOW_IMAGE_STRICT_COMPILE)
        target_compile_options(snow_image_static PRIVATE /WX)
    endif()
else()
    target_compile_options(snow_image_static PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion)
    if(SNOW_IMAGE_STRICT_COMPILE)
        target_compile_options(snow_image_static PRIVATE -Werror)
    endif()
endif()

target_precompile_headers(snow_image_static PRIVATE
    <algorithm>
    <array>
    <cstdint>
    <memory>
    <optional>
    <span>
    <string>
    <vector>
)
snow_enable_unity_build(snow_image_static)
# These translation units intentionally use the same private helper names
# in separate anonymous namespaces. Keep them out of the unity source so
# those private definitions do not collide when included into one TU.
set_source_files_properties(
    src/raster.cpp
    src/animation.cpp
    src/codecs/heif_codec.cpp
    src/codecs/jxl_codec.cpp
    src/codecs/tiff_codec.cpp
    PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON
)

if(SNOW_IMAGE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(SNOW_IMAGE_BUILD_FUZZERS)
    add_subdirectory(fuzz)
endif()
if(SNOW_IMAGE_BUILD_BENCHMARKS)
    add_subdirectory(tools)
endif()
