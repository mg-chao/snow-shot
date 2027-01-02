; SPDX-License-Identifier: GPL-3.0-or-later
; Windows owns the user's choice. The desktop app and plug-in share registration policy.
!macro SnowShotScreenClip Operation Software
  Push $0
  ${If} ${ShellVarContextAll}
    StrCpy $0 "machine"
  ${Else}
    StrCpy $0 "user"
  ${EndIf}
  SnowShotProtocol::Apply "${Operation}" "$0" "${Software}" "${SNOW_SHOT_SCREENCLIP_KEY}" \
      "${SNOW_SHOT_INSTALLER_PRODUCT_NAME}" "${SNOW_SHOT_INSTALLER_EXECUTABLE}" \
      "$INSTDIR" ""
  Pop $0
  ; Optional association. Keep installing or uninstalling even when the registry is locked.
  ${If} $0 == "failed"
    DetailPrint "$(SnowShotScreenClipFailed)"
  ${EndIf}
  Pop $0
!macroend
