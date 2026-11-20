' QingYan Monitor bootstrap (hidden console, survives launcher exit)
' Resolves Monitor.ps1 from this file's folder, so moving the project keeps working.
' Bootstrap header/exit lines go to %QINGYAN_LAUNCH_LOG_DIR%\powershell-host.log
' (set by the launcher; falls back to .\logs when started manually).
'
' IMPORTANT: never redirect the long-running PowerShell output into that log file.
' The old version ran `cmd /c ... >> powershell-host.log`, so the redirect handle
' stayed open for the whole lifetime of the overlay; the next launch then failed at
' OpenTextFile with 800A0046 "Permission denied" (sharing violation on that file).
' Bootstrap logging is best effort only: a missing/locked log must never block the overlay.
Option Explicit

Dim fso, sh, baseDir, script, ps, logDir, logFile, cmd, rc

Set fso = CreateObject("Scripting.FileSystemObject")
Set sh = CreateObject("WScript.Shell")

baseDir = fso.GetParentFolderName(WScript.ScriptFullName)
script = fso.BuildPath(baseDir, "Monitor.ps1")
ps = sh.ExpandEnvironmentStrings("%SystemRoot%") & "\System32\WindowsPowerShell\v1.0\powershell.exe"

If Not fso.FileExists(script) Then WScript.Quit 1
If Not fso.FileExists(ps) Then WScript.Quit 1

logDir = sh.ExpandEnvironmentStrings("%QINGYAN_LAUNCH_LOG_DIR%")
If logDir = "" Or logDir = "%QINGYAN_LAUNCH_LOG_DIR%" Then logDir = fso.BuildPath(baseDir, "logs")
logFile = fso.BuildPath(logDir, "powershell-host.log")

' No cmd wrapper and no output redirection: Monitor.ps1 writes perf_*.txt / error.log
' under <script dir>\logs on its own, and nothing keeps the bootstrap log open.
cmd = """" & ps & """ -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -STA -File """ & script & """"

sh.CurrentDirectory = baseDir

LogLine "===== " & Now & " ====="
LogLine "command: " & cmd
LogLine "cwd: " & baseDir

rc = sh.Run(cmd, 0, True)

LogLine "exit=" & rc & " at " & Now

' Append one line; silently skip when the log is unavailable or held by another process.
Sub LogLine(text)
    Dim stream
    Set stream = OpenLog()
    If stream Is Nothing Then Exit Sub
    On Error Resume Next
    stream.WriteLine text
    stream.Close
    On Error GoTo 0
End Sub

' Try the launcher log dir first, fall back to <script dir>\logs, then give up quietly.
Function OpenLog()
    Dim stream
    On Error Resume Next

    Set OpenLog = Nothing
    EnsureFolder logDir
    Set stream = fso.OpenTextFile(logFile, 8, True)
    If Err.Number <> 0 Then
        Err.Clear
        logDir = fso.BuildPath(baseDir, "logs")
        logFile = fso.BuildPath(logDir, "powershell-host.log")
        EnsureFolder logDir
        Set stream = fso.OpenTextFile(logFile, 8, True)
    End If

    If Err.Number <> 0 Then
        Err.Clear
        Set stream = Nothing
    End If

    Set OpenLog = stream
    On Error GoTo 0
End Function

Sub EnsureFolder(folder)
    On Error Resume Next
    If Not fso.FolderExists(folder) Then fso.CreateFolder folder
    On Error GoTo 0
End Sub
