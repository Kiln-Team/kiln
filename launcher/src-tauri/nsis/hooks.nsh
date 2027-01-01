; Kiln Launcher installer hooks (tauri.conf.json bundle.windows.nsis.installerHooks).
;
; A pack-page installer leaves its own file name beside the launcher. Crucible reads
; crucible-resume.txt once at the next start (kiln_manage::crucible::links::RESUME_FILE).
;
; Tauri includes FileAssociation.nsh before this file. Override its macros: the
; upstream install overwrites its backup on every update, and uninstall restores
; it even if another program owns the extension now. SHCTX follows install scope
; (HKCU for our currentUser installer). UserChoice is never read or written.
!include LogicLib.nsh

!define KILN_FILETYPE_ICONS "${__FILEDIR__}/../icons/filetypes"
!define KILN_MOD_PROGID "Kiln Mod"
!define KILN_PACK_PROGID "Crucible Modpack"

!macro KILN_ASSOC_CHANGED
  ; SHCNE_ASSOCCHANGED, SHCNF_FLUSH; both item pointers are NULL.
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0x1000, p 0, p 0)'
!macroend

!macro KILN_DELETE_VALUE_IF_EQUAL KEY NAME VALUE
  ReadRegStr $R0 SHCTX "${KEY}" "${NAME}"
  ${If} $R0 == "${VALUE}"
    DeleteRegValue SHCTX "${KEY}" "${NAME}"
  ${EndIf}
!macroend

!ifmacrodef APP_ASSOCIATE
  !macroundef APP_ASSOCIATE
!endif
!macro APP_ASSOCIATE EXT FILECLASS DESCRIPTION ICON COMMANDTEXT COMMAND
  ; Do not repurpose an existing ProgID belonging to another command.
  ReadRegStr $R1 SHCTX "Software\Classes\${FILECLASS}\shell\open\command" ""
  ${If} $R1 == ""
    StrCpy $R1 `${COMMAND}`
  ${EndIf}
  ${If} $R1 == `${COMMAND}`
    ${If} "${EXT}" == "kiln"
      StrCpy $R2 "application/vnd.kiln.mod+zip"
      StrCpy $R3 "$\"$INSTDIR\filetypes\kiln-mod.ico$\",0"
    ${Else}
      StrCpy $R2 "application/vnd.kiln.pack+zip"
      StrCpy $R3 "$\"$INSTDIR\filetypes\kiln-pack.ico$\",0"
    ${EndIf}
    ReadRegStr $R0 SHCTX "Software\Classes\.${EXT}" ""
    ${If} $R0 == ""
      WriteRegStr SHCTX "Software\Classes\.${EXT}" "" "${FILECLASS}"
    ${EndIf}
    ; Leave a legacy Tauri backup intact; never back up our own ProgID on update.
    WriteRegStr SHCTX "Software\Classes\${FILECLASS}" "" `${DESCRIPTION}`
    WriteRegStr SHCTX "Software\Classes\${FILECLASS}\DefaultIcon" "" "$R3"
    WriteRegStr SHCTX "Software\Classes\${FILECLASS}\shell" "" "open"
    WriteRegStr SHCTX "Software\Classes\${FILECLASS}\shell\open" "" `${COMMANDTEXT}`
    WriteRegStr SHCTX "Software\Classes\${FILECLASS}\shell\open\command" "" `${COMMAND}`
    ClearErrors
    ReadRegStr $R0 SHCTX "Software\Classes\.${EXT}\OpenWithProgids" "${FILECLASS}"
    ${If} ${Errors}
      WriteRegStr SHCTX "Software\Classes\.${EXT}\OpenWithProgids" "${FILECLASS}" ""
      WriteRegStr SHCTX "Software\Classes\${FILECLASS}" "Kiln.OpenWithAdded" "1"
    ${EndIf}
    ClearErrors
    ReadRegStr $R0 SHCTX "Software\Classes\.${EXT}" "Content Type"
    ${If} ${Errors}
      WriteRegStr SHCTX "Software\Classes\.${EXT}" "Content Type" "$R2"
      WriteRegStr SHCTX "Software\Classes\${FILECLASS}" "Kiln.ContentTypeAdded" "1"
    ${EndIf}
  ${EndIf}
!macroend

!ifmacrodef APP_UNASSOCIATE
  !macroundef APP_UNASSOCIATE
