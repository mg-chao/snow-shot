; SPDX-License-Identifier: GPL-3.0-or-later
Unicode true
Name "Snow Shot screen clipping registration test"
OutFile "${OUTPUT}"
SilentInstall silent
RequestExecutionLevel user
!addplugindir /x86-unicode "${PLUGIN_DIR}"
!include "LogicLib.nsh"
LangString SnowShotScreenClipFailed 1033 "Registration unavailable"
!include "..\packaging\ScreenClip.nsh"

!define ROOT "Software\SnowShotInstallerTests\${TEST_ID}"
!define CAPABILITIES "${ROOT}\Snow Apps\${SNOW_SHOT_SCREENCLIP_KEY}.ScreenClip\Capabilities"
!define PROGID "${SNOW_SHOT_SCREENCLIP_KEY}.ScreenClip"
!define CLASS_KEY "${ROOT}\Classes\${PROGID}"
!define COMMAND "${CLASS_KEY}\shell\open\command"

Section
  SetRegView 64
  SetShellVarContext current
  SetErrorLevel 1
  StrCpy $INSTDIR "$EXEDIR\first install"
  !insertmacro SnowShotScreenClip "install" "${ROOT}"
  ReadRegStr $0 SHCTX "${ROOT}\RegisteredApplications" "${SNOW_SHOT_SCREENCLIP_KEY}"
  StrCmp $0 "${CAPABILITIES}" 0 done
  ReadRegStr $0 SHCTX "${CAPABILITIES}\URLAssociations" "ms-screenclip"
  StrCmp $0 "${PROGID}" 0 done
  ReadRegStr $0 SHCTX "${COMMAND}" ""
  StrCmp $0 '"$INSTDIR\bin\${SNOW_SHOT_INSTALLER_EXECUTABLE}.exe" --screenclip "%1"' 0 done

  ; An old installer must not remove the newer installation's command.
  SetErrorLevel 2
  StrCpy $INSTDIR "$EXEDIR\second install"
  !insertmacro SnowShotScreenClip "install" "${ROOT}"
  StrCpy $INSTDIR "$EXEDIR\first install"
  !insertmacro SnowShotScreenClip "remove" "${ROOT}"
  ReadRegStr $0 SHCTX "${COMMAND}" ""
  StrCmp $0 '"$EXEDIR\second install\bin\${SNOW_SHOT_INSTALLER_EXECUTABLE}.exe" --screenclip "%1"' 0 done

  ; Another command using the same binary is not the screenshot handler.
  StrCpy $INSTDIR "$EXEDIR\second install"
  SetErrorLevel 3
  WriteRegStr SHCTX "${COMMAND}" "" '"$INSTDIR\bin\${SNOW_SHOT_INSTALLER_EXECUTABLE}.exe" "%1"'
  !insertmacro SnowShotScreenClip "remove" "${ROOT}"
  ReadRegStr $0 SHCTX "${COMMAND}" ""
  StrCmp $0 '"$INSTDIR\bin\${SNOW_SHOT_INSTALLER_EXECUTABLE}.exe" "%1"' 0 done
  ReadRegStr $0 SHCTX "${ROOT}\RegisteredApplications" "${SNOW_SHOT_SCREENCLIP_KEY}"
  StrCmp $0 "${CAPABILITIES}" 0 done

  ; A fresh install always republishes the current command under its own ID.
  SetErrorLevel 4
  !insertmacro SnowShotScreenClip "install" "${ROOT}"
  ReadRegStr $0 SHCTX "${COMMAND}" ""
  StrCmp $0 '"$INSTDIR\bin\${SNOW_SHOT_INSTALLER_EXECUTABLE}.exe" --screenclip "%1"' 0 done
  SetErrorLevel 5
  !insertmacro SnowShotScreenClip "remove" "${ROOT}"
  ClearErrors
  ReadRegStr $0 SHCTX "${COMMAND}" ""
  IfErrors 0 done
  ClearErrors
  ReadRegStr $0 SHCTX "${ROOT}\RegisteredApplications" "${SNOW_SHOT_SCREENCLIP_KEY}"
  IfErrors 0 done
  ClearErrors
  ReadRegStr $0 SHCTX "${CAPABILITIES}\URLAssociations" "ms-screenclip"
  IfErrors 0 done
  SetErrorLevel 0
done:
  DeleteRegKey SHCTX "${ROOT}"
SectionEnd
