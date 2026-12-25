!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "Win\COM.nsh"
!include "Win\Propkey.nsh"
!include "FileFunc.nsh"

RequestExecutionLevel admin

!macro DemoteShortCut target
    !insertmacro ComHlpr_CreateInProcInstance ${CLSID_ShellLink} ${IID_IShellLink} r0 ""
    ${If} $0 <> 0
        ${IUnknown::QueryInterface} $0 '("${IID_IPersistFile}",.r1)'
        ${If} $1 P<> 0
            ${IPersistFile::Load} $1 '("${target}",1)'
            ${IUnknown::Release} $1 ""
        ${EndIf}
        ${IUnknown::QueryInterface} $0 '("${IID_IPropertyStore}",.r1)'
        ${If} $1 P<> 0
            System::Call '*${SYSSTRUCT_PROPERTYKEY}(${PKEY_AppUserModel_StartPinOption})p.r2'
            System::Call '*${SYSSTRUCT_PROPVARIANT}(${VT_UI4},,&i4 ${APPUSERMODEL_STARTPINOPTION_NOPINONINSTALL})p.r3'
            ${IPropertyStore::SetValue} $1 '($2,$3)'

            System::Call '*$2${SYSSTRUCT_PROPERTYKEY}(${PKEY_AppUserModel_ExcludeFromShowInNewInstall})'
            System::Call '*$3${SYSSTRUCT_PROPVARIANT}(${VT_BOOL},,&i2 ${VARIANT_TRUE})'
            ${IPropertyStore::SetValue} $1 '($2,$3)'

            System::Free $2
            System::Free $3
            ${IPropertyStore::Commit} $1 ""
            ${IUnknown::Release} $1 ""
        ${EndIf}
        ${IUnknown::QueryInterface} $0 '("${IID_IPersistFile}",.r1)'
        ${If} $1 P<> 0
            ${IPersistFile::Save} $1 '("${target}",1)'
            ${IUnknown::Release} $1 ""
        ${EndIf}
        ${IUnknown::Release} $0 ""
    ${EndIf}
!macroend

Name "${APPNAME}"
Var StartMenuFolder

InstallDir "$PROGRAMFILES64\${APPNAME}"
SetCompressor /SOLID /FINAL lzma

!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_BITMAP "${HEADER_BITMAP}"
!define MUI_ICON "${INSTALLER_ICON}"
!define MUI_UNICON "${INSTALLER_ICON}"

; /UPDATE (the program updating itself): no questions, the folder of the installed version, the window
; closes when done
Var IsUpdate

!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipPageOnUpdate
!insertmacro MUI_PAGE_STARTMENU Application $StartMenuFolder
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipPageOnUpdate
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

; The version in the file's properties; the update server reads it from there
!ifdef APPVERSION
    VIProductVersion "${APPVERSION}.0"
    VIFileVersion "${APPVERSION}.0"
    VIAddVersionKey /LANG=${LANG_ENGLISH} "ProductName" "${APPNAME}"
    VIAddVersionKey /LANG=${LANG_ENGLISH} "ProductVersion" "${APPVERSION}"
    VIAddVersionKey /LANG=${LANG_ENGLISH} "FileVersion" "${APPVERSION}"
    VIAddVersionKey /LANG=${LANG_ENGLISH} "FileDescription" "${APPNAME} installer"
!endif

Function .onInit
    ${GetParameters} $R0
    ClearErrors
    ${GetOptions} $R0 "/UPDATE" $R1
    ${IfNot} ${Errors}
        StrCpy $IsUpdate 1
        SetRegView 64
        ReadRegStr $R2 HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "InstallLocation"
        SetRegView lastused
        ${If} $R2 != ""
            StrCpy $INSTDIR $R2
        ${EndIf}
    ${EndIf}
FunctionEnd

Function SkipPageOnUpdate
    ${If} $IsUpdate == 1
        Abort
    ${EndIf}
FunctionEnd

; A file in use cannot be deleted, and an uninstaller then has Windows delete it at the next restart: that restart
; would take the newly installed file of the same name with it. So NX Rover is closed first, and afterwards any such
; leftover "delete at restart" for the program's folders is cancelled (ClearPendingDeletes.ps1).
; Own variables, so the helpers leave $0 and the other registers of the install section alone
Var KillResult
Var PowerShell
Var ScriptResult
Var UninstallResult
Var FirewallResult

