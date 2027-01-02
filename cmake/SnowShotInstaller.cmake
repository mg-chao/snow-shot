# CPack runs the old uninstaller in .onInit, before its public pre-install hook.
# Generate a minimally extended copy of the installed CPack template so the
# previous version is protected even when its own uninstaller has no guard.
file(READ "${CMAKE_ROOT}/Modules/Internal/CPack/NSIS.template.in" _snow_nsis_template)
# Fail visibly on CPack template drift instead of shipping partially translated UI.
function(snow_shot_nsis_replace original replacement)
    string(FIND "${_snow_nsis_template}" "${original}" _snow_nsis_position)
    if(_snow_nsis_position EQUAL -1)
        message(FATAL_ERROR "The CPack NSIS template changed; missing installer hook: ${original}")
    endif()
    string(REPLACE "${original}" "${replacement}" _snow_nsis_template "${_snow_nsis_template}")
    set(_snow_nsis_template "${_snow_nsis_template}" PARENT_SCOPE)
endfunction()
# CPack variants can override the install identity after configuration. Resolve
# every registry reference from the same final identity as CPack itself.
snow_shot_nsis_replace("@CPACK_NSIS_DEFINES@" [=[
!define SNOW_SHOT_SCREENCLIP_KEY "@CPACK_PACKAGE_INSTALL_REGISTRY_KEY@"
!define SNOW_SHOT_SCREENCLIP_ROOT "Software"
!define MUI_LANGDLL_REGISTRY_KEY "Software\@CPACK_PACKAGE_VENDOR@\@CPACK_PACKAGE_INSTALL_REGISTRY_KEY@"
@CPACK_NSIS_DEFINES@
]=])
set(_snow_nsis_init "Function .onInit\n")
string(FIND "${_snow_nsis_template}" "${_snow_nsis_init}" _snow_nsis_init_position)
if(_snow_nsis_init_position EQUAL -1)
    message(FATAL_ERROR "The CPack NSIS .onInit hook changed; review the running-app guard.")
endif()
string(REPLACE "${_snow_nsis_init}" [=[Function .onInit
  !insertmacro SnowShotLanguageContext
  !insertmacro SnowShotCheckArchitecture
  SetRegView 64
  !insertmacro SnowShotRestoreInstallDirectory "Software\@CPACK_PACKAGE_VENDOR@\@CPACK_PACKAGE_INSTALL_REGISTRY_KEY@" "@CPACK_NSIS_INSTALL_ROOT@\@CPACK_PACKAGE_INSTALL_DIRECTORY@"
  !insertmacro MUI_LANGDLL_DISPLAY
  Push $0
  ReadRegStr $0 HKLM "Software\@CPACK_PACKAGE_VENDOR@\@CPACK_PACKAGE_INSTALL_REGISTRY_KEY@" ""
  StrCmp $0 "" +3
    Push "$0"
    Call SnowShotEnsureInstallationClosed
  ReadRegStr $0 HKCU "Software\@CPACK_PACKAGE_VENDOR@\@CPACK_PACKAGE_INSTALL_REGISTRY_KEY@" ""
  StrCmp $0 "" +3
    Push "$0"
    Call SnowShotEnsureInstallationClosed
  Pop $0
]=] _snow_nsis_template "${_snow_nsis_template}")
# Restrict the wizard to languages with complete Snow Shot catalogs.
string(REGEX MATCHALL "!insertmacro MUI_LANGUAGE \"[A-Za-z]+\"[^\n]*" _snow_nsis_languages
    "${_snow_nsis_template}")
if(NOT _snow_nsis_languages)
    message(FATAL_ERROR "The CPack NSIS language declarations changed.")
endif()
foreach(_snow_nsis_language IN LISTS _snow_nsis_languages)
    string(REPLACE "${_snow_nsis_language}" "" _snow_nsis_template "${_snow_nsis_template}")
endforeach()
snow_shot_nsis_replace(";Languages" ";Languages\n  !insertmacro SnowShotInstallerLanguages")
snow_shot_nsis_replace("!insertmacro MUI_RESERVEFILE_INSTALLOPTIONS"
    "!insertmacro MUI_RESERVEFILE_INSTALLOPTIONS\n  !insertmacro MUI_RESERVEFILE_LANGDLL")