!endif
!macro APP_UNASSOCIATE EXT FILECLASS
  ReadRegStr $R1 SHCTX "Software\Classes\${FILECLASS}\shell\open\command" ""
  ${If} $R1 == "$\"$INSTDIR\${MAINBINARYNAME}.exe$\" $\"%1$\""
    ${If} "${EXT}" == "kiln"
      StrCpy $R2 "application/vnd.kiln.mod+zip"
      StrCpy $R3 "Kiln mod"
      StrCpy $R4 "$\"$INSTDIR\filetypes\kiln-mod.ico$\",0"
    ${Else}
      StrCpy $R2 "application/vnd.kiln.pack+zip"
      StrCpy $R3 "Crucible modpack"
      StrCpy $R4 "$\"$INSTDIR\filetypes\kiln-pack.ico$\",0"
    ${EndIf}
    ReadRegStr $R0 SHCTX "Software\Classes\.${EXT}" ""
    ${If} $R0 == "${FILECLASS}"
      ReadRegStr $R0 SHCTX "Software\Classes\.${EXT}" "${FILECLASS}_backup"
      ; Older Tauri updates may already have saved a self-reference. Never restore it.
      ${If} $R0 == "${FILECLASS}"
        StrCpy $R0 ""
      ${EndIf}
      ${If} $R0 == ""
        DeleteRegValue SHCTX "Software\Classes\.${EXT}" ""
      ${Else}
        WriteRegStr SHCTX "Software\Classes\.${EXT}" "" "$R0"
      ${EndIf}
    ${EndIf}
    DeleteRegValue SHCTX "Software\Classes\.${EXT}" "${FILECLASS}_backup"
    ReadRegStr $R0 SHCTX "Software\Classes\${FILECLASS}" "Kiln.OpenWithAdded"
    ${If} $R0 == "1"
      !insertmacro KILN_DELETE_VALUE_IF_EQUAL "Software\Classes\.${EXT}\OpenWithProgids" "${FILECLASS}" ""
    ${EndIf}
    ReadRegStr $R0 SHCTX "Software\Classes\${FILECLASS}" "Kiln.ContentTypeAdded"
    ${If} $R0 == "1"
      !insertmacro KILN_DELETE_VALUE_IF_EQUAL "Software\Classes\.${EXT}" "Content Type" "$R2"
    ${EndIf}
    DeleteRegValue SHCTX "Software\Classes\${FILECLASS}" "Kiln.OpenWithAdded"
    DeleteRegValue SHCTX "Software\Classes\${FILECLASS}" "Kiln.ContentTypeAdded"
    DeleteRegValue SHCTX "Software\Classes\${FILECLASS}\shell\open\command" ""
    !insertmacro KILN_DELETE_VALUE_IF_EQUAL "Software\Classes\${FILECLASS}\shell\open" "" "Open with ${PRODUCTNAME}"
    !insertmacro KILN_DELETE_VALUE_IF_EQUAL "Software\Classes\${FILECLASS}\shell" "" "open"
    !insertmacro KILN_DELETE_VALUE_IF_EQUAL "Software\Classes\${FILECLASS}\DefaultIcon" "" "$R4"
    !insertmacro KILN_DELETE_VALUE_IF_EQUAL "Software\Classes\${FILECLASS}" "" "$R3"
    DeleteRegKey /ifempty SHCTX "Software\Classes\${FILECLASS}\shell\open\command"
    DeleteRegKey /ifempty SHCTX "Software\Classes\${FILECLASS}\shell\open"
    DeleteRegKey /ifempty SHCTX "Software\Classes\${FILECLASS}\shell"
    DeleteRegKey /ifempty SHCTX "Software\Classes\${FILECLASS}\DefaultIcon"
    DeleteRegKey /ifempty SHCTX "Software\Classes\${FILECLASS}"
    DeleteRegKey /ifempty SHCTX "Software\Classes\.${EXT}\OpenWithProgids"
    DeleteRegKey /ifempty SHCTX "Software\Classes\.${EXT}"
  ${EndIf}
!macroend