Function CloseRunningApp
    DetailPrint "Closing ${APPNAME} if it is running..."
    nsExec::Exec '"$SYSDIR\taskkill.exe" /F /T /IM ${EXENAME}.exe'
    Pop $KillResult
    ${If} $KillResult == 0
        ; Give Windows a moment to release the files
        Sleep 1500
    ${EndIf}
FunctionEnd

Function ClearPendingDeletes
    InitPluginsDir
    SetOutPath $PLUGINSDIR
    File "${__FILEDIR__}\ClearPendingDeletes.ps1"
    ; The 64-bit PowerShell; Sysnative is how a 32-bit installer reaches it
    StrCpy $PowerShell "$WINDIR\Sysnative\WindowsPowerShell\v1.0\powershell.exe"
    ${IfNot} ${FileExists} $PowerShell
        StrCpy $PowerShell "$SYSDIR\WindowsPowerShell\v1.0\powershell.exe"
    ${EndIf}
    SetShellVarContext all
    nsExec::ExecToLog '"$PowerShell" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$PLUGINSDIR\ClearPendingDeletes.ps1" "$INSTDIR" "$SMPROGRAMS\${APPNAME}" "$DESKTOP\${APPNAME}.lnk"'
    Pop $ScriptResult
    SetShellVarContext current
FunctionEnd

; WebRTC video comes from the vehicle over UDP, to a port that changes with every connection, so the program itself is
; let in, not a port. Rules Windows made for it before go first: answering its question with "Cancel" leaves one that
; blocks, and a blocking rule wins over this one. Without the Windows firewall (another one, such as ESET, in its
; place) this does nothing, and the installation goes on.
!macro RemoveFirewallRules
    nsExec::ExecToLog '"$SYSDIR\netsh.exe" advfirewall firewall delete rule name=all dir=in protocol=UDP program="$INSTDIR\bin\${EXENAME}.exe"'
    Pop $FirewallResult
!macroend

Function AllowIncomingUdp
    DetailPrint "Allowing incoming UDP for ${APPNAME} in the Windows firewall..."
    !insertmacro RemoveFirewallRules
    nsExec::ExecToLog '"$SYSDIR\netsh.exe" advfirewall firewall add rule name="${APPNAME}" dir=in action=allow protocol=UDP program="$INSTDIR\bin\${EXENAME}.exe" enable=yes profile=any'
    Pop $FirewallResult
    ${If} $FirewallResult != 0
        DetailPrint "The firewall rule was not added ($FirewallResult)"
    ${EndIf}
FunctionEnd

Section "Install" SecMain
    SectionIn RO
    ${If} $IsUpdate == 1
        SetAutoClose true
    ${EndIf}
    Call CloseRunningApp
    DetailPrint "Checking for 64 bit uninstaller"
    SetRegView 64
    ReadRegStr $R0 HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "UninstallString"
    StrCmp $R0 "" doInstall checkUninstaller

checkUninstaller:
    ; Remove quotes from uninstaller path to check if file exists
    StrCpy $R1 $R0 "" 1  ; Skip first quote
    StrLen $R2 $R1
    IntOp $R2 $R2 - 1    ; Remove last quote
    StrCpy $R1 $R1 $R2

    DetailPrint "Checking if uninstaller exists: $R1"
    IfFileExists "$R1" doUninstall cleanupOrphanedRegistry

cleanupOrphanedRegistry:
    DetailPrint "Previous uninstaller not found, cleaning up orphaned registry keys..."
    SetRegView 64
    DeleteRegKey HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}"
    DeleteRegKey HKLM "SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\${EXENAME}.exe"
    Goto doInstall

doUninstall:
    DetailPrint "Uninstalling previous version..."
    ClearErrors
    ; The exit code goes into a variable of its own. Without one, the check below read whatever $0 held before.
    ExecWait "$R0 /S -LEAVE_DATA=1 _?=$INSTDIR" $UninstallResult
    ; Stopping here would leave no way to update: an old uninstaller that cannot be started (blocked by antivirus,
    ; damaged) or that failed only means the new version is installed over the old files
    ${If} ${Errors}
        DetailPrint "The previous uninstaller could not be started; installing over the old version"
    ${ElseIf} $UninstallResult != 0
        DetailPrint "The previous uninstaller returned $UninstallResult; installing over what is left"
    ${EndIf}

