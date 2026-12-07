# Drive and watch a game instance started by loopback.ps1 (the mod's autopilot is on there).
#
#   tools/dev/pilot.ps1 -Instance 1 A DOWN DOWN A          tap buttons (also: "wait 60", "hold A 30")
#   tools/dev/pilot.ps1 -Instance 2 -Shot                  capture its window to scratch/shots/instance-2.png
#   tools/dev/pilot.ps1 -Instance 1 A -Shot -After 2       tap, wait 2 s, capture
# Commands go to <Sar>/mods/starfoxmp/autopilot-<N>.txt; the mod logs each one it plays.
[CmdletBinding(PositionalBinding = $false)]
param(
    [int]$Instance = 1,
    [switch]$Shot,
    [double]$After = 1.5,
    [string]$Sar = "$HOME/Downloads/GAMES/StarFox/SpaceAnimalsRecomp-1.2.0",
    [Parameter(ValueFromRemainingArguments)] [string[]]$Commands
)
$ErrorActionPreference = 'Stop'
$repo = Resolve-Path "$PSScriptRoot/../.."
if ($Commands) {
    # "wait 60" and "hold A 30" arrive as separate words: rejoin a verb with its numbers
    $lines = @(); $i = 0
    while ($i -lt $Commands.Count) {
        $w = $Commands[$i]
        if ($w -match '^(wait)$') { $lines += "$w $($Commands[$i + 1])"; $i += 2 }
        elseif ($w -match '^(hold)$') { $lines += "$w $($Commands[$i + 1]) $($Commands[$i + 2])"; $i += 3 }
        else { $lines += $w; $i++ }
    }
    $file = "$Sar/mods/starfoxmp/autopilot-$Instance.txt"
    [System.IO.File]::AppendAllText($file, (($lines -join "`n") + "`n"))
    Write-Host "instance $Instance <- $($lines -join ', ')"
}
if (-not $Shot) { return }
Start-Sleep -Milliseconds ([int]($After * 1000))

Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class Win {
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, IntPtr l);
  [DllImport("user32.dll")] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
'@ -ErrorAction SilentlyContinue
# the instance's window: the top-level window of the process loopback.ps1 started for it
$gamePid = [uint32](Get-Content "$repo/scratch/dev-server/game-$Instance.pid")
$found = $null
$cb = [Win+EnumProc]{
    param($h, $l)
    if (-not [Win]::IsWindowVisible($h)) { return $true }
    $wp = [uint32]0
    [void][Win]::GetWindowThreadProcessId($h, [ref]$wp)
    $sb = New-Object System.Text.StringBuilder 256
    [void][Win]::GetWindowText($h, $sb, 256)
    if ($wp -eq $gamePid -and $sb.ToString() -like 'StarFox Remake*') { $script:found = $h; return $false }
    return $true
}
[void][Win]::EnumWindows($cb, [IntPtr]::Zero)
if (-not $found) { throw "no window for instance $Instance" }
$r = New-Object Win+RECT
[void][Win]::GetClientRect($found, [ref]$r)
$bmp = New-Object System.Drawing.Bitmap ([Math]::Max(1, $r.R - $r.L)), ([Math]::Max(1, $r.B - $r.T))
$g = [System.Drawing.Graphics]::FromImage($bmp)
$dc = $g.GetHdc()
[void][Win]::PrintWindow($found, $dc, 3)   # PW_CLIENTONLY | PW_RENDERFULLCONTENT: works for covered windows too
$g.ReleaseHdc($dc)
New-Item -ItemType Directory -Force "$repo/scratch/shots" | Out-Null
$out = "$repo/scratch/shots/instance-$Instance.png"
$bmp.Save($out)
Write-Host "shot $out"
