param(
    [string]$Clicks = "",
    [string]$Out = "shot.png",
    [int]$Wait = 900,
    [int]$Wheel = 0,
    [string]$WheelAt = "650,500"
)

Add-Type @"
using System;
using System.Runtime.InteropServices;
public class CP {
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x,int y,int cx,int cy,uint flags);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  public struct RECT { public int Left, Top, Right, Bottom; }
}
"@
Add-Type -AssemblyName System.Drawing

$h = [CP]::FindWindow("QingXiaCleanerNative", "清匣 Cleaner")
if ($h -eq [IntPtr]::Zero) { "no window"; exit 1 }
[CP]::ShowWindow($h, 9) | Out-Null
Start-Sleep -Milliseconds 150
[CP]::SetWindowPos($h, [IntPtr](-1), 40, 40, 1180, 800, 0x0040) | Out-Null
[CP]::SetForegroundWindow($h) | Out-Null
Start-Sleep -Milliseconds 350
$rr = New-Object CP+RECT
[CP]::GetWindowRect($h, [ref]$rr) | Out-Null
if ($rr.Left -lt 0 -or $rr.Top -lt 0) {
    [CP]::SetWindowPos($h, [IntPtr](-1), 40, 40, 1180, 800, 0x0040) | Out-Null
    Start-Sleep -Milliseconds 350
}
"rect: $($rr.Left),$($rr.Top),$($rr.Right),$($rr.Bottom)"

if ($Clicks -ne "") {
    foreach ($pair in $Clicks.Split(";")) {
        if ($pair.Trim() -eq "") { continue }
        $x, $y = $pair.Split(",")
        $x = [int]$x; $y = [int]$y
        $lp = [IntPtr](($y -shl 16) -bor ($x -band 0xFFFF))
        [CP]::PostMessage($h, 0x0200, [IntPtr]0, $lp) | Out-Null
        [CP]::PostMessage($h, 0x0201, [IntPtr]1, $lp) | Out-Null
        Start-Sleep -Milliseconds 60
        [CP]::PostMessage($h, 0x0202, [IntPtr]0, $lp) | Out-Null
        Start-Sleep -Milliseconds 350
    }
}

if ($Wheel -ne 0) {
    $wx, $wy = $WheelAt.Split(",")
    $lp = [IntPtr](([int]$wy -shl 16) -bor ([int]$wx -band 0xFFFF))
    $step = if ($Wheel -gt 0) { 120 } else { -120 }
    $n = [Math]::Abs($Wheel)
    for ($i = 0; $i -lt $n; $i++) {
        $wp = [IntPtr](((($step -band 0xFFFF)) -shl 16))
        [CP]::PostMessage($h, 0x020A, $wp, $lp) | Out-Null
        Start-Sleep -Milliseconds 120
    }
}

Start-Sleep -Milliseconds $Wait
$r = New-Object CP+RECT
for ($try = 0; $try -lt 4; $try++) {
    [CP]::SetWindowPos($h, [IntPtr]::Zero, 40, 40, 1180, 800, 0x0004) | Out-Null
    [CP]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 400
    [CP]::GetWindowRect($h, [ref]$r) | Out-Null
    if ($r.Left -ge 0 -and $r.Top -ge 0) { break }
}
$r = New-Object CP+RECT
[CP]::GetWindowRect($h, [ref]$r) | Out-Null
"cap rect: $($r.Left),$($r.Top)"
$w = $r.Right - $r.Left
$hh = $r.Bottom - $r.Top
$bmp = New-Object System.Drawing.Bitmap $w, $hh
$g = [System.Drawing.Graphics]::FromImage($bmp)
$hdc = $g.GetHdc()
[CP]::PrintWindow($h, $hdc, 2) | Out-Null
$g.ReleaseHdc($hdc)
$g.Dispose()
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()
"ok $Out"
