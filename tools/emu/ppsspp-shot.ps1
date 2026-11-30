param(
    [string]$Eboot,
    [string]$OutPrefix,
    [int]$BootSeconds = 9,
    [string[]]$Keys = @()      # each entry: "key@ms" (SendKeys string, or "-" to only wait); a shot after each
)
# Launch PPSSPP on one EBOOT, capture its window with PrintWindow after every step, then close only
# the process this script started. For input, prefer a KI_SCRIPT build (tools/emu/emubuild.sh) and
# pass "-@1200" steps: SendKeys focus is unreliable.
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class Win {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
    [DllImport("user32.dll")] public static extern bool BringWindowToTop(IntPtr h);
    public static void Focus(IntPtr h) {
        keybd_event(0x12, 0, 0, UIntPtr.Zero); keybd_event(0x12, 0, 2, UIntPtr.Zero);
        SetForegroundWindow(h); BringWindowToTop(h);
    }
}
"@
# Without this the capture is cropped to the top-left of the window on a scaled display.
[void][Win]::SetProcessDPIAware()

function Shot([IntPtr]$h, [string]$path) {
    $r = New-Object Win+RECT
    [void][Win]::GetWindowRect($h, [ref]$r)
    $w = $r.R - $r.L; $hgt = $r.B - $r.T
    if ($w -le 0 -or $hgt -le 0) { Write-Output "window has no size"; return }
    $bmp = New-Object System.Drawing.Bitmap $w, $hgt
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $hdc = $g.GetHdc()
    [void][Win]::PrintWindow($h, $hdc, 2)
    $g.ReleaseHdc($hdc); $g.Dispose()
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    Write-Output "saved $path (${w}x${hgt})"
}

$exe = "C:\Program Files\PPSSPP\PPSSPPWindows64.exe"
$p = Start-Process -FilePath $exe -ArgumentList "`"$Eboot`"" -PassThru
try {
    Start-Sleep -Seconds $BootSeconds
    $p.Refresh()
    $h = $p.MainWindowHandle
    if ($h -eq [IntPtr]::Zero) { Write-Output "no main window (exited=$($p.HasExited))"; return }
    Shot $h "${OutPrefix}_0.png"
    $i = 1
    $steps = @(($Keys -join ',') -split ',' | Where-Object { $_ -ne '' })
    foreach ($spec in $steps) {
        $parts = $spec -split '@'
        $k = $parts[0]
        $wait = if ($parts.Count -gt 1) { [int]$parts[1] } else { 1500 }
        $p.Refresh()
        if ($p.HasExited) { Write-Output "emulator exited before step $i"; break }
        if ($k -ne '-') {
            [Win]::Focus($h)
            Start-Sleep -Milliseconds 300
            try { [System.Windows.Forms.SendKeys]::SendWait($k) } catch { Write-Output "SendKeys failed at step ${i}: $_" }
        }
        Start-Sleep -Milliseconds $wait
        Shot $h "${OutPrefix}_$i.png"
        $i++
    }
} finally {
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -Confirm:$false }
}
