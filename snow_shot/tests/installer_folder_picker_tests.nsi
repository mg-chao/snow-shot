Unicode true
Name "Snow Shot folder picker test"
OutFile "${OUTPUT}"
RequestExecutionLevel user
InstallDir "${DEFAULT_DIRECTORY}"

!include "MUI.nsh"
!include "${PACKAGING}\InstallDirectory.nsh"
!addplugindir /x86-unicode "${PICKER_DIRECTORY}"
!insertmacro MUI_PAGE_WELCOME
!insertmacro SnowShotInstallDirectoryPage "SnowShot"
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Section
SectionEnd