doInstall:
    Call ClearPendingDeletes
    SetRegView 64
    SetOutPath $INSTDIR
    ; Install payload
    File /r /x ${EXENAME}.pdb /x ${EXENAME}.lib /x ${EXENAME}.exp ${DESTDIR}\*.*
    ; The shortcuts take their icon from this file. Windows remembers the icon of a program by its path, so after an
    ; update to a version with another logo shortcuts to the program's own icon went on showing the old one.
    File "/oname=${EXENAME}.ico" "${INSTALLER_ICON}"

    ; Create uninstaller and ARP data
    WriteUninstaller "$INSTDIR\${EXENAME}-Uninstall.exe"
    WriteRegStr   HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "DisplayName"    "${APPNAME}"
    WriteRegStr   HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "UninstallString" "$\"$INSTDIR\${EXENAME}-Uninstall.exe$\""
    WriteRegStr   HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "DisplayIcon"     "$INSTDIR\${EXENAME}.ico"
    WriteRegStr   HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "InstallLocation" "$INSTDIR"
    WriteRegDWORD HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "NoModify" 1
    WriteRegDWORD HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "NoRepair" 1
    !ifdef ORGNAME
        WriteRegStr HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "Publisher" "${ORGNAME}"
    !endif
    !ifdef APPVERSION
        WriteRegStr HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}" "DisplayVersion" "${APPVERSION}"
    !endif

    ; WER dumps for crash triage
    WriteRegDWORD    HKLM "SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\${EXENAME}.exe" "DumpCount" 5
    WriteRegDWORD    HKLM "SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\${EXENAME}.exe" "DumpType" 1
    WriteRegExpandStr HKLM "SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\${EXENAME}.exe" "DumpFolder" "%LOCALAPPDATA%\QGCCrashDumps"

    Call AllowIncomingUdp

done:
    SetRegView lastused
SectionEnd

Section "Uninstall"
    SetRegView 64
    ${GetParameters} $R0
    ${GetOptions} $R0 "-LEAVE_DATA=" $R1
    !insertmacro MUI_STARTMENU_GETFOLDER Application $StartMenuFolder

    ; Remove files and shortcuts. Nothing is left for Windows to delete at the next restart: when this runs before
    ; an update, that restart would delete the new files of the same names.
    !insertmacro RemoveFirewallRules
    SetShellVarContext all
    RMDir /r "$INSTDIR"
    RMDir /r "$SMPROGRAMS\$StartMenuFolder\"
    Delete "$DESKTOP\${APPNAME}.lnk"
    SetShellVarContext current

    ${If} $R1 != 1
        RMDir /r "$APPDATA\${ORGNAME}\"
    ${EndIf}

    ; Remove ARP + WER
    DeleteRegKey HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\${APPNAME}"
    DeleteRegKey HKLM "SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\${EXENAME}.exe"
SectionEnd

Section "Create Start Menu Shortcuts"
    SetRegView 64
    SetShellVarContext all
    CreateDirectory "$SMPROGRAMS\$StartMenuFolder"

    !insertmacro MUI_STARTMENU_WRITE_BEGIN Application
        CreateShortCut "$SMPROGRAMS\$StartMenuFolder\${APPNAME}.lnk" "$INSTDIR\bin\${EXENAME}.exe" "" "$INSTDIR\${EXENAME}.ico" 0
        CreateShortCut "$SMPROGRAMS\$StartMenuFolder\${APPNAME} (GPU Safe Mode).lnk" "$INSTDIR\bin\${EXENAME}.exe" "-swrast" "$INSTDIR\${EXENAME}.ico" 0
        !insertmacro DemoteShortCut "$SMPROGRAMS\$StartMenuFolder\${APPNAME} (GPU Safe Mode).lnk"
    !insertmacro MUI_STARTMENU_WRITE_END
SectionEnd

; On the desktop of every user of the computer
Section "Create Desktop Shortcut"
    SetShellVarContext all
    CreateShortCut "$DESKTOP\${APPNAME}.lnk" "$INSTDIR\bin\${EXENAME}.exe" "" "$INSTDIR\${EXENAME}.ico" 0
    SetShellVarContext current
    ; Has Windows read the icons again, also those of shortcuts pinned by the user
    ${RefreshShellIcons}
SectionEnd