string(FIND "${_snow_nsis_template}" "Function un.onInit\n" _snow_nsis_uninit_start)
if(_snow_nsis_uninit_start EQUAL -1)
    message(FATAL_ERROR "The CPack NSIS un.onInit hook changed.")
endif()
string(SUBSTRING "${_snow_nsis_template}" ${_snow_nsis_uninit_start} -1 _snow_nsis_uninit)
string(FIND "${_snow_nsis_uninit}" "FunctionEnd" _snow_nsis_uninit_end)
if(_snow_nsis_uninit_end EQUAL -1)
    message(FATAL_ERROR "The CPack NSIS un.onInit terminator changed.")
endif()
math(EXPR _snow_nsis_uninit_length "${_snow_nsis_uninit_end} + 11")
string(SUBSTRING "${_snow_nsis_uninit}" 0 ${_snow_nsis_uninit_length} _snow_nsis_uninit)
string(REPLACE "Function un.onInit\n" "Function un.onInit\n  SetRegView 64\n"
    _snow_nsis_localized_uninit "${_snow_nsis_uninit}")
string(REPLACE "FunctionEnd" "  !insertmacro MUI_UNGETLANGUAGE\nFunctionEnd"
    _snow_nsis_localized_uninit "${_snow_nsis_localized_uninit}")
snow_shot_nsis_replace("${_snow_nsis_uninit}" "${_snow_nsis_localized_uninit}")
snow_shot_nsis_replace([=["$1 is already installed. $\n$\nDo you want to uninstall the old version before installing the new one?"]=]
    [=["$(SnowShotUpgradePrompt)"]=])
snow_shot_nsis_replace([=["Uninstall failed."]=] [=["$(SnowShotUninstallFailed)"]=])
snow_shot_nsis_replace("  !insertmacro MUI_PAGE_DIRECTORY"
    [=[  !insertmacro SnowShotInstallDirectoryPage "@CPACK_PACKAGE_INSTALL_DIRECTORY@"]=])
snow_shot_nsis_replace([=["Install Options" "Choose options for installing @CPACK_NSIS_PACKAGE_NAME@"]=]
    [=["$(SnowShotOptionsTitle)" "$(SnowShotOptionsDescription)"]=])
snow_shot_nsis_replace("Function InstallOptionsPage\n" [=[Function InstallOptionsPage
  !insertmacro MUI_INSTALLOPTIONS_WRITE "NSIS.InstallOptions.ini" "Field 1" "Text" "$(SnowShotPathDescription)"
  !insertmacro MUI_INSTALLOPTIONS_WRITE "NSIS.InstallOptions.ini" "Field 2" "Text" "$(SnowShotPathNone)"
  !insertmacro MUI_INSTALLOPTIONS_WRITE "NSIS.InstallOptions.ini" "Field 3" "Text" "$(SnowShotPathAll)"
  !insertmacro MUI_INSTALLOPTIONS_WRITE "NSIS.InstallOptions.ini" "Field 4" "Text" "$(SnowShotPathCurrent)"
  !insertmacro MUI_INSTALLOPTIONS_WRITE "NSIS.InstallOptions.ini" "Field 5" "Text" "$(SnowShotDesktopIcon)"
]=])
# Extract options even when PATH changes are disabled. Initialize the default only
# once, so returning to the page does not overwrite an unchecked shortcut choice.
snow_shot_nsis_replace([=[  StrCmp "@CPACK_NSIS_MODIFY_PATH@" "ON" 0 noOptionsPage]=] "")
snow_shot_nsis_replace([=[    !insertmacro MUI_INSTALLOPTIONS_EXTRACT "NSIS.InstallOptions.ini"]=]
    [=[    !insertmacro MUI_INSTALLOPTIONS_EXTRACT "NSIS.InstallOptions.ini"
    !insertmacro MUI_INSTALLOPTIONS_WRITE "NSIS.InstallOptions.ini" "Field 5" "State" "1"]=])
