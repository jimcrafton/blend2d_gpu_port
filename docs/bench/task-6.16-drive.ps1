param(
    [string]$Exe,
    [string]$AppArgs = '',
    [string]$Backend,
    [int]$Width,
    [int]$Height,
    [string]$Scenario,      # scroll | hover | resize
    [string]$Csv,
    [double]$PointX = 0.5,  # where wheel/hover happen, as a fraction of the client area
    [double]$PointY = 0.5,
    [int]$Settle = 3,
    [int]$StepMs = 16       # sleep between wheel notches; Windows rounds up to 15.6 ms ticks: 16 -> ~30 ms, 10 -> ~16.4 ms
)

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Collections.Generic;
public static class W {
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int cx, int cy, uint f);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr p, EnumProc f, IntPtr l);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    public static IntPtr TopOf(uint pid) {
        IntPtr best = IntPtr.Zero; long bestArea = 0;
        EnumWindows((h, l) => {
            uint p; GetWindowThreadProcessId(h, out p); RECT r;
            if (p == pid && IsWindowVisible(h) && GetWindowRect(h, out r)) {
                long a = (long)(r.R - r.L) * (r.B - r.T); if (a > bestArea) { bestArea = a; best = h; } }
            return true; }, IntPtr.Zero);
        return best;
    }
    public static IntPtr Largest(IntPtr top) {
        IntPtr best = top; long bestArea = -1;
        EnumChildWindows(top, (h, l) => {
            RECT r; if (IsWindowVisible(h) && GetClientRect(h, out r)) {
                long a = (long)(r.R - r.L) * (r.B - r.T); if (a > bestArea) { bestArea = a; best = h; } }
            return true; }, IntPtr.Zero);
        return best;
    }
}
"@

function Get-Lines([string]$path) { if (Test-Path $path) { @(Get-Content $path).Count } else { 0 } }
function MakeLParam([int]$x, [int]$y) { [IntPtr](($y -shl 16) -bor ($x -band 0xFFFF)) }

$env:NEWUI_PRESENT = $Backend
$env:NEWUI_PROFILE_REPAINT = $Csv
Remove-Item Env:NEWUI_VERIFY_GPU -ErrorAction SilentlyContinue
Remove-Item Env:NEWUI_VERIFY_REPAINT -ErrorAction SilentlyContinue

$psi = @{ FilePath = $Exe; WorkingDirectory = (Split-Path $Exe); PassThru = $true }
if ($AppArgs) { $psi.ArgumentList = $AppArgs }
$p = Start-Process @psi
try {
    $top = [IntPtr]::Zero
    for ($i = 0; $i -lt 200 -and $top -eq [IntPtr]::Zero; $i++) { Start-Sleep -Milliseconds 100; $top = [W]::TopOf([uint32]$p.Id) }
    if ($top -eq [IntPtr]::Zero) { throw "no main window" }
    [void][W]::SetWindowPos($top, [IntPtr]::Zero, 40, 40, $Width, $Height, 0x0014)   # NOZORDER|NOACTIVATE
    Start-Sleep -Seconds $Settle
    $view = [W]::Largest($top)
    $r = New-Object W+RECT; [void][W]::GetClientRect($view, [ref]$r)
    $cw = $r.R - $r.L; $ch = $r.B - $r.T
    $start = Get-Lines $Csv
    Set-Content -Path "$Csv.start" -Value $start

    switch ($Scenario) {
        'scroll' {
            $pt = New-Object W+POINT; $pt.X = [int]($cw * $PointX); $pt.Y = [int]($ch * $PointY)
            [void][W]::ClientToScreen($view, [ref]$pt)
            for ($i = 0; $i -lt 150; $i++) {
                $delta = if ($i -lt 75) { -120 } else { 120 }          # down, then back up
                $w = [IntPtr](($delta -band 0xFFFF) -shl 16)
                [void][W]::PostMessage($view, 0x020A, $w, (MakeLParam $pt.X $pt.Y))
                Start-Sleep -Milliseconds $StepMs
            }
        }
        'hover' {
            for ($i = 0; $i -lt 300; $i++) {
                $x = [int]($cw * (0.05 + 0.9 * (($i % 100) / 100.0)))
                $y = [int]($ch * (0.1 + 0.8 * ([math]::Floor($i / 100) / 3.0) + 0.002 * ($i % 100)))
                [void][W]::PostMessage($view, 0x0200, [IntPtr]::Zero, (MakeLParam $x $y))
                Start-Sleep -Milliseconds 10
            }
        }
        'resize' {
            for ($i = 0; $i -lt 40; $i++) {
                $f = if ($i -lt 20) { $i } else { 40 - $i }
                [void][W]::SetWindowPos($top, [IntPtr]::Zero, 40, 40, $Width - 12 * $f, $Height - 8 * $f, 0x0014)
                Start-Sleep -Milliseconds 30
            }
        }
    }
    Start-Sleep -Milliseconds 800
    "{0} {1} {2}x{3} {4}: rows {5}..{6} client {7}x{8}" -f (Split-Path $Exe -Leaf), $Backend, $Width, $Height, $Scenario, ($start + 1), (Get-Lines $Csv), $cw, $ch
} finally {
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -Confirm:$false }
    [void]$p.WaitForExit(10000)
}