; Tauri's check says "Kiln Launcher is running!" whatever program holds the launcher's file (an editor, a backup, an
; antivirus). Windows' Restart Manager, which it asks, also knows that program's name: say it. The rest is Tauri's own macro
; (@tauri-apps/cli 2.12.4's utils.nsh, included before this file), and so are its sentences when Windows names nobody else.
; Another CLI: compare its macro with this one (launcher/unit/setup-hook.test.ts asks for it).
;
; $R4: the other programs that hold the file of this session, "" when Windows names none.
!macro KILN_HOLDERS SESSION PRODUCT
  StrCpy $R4 ""
  ; room for eight RM_PROCESS_INFO of 668 bytes: id and start time (12), name (256 letters), and what is not read here
  System::Alloc 5344
  Pop $R5
  System::Call 'RSTRTMGR::RmGetList(p ${SESSION}, *i .r1, *i 8 r2, p R5, *i .r3) i .r0'
  ${If} $0 = 0
    ${For} $R6 1 $2
      IntOp $R7 $R6 - 1
      IntOp $R7 $R7 * 668
      IntOp $R7 $R7 + $R5
      System::Call '*$R7(&v12, &w256 .R8)'
      ${If} $R8 == "${PRODUCT}"
      ${OrIf} $R8 == ""
        ; the launcher itself, or no name
      ${ElseIf} $R4 == ""
        StrCpy $R4 "$R8"
      ${Else}
        StrCpy $R4 "$R4, $R8"
      ${EndIf}
    ${Next}
  ${EndIf}
  System::Free $R5
!macroend

!ifmacrodef CheckIfAppIsRunning
  !macroundef CheckIfAppIsRunning
!endif
!macro CheckIfAppIsRunning executablePath productName
  !insertmacro RestartManager_StartSession $R0
  ${If} $R0 != ""
    !insertmacro RestartManager_RegisterFile $R0 "${executablePath}"
    ${If} $0 = 0
      System::Call 'RSTRTMGR::RmGetList(p R0, *i .r1, *i .r2, p 0, *i .r3) i .r0'
      ${If} $0 = 234 ; ERROR_MORE_DATA: somebody holds it
        !insertmacro KILN_HOLDERS $R0 "${productName}"
        ${If} $R4 == ""
          nsis_tauri_utils::StrReplace "$(appRunning)" "{{product_name}}" "${productName}"
          Pop $R1
          nsis_tauri_utils::StrReplace "$(appRunningOkKill)" "{{product_name}}" "${productName}"
          Pop $R2
          nsis_tauri_utils::StrReplace "$(failedToKillApp)" "{{product_name}}" "${productName}"
          Pop $R3
        ${Else}
          StrCpy $R1 "${productName}'s file is in use by: $R4. Please close it first then try again."
          StrCpy $R2 "${productName}'s file is in use by: $R4.$\n$\nClick OK to close it now. Anything not saved in it may be lost.$\nClick Cancel to close it yourself, then try again."
          StrCpy $R3 "${productName}'s file is in use by: $R4. It could not be closed. Please close it yourself first then try again."
        ${EndIf}
        ${IfNot} ${Silent}
        ${AndIf} $PassiveMode != 1
          ${If} ${Cmd} `MessageBox MB_OKCANCEL $R2 IDCANCEL`
            !insertmacro RestartManager_EndSession $R0
            Abort $R1
          ${EndIf}
        ${EndIf}
        System::Call 'RSTRTMGR::RmShutdown(p R0, i ${RmForceShutdown}, p 0) i .r0'
        ${If} $0 <> 0
          !insertmacro RestartManager_EndSession $R0
          ${If} ${Silent}
            System::Call 'kernel32::AttachConsole(i -1)i.r0'
            ${If} $0 != 0
              System::Call 'kernel32::GetStdHandle(i -11)i.r0'
              System::call 'kernel32::SetConsoleTextAttribute(i r0, i 0x0004)' ; red
              FileWrite $0 "$R1$\n"
            ${EndIf}
            Abort
          ${EndIf}
          Abort $R3
        ${EndIf}
      ${EndIf}
    ${EndIf}
    !insertmacro RestartManager_EndSession $R0
  ${EndIf}
!macroend

!macro NSIS_HOOK_POSTINSTALL
  ClearErrors
  FileOpen $0 "$INSTDIR\crucible-resume.txt" w
  IfErrors +3
  FileWrite $0 "$EXEFILE"
  FileClose $0
  SetOutPath "$INSTDIR\filetypes"
  File "${KILN_FILETYPE_ICONS}/kiln-mod.ico"
  File "${KILN_FILETYPE_ICONS}/kiln-pack.ico"
  SetOutPath "$INSTDIR"
  !insertmacro KILN_ASSOC_CHANGED
!macroend

!macro NSIS_HOOK_PREUNINSTALL
  Delete "$INSTDIR\crucible-resume.txt"
!macroend

; Postuninstall: a stopped uninstall (the launcher is running) leaves the icons.
!macro NSIS_HOOK_POSTUNINSTALL
  Delete "$INSTDIR\filetypes\kiln-mod.ico"
  Delete "$INSTDIR\filetypes\kiln-pack.ico"
  RMDir "$INSTDIR\filetypes"
  RMDir "$INSTDIR"
  !insertmacro KILN_ASSOC_CHANGED
!macroend
