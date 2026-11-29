cmake_minimum_required(VERSION 4.2)
project(SnowShotNsisFolderPicker LANGUAGES CXX)

add_library(SnowShotFolderPicker MODULE folderpicker.cpp)
set_property(TARGET SnowShotFolderPicker PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
target_compile_features(SnowShotFolderPicker PRIVATE cxx_std_20)
target_compile_definitions(SnowShotFolderPicker PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(SnowShotFolderPicker PRIVATE /W4 /WX /utf-8)
target_link_libraries(SnowShotFolderPicker PRIVATE comctl32 ole32 shell32 user32 uuid)
