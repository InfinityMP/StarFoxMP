# Walk instances started by loopback.ps1 from the title screen to Battle Mode > ONLINE BATTLE, then show what the
# mod logged for each. Assumes saves past the first-run intro (instance 2: a copy of instance 1's save).
#
#   tools/dev/to_online.ps1 [-Instances 1,2] [-TimeoutSec 240]
param([int[]]$Instances = @(1, 2), [int]$TimeoutSec = 240,
      [string]$Sar = "$HOME/Downloads/GAMES/StarFox/SpaceAnimalsRecomp-1.2.0")
$ErrorActionPreference = 'Stop'
$pilot = "$PSScriptRoot/pilot.ps1"
$mods = "$Sar/mods/starfoxmp"
function Get-ModLog([int]$i) { if ($i -gt 1) { "$mods/starfoxmp-$i.log" } else { "$mods/starfoxmp.log" } }

# the title screen is up some seconds after the runtime reports frames (its log, from loopback.ps1's --log)
$deadline = (Get-Date).AddSeconds($TimeoutSec)
foreach ($i in $Instances) {
    $runLog = "$PSScriptRoot/../../scratch/dev-server/recomp_run-$i.log"
    while (-not (Select-String $runLog -Pattern 'fps \(frame [1-9]' -Quiet -ErrorAction SilentlyContinue)) {
        if ((Get-Date) -gt $deadline) { throw "instance $i did not reach the title screen" }
        Start-Sleep 3
    }
}
Start-Sleep 15
foreach ($i in $Instances) { & $pilot -Instance $i A }               # title -> main menu (slow to take input)
Start-Sleep 20
foreach ($i in $Instances) { & $pilot -Instance $i DOWN DOWN A }     # Battle Mode
Start-Sleep 12
foreach ($i in $Instances) { & $pilot -Instance $i A }               # the How to play box, shown on every visit
Start-Sleep 4
foreach ($i in $Instances) { & $pilot -Instance $i DOWN A }          # ONLINE BATTLE
Start-Sleep 15
foreach ($i in $Instances) {
    & $pilot -Instance $i -Shot -After 0
    Write-Host "== instance $i"
    Get-Content (Get-ModLog $i) | Where-Object { $_ -match 'online:|autopilot|error' } | Select-Object -Last 12
}
