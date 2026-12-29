if(NOT DEFINED SNOW_SHOT_SOURCE_DIR)
    message(FATAL_ERROR "SNOW_SHOT_SOURCE_DIR is required")
endif()

file(GLOB_RECURSE _snow_shot_sources
    "${SNOW_SHOT_SOURCE_DIR}/include/*.h"
    "${SNOW_SHOT_SOURCE_DIR}/include/*.hpp"
    "${SNOW_SHOT_SOURCE_DIR}/src/*.h"
    "${SNOW_SHOT_SOURCE_DIR}/src/*.cpp"
    "${SNOW_SHOT_SOURCE_DIR}/src/*.mm"
)

# Sources allowed to mention storage internals. The update transaction writes
# the Windows uninstall registry entry (QSettings::Registry32Format) and
# verifies the deployed tree's `bin/__data_directory` marker; both describe
# the installation layout, not application-settings storage, so they do not
# bypass the ConfigurationStore boundary this check protects.
set(_snow_shot_boundary_allowlist
    "${SNOW_SHOT_SOURCE_DIR}/src/update/updatetransaction.cpp"
)

# Full and Mini editions share installation metadata. The edition descriptor
# defines the portable marker names. Storage owns marker resolution.
# This exception covers only these names and excludes settings APIs or
# application data files.
set(_snow_shot_marker_metadata_sources
    "${SNOW_SHOT_SOURCE_DIR}/include/snow_shot/app/edition.h"
)

foreach(_source IN LISTS _snow_shot_sources)
    file(TO_CMAKE_PATH "${_source}" _normalized_source)
    file(READ "${_source}" _contents)

    if(NOT _normalized_source MATCHES "/src/storage/internalpaths[.]cpp$")
        # Member declarations can receive a template in the constructor or before open().
        string(REGEX REPLACE "QTemporary(Dir|File)[ \t]+m_[a-zA-Z0-9_]+[ \t]*;" ""
            _path_source "${_contents}")
        if(_path_source MATCHES "QStandardPaths::(GenericData|AppData|AppLocalData|Cache|GenericCache|Temp|AppConfig|GenericConfig|Config|Runtime|State|GenericState)Location"
           OR _path_source MATCHES "QDir::temp(Path)?[ \t]*[(]"
           OR _path_source MATCHES "make_(unique|shared)<QTemporary(Dir|File)>[ \t]*[(][ \t]*[)]"
           OR _path_source MATCHES "QTemporary(Dir|File)[ \t]+[a-zA-Z0-9_]+[ \t]*([{][ \t]*[}])?[ \t]*;")
            message(FATAL_ERROR "Storage boundary violation: use StorageLayout in ${_source}")
        endif()
    endif()

    string(FIND "${_contents}" "QSettings" _qsettings_position)
    if(NOT _qsettings_position EQUAL -1 AND NOT _normalized_source IN_LIST _snow_shot_boundary_allowlist)
        message(FATAL_ERROR
            "Storage boundary violation: 'QSettings' appears in ${_source}"
        )
    endif()

    if(_normalized_source MATCHES "/(include/snow_shot/storage|src/storage)/")
        string(FIND "${_contents}" "snow_shot/presentation" _presentation_position)
        if(NOT _presentation_position EQUAL -1)
            message(FATAL_ERROR
                "Storage boundary violation: storage includes presentation in ${_source}"
            )
        endif()
        continue()
    endif()

    if(NOT _normalized_source IN_LIST _snow_shot_boundary_allowlist)
        foreach(_forbidden IN ITEMS
            "config.json"
            "__data_directory"
            "__mini_data_directory"
            "canvas_history.json"
            "display_0.png"
        )
            if(_forbidden MATCHES "^__(mini_)?data_directory$"
               AND _normalized_source IN_LIST _snow_shot_marker_metadata_sources)
                continue()
            endif()
            string(FIND "${_contents}" "${_forbidden}" _position)
            if(NOT _position EQUAL -1)
                message(FATAL_ERROR
                    "Storage boundary violation: '${_forbidden}' appears in ${_source}"
                )
            endif()
        endforeach()
    endif()
endforeach()