if(NOT CPACK_NSIS_MODIFY_PATH)
    # Keep CPack's state fields for registry bookkeeping, but display only the
    # shortcut checkbox. Fields beyond NumFields remain readable in the INI.
    snow_shot_nsis_replace([=["Field 5"]=] [=["Field 1"]=])
    snow_shot_nsis_replace([=[    !insertmacro MUI_INSTALLOPTIONS_WRITE "NSIS.InstallOptions.ini" "Field 1" "State" "1"]=]
        [=[    !insertmacro MUI_INSTALLOPTIONS_WRITE "NSIS.InstallOptions.ini" "Settings" "NumFields" "1"
    !insertmacro MUI_INSTALLOPTIONS_WRITE "NSIS.InstallOptions.ini" "Field 1" "Type" "CheckBox"
    !insertmacro MUI_INSTALLOPTIONS_WRITE "NSIS.InstallOptions.ini" "Field 1" "Bottom" "12"
    !insertmacro MUI_INSTALLOPTIONS_WRITE "NSIS.InstallOptions.ini" "Field 1" "State" "1"]=])
endif()
snow_shot_nsis_replace([=["Set install registry entry: '$1' to '$0'"]=]
    [=["$(SnowShotRegistryEntry)"]=])
snow_shot_nsis_replace([=["Selected environment for all users"]=] [=["$(SnowShotEnvironmentAll)"]=])
snow_shot_nsis_replace([=["Selected environment for current user only."]=]
    [=["$(SnowShotEnvironmentCurrent)"]=])
snow_shot_nsis_replace([=["Download failed: $1"]=] [=["$(SnowShotDownloadFailed)"]=])
snow_shot_nsis_replace([=[$STARTMENU_FOLDER\Uninstall.lnk]=]
    [=[$STARTMENU_FOLDER\$(SnowShotUninstallShortcut).lnk]=])
snow_shot_nsis_replace([=[CreateShortCut "$SMPROGRAMS\$STARTMENU_FOLDER\$(SnowShotUninstallShortcut).lnk"]=]
    [=[!insertmacro SnowShotDeleteUninstallShortcuts "$SMPROGRAMS\$STARTMENU_FOLDER"
  CreateShortCut "$SMPROGRAMS\$STARTMENU_FOLDER\$(SnowShotUninstallShortcut).lnk"]=])
snow_shot_nsis_replace([=[Delete "$SMPROGRAMS\$MUI_TEMP\Uninstall.lnk"]=]
    [=[!insertmacro SnowShotDeleteUninstallShortcuts "$SMPROGRAMS\$MUI_TEMP"]=])
# Carry upgrade intent through the old uninstaller; final uninstall removes startup registrations.
snow_shot_nsis_replace([=[  Push "UninstallString"
  Push "$\"$INSTDIR\@CPACK_NSIS_UNINSTALL_NAME@.exe$\""
  Call ConditionalAddToRegistry]=] [=[  Push "UninstallString"
  Push "$\"$INSTDIR\@CPACK_NSIS_UNINSTALL_NAME@.exe$\""
  Call ConditionalAddToRegistry
  Push "QuietUninstallString"
  Push "$\"$INSTDIR\@CPACK_NSIS_UNINSTALL_NAME@.exe$\" /S"
  Call ConditionalAddToRegistry]=])
snow_shot_nsis_replace([=[ExecWait '"$0" /S _?=$3']=]
    [=[StrCpy $SnowShotPreviousRoot $3
  Push $3
  Call SnowShotPrepareUpgradeHelper
  ClearErrors
  ExecWait '"$0" /S /SNOWUPGRADE _?=$3' $2
  IfErrors snowPreviousUninstallFailed
  StrCmp $2 0 snowPreviousUninstallDone
snowPreviousUninstallFailed:
  Call SnowShotRestoreUpgradeHelper
  Goto uninst_failed
snowPreviousUninstallDone:
  StrCpy $SnowShotUpgradeHelperRoot ""
  StrCpy $SnowShotUpgradeHelperBackup ""
  ClearErrors]=])
snow_shot_nsis_replace("@CPACK_NSIS_INSTALLER_MUI_FINISHPAGE_RUN_CODE@" [=[
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_FUNCTION SnowShotLaunchDesktop
]=])
# Future self-updates can add files that this uninstaller did not know at build time.
# The shared ownership-cleanup sequence treats missing components of a partial
# installation like any other missing file, so uninstallation still completes.
snow_shot_nsis_replace("@CPACK_NSIS_DELETE_FILES@" [=[
  !insertmacro SnowShotUninstallOwnedCleanup
  !insertmacro SnowShotScreenClip "remove" "${SNOW_SHOT_SCREENCLIP_ROOT}"
@CPACK_NSIS_DELETE_FILES@
]=])
# Keep CPack's staged inventory for uninstall generation and installed-size
# metadata. Only replace the transfer of those same files during installation.
snow_shot_nsis_replace("@CPACK_NSIS_FULL_INSTALL@" [=[
!ifdef SNOW_SHOT_PAYLOAD_ARCHIVE
  !insertmacro SnowShotInstallPayload
!else
!ifdef SNOW_SHOT_REQUIRE_7Z_PAYLOAD
  !error "Create the installer payload with scripts/package-snow-shot.ps1, or configure SNOW_SHOT_USE_7Z_PAYLOAD=OFF for stock NSIS packaging."
!else
@CPACK_NSIS_FULL_INSTALL@
!endif
!endif
]=])
if(NOT SNOW_SHOT_NSIS_DIRECTORY)
    set(SNOW_SHOT_NSIS_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/snow-shot-nsis")
endif()
file(MAKE_DIRECTORY "${SNOW_SHOT_NSIS_DIRECTORY}")
# NSIS otherwise interprets CPack's UTF-8 filenames using the host ANSI code
# page. Match the decoder's Unicode paths, including generated uninstall names.
string(ASCII 239 187 191 _snow_nsis_utf8_bom)
string(REGEX REPLACE "^(${_snow_nsis_utf8_bom})+" "" _snow_nsis_template "${_snow_nsis_template}")
file(WRITE "${SNOW_SHOT_NSIS_DIRECTORY}/NSIS.template.in"
    "${_snow_nsis_utf8_bom}${_snow_nsis_template}")
list(PREPEND CMAKE_MODULE_PATH "${SNOW_SHOT_NSIS_DIRECTORY}")
cmake_path(CONVERT "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/ScreenClip.nsh"
    TO_NATIVE_PATH_LIST _snow_nsis_screenclip_native NORMALIZE)
set(_snow_nsis_guard "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/RunningApplication.nsh")
cmake_path(NATIVE_PATH _snow_nsis_guard NORMALIZE _snow_nsis_guard_native)
set(_snow_nsis_launch "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/InstallerLaunch.nsh")
cmake_path(NATIVE_PATH _snow_nsis_launch NORMALIZE _snow_nsis_launch_native)
set(_snow_nsis_owned_cleanup "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/OwnedCleanup.nsh")
cmake_path(NATIVE_PATH _snow_nsis_owned_cleanup NORMALIZE _snow_nsis_owned_cleanup_native)
set(_snow_nsis_upgrade_helper "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/UpgradeHelper.nsh")
cmake_path(NATIVE_PATH _snow_nsis_upgrade_helper NORMALIZE _snow_nsis_upgrade_helper_native)
set(_snow_nsis_localization "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/InstallerLanguages.nsh")
cmake_path(NATIVE_PATH _snow_nsis_localization NORMALIZE _snow_nsis_localization_native)
set(_snow_nsis_directory "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/InstallDirectory.nsh")
cmake_path(NATIVE_PATH _snow_nsis_directory NORMALIZE _snow_nsis_directory_native)
set(_snow_nsis_architecture "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/InstallerArchitecture.nsh")
cmake_path(NATIVE_PATH _snow_nsis_architecture NORMALIZE _snow_nsis_architecture_native)
set(_snow_nsis_payload "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/InstallerPayload.nsh")
cmake_path(NATIVE_PATH _snow_nsis_payload NORMALIZE _snow_nsis_payload_native)
if(NOT CPACK_SNOW_SHOT_NSIS_PICKER_DIR)
    # The NSIS stub is x86 even in x64 and ARM64 packages. Build its plug-in
    # separately from the application so both editions can use the same DLL.
    set(_snow_picker_source "${CMAKE_CURRENT_LIST_DIR}/../snow_shot/packaging/folder-picker")
    set(_snow_picker_build "${CMAKE_BINARY_DIR}/snow-shot-nsis-folder-picker")
    set(_snow_picker_generator "Visual Studio 18 2026")
    set(_snow_picker_instance)
    if(CMAKE_GENERATOR MATCHES "^Visual Studio")
        set(_snow_picker_generator "${CMAKE_GENERATOR}")
        if(CMAKE_GENERATOR_INSTANCE)
            set(_snow_picker_instance "-DCMAKE_GENERATOR_INSTANCE=${CMAKE_GENERATOR_INSTANCE}")
        endif()
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_snow_picker_source}/CMakeLists.txt" "${_snow_picker_source}/folderpicker.cpp"
        "${_snow_picker_source}/nsisstack.h" "${_snow_picker_source}/protocol.cpp"
        "${_snow_picker_source}/../../include/snow_shot/platform/windows/screenclipregistry.h"
        "${_snow_picker_source}/../../src/platform/windows/screenclipregistry.cpp")
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${_snow_picker_source}" -B "${_snow_picker_build}"
        -G "${_snow_picker_generator}" -A Win32 ${_snow_picker_instance}
        COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${_snow_picker_build}" --config Release
        COMMAND_ERROR_IS_FATAL ANY)
    set(CPACK_SNOW_SHOT_NSIS_PICKER_DIR "${_snow_picker_build}/Release")
endif()
cmake_path(NATIVE_PATH CPACK_SNOW_SHOT_NSIS_PICKER_DIR NORMALIZE _snow_nsis_picker_native)
if(NOT SNOW_WINDOWS_ARCHITECTURE)
    set(SNOW_WINDOWS_ARCHITECTURE x64)
endif()
string(APPEND CPACK_NSIS_DEFINES "\nVar SnowShotPreviousRoot\nUnicode true\n!include \"${_snow_nsis_guard_native}\"\n"
    "!addplugindir /x86-unicode \"${_snow_nsis_picker_native}\"\n"
    "!include \"${_snow_nsis_screenclip_native}\"\n"
    "!include \"${_snow_nsis_launch_native}\"\n"
    "!include \"${_snow_nsis_owned_cleanup_native}\"\n"
    "!include \"${_snow_nsis_upgrade_helper_native}\"\n"
    "!include \"${_snow_nsis_directory_native}\"\n"
    "!include \"${_snow_nsis_localization_native}\"\n"
    "!include \"${_snow_nsis_payload_native}\"\n"
    "!define SNOW_SHOT_INSTALLER_ARCHITECTURE \"${SNOW_WINDOWS_ARCHITECTURE}\"\n"
    "!include \"${_snow_nsis_architecture_native}\"\n"
    "!define MUI_LANGDLL_REGISTRY_ROOT SHCTX\n"
    "!define MUI_LANGDLL_REGISTRY_VALUENAME \"InstallerLanguage\"\n")
# MUI normally saves on the visible progress page; also persist silent installs.
string(APPEND CPACK_NSIS_EXTRA_INSTALL_COMMANDS "\n!insertmacro MUI_LANGDLL_SAVELANGUAGE\n")
set(CPACK_NSIS_EXTRA_PREINSTALL_COMMANDS
    "Push \"$INSTDIR\"\nCall SnowShotEnsureInstallationClosed")
# OwnedCleanup guards before deletion; a second check after deletion is too late.
set(CPACK_NSIS_EXTRA_UNINSTALL_COMMANDS "")

string(APPEND CPACK_NSIS_EXTRA_INSTALL_COMMANDS [=[
  StrCmp $SnowShotPreviousRoot "" snowStartupMigrated
  StrCmp $SnowShotPreviousRoot $INSTDIR snowStartupMigrated
  ClearErrors
  ExecWait '"$INSTDIR\bin\snow-shot-updater.exe" --migrate-startup --previous "$SnowShotPreviousRoot" --target "$INSTDIR"' $0
  IfErrors snowStartupMigrationFailed
  StrCmp $0 0 snowStartupMigrated
snowStartupMigrationFailed:
  MessageBox MB_OK|MB_ICONSTOP "$(SnowShotStartupCleanupFailed)" /SD IDOK
  SetErrorLevel 13
  Abort
snowStartupMigrated:
  !insertmacro SnowShotScreenClip "install" "${SNOW_SHOT_SCREENCLIP_ROOT}"
]=])
