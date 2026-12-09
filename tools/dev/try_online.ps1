# Dev loop, one try: rebuild and install the mod, start one instance on the given exe, walk it to ONLINE BATTLE,
# then print what the mod, the runtime's sockets and the lobby saw. The dev server must be up (loopback.ps1 -ServerOnly).
#   tools/dev/try_online.ps1 [-Exe recomp_main_combo3.exe] [-Instance 1] [-Settle 45]
[CmdletBinding(PositionalBinding = $false)]
param(
    [string]$Sar = "C:\Users\alcmo\Downloads\GAMES\StarFox\SpaceAnimalsRecomp-1.2.0",
    [string]$Exe = "recomp_main_combo3.exe",
    [int]$Instance = 1,
    [int]$Settle = 45,
    [string]$PinName = "",
    [string]$Identity = "",   # the seat server's Identity Provider (SFMP_IDENTITY), as loopback.ps1 -Identity gave it
    [string]$Directory = "",  # the provider's server directory in this run (SFMP_DIRECTORY): tools/dev/dev_directory.py
    [switch]$NoBuild,
    [switch]$Manual,  # start the game and leave the menus to the person at the keyboard (no autopilot, no report)
    [switch]$Fresh,   # a player who never went online: no dev account, server or consent (the game's own save is kept)
    [switch]$Keep     # with -Fresh: the fresh folder as the last run left it (the account set up in the menus so far)
)
$repo = Resolve-Path "$PSScriptRoot/../.."
$data = "$repo/scratch/dev-server"
$bin = "$Sar\recomp\build\full"
$pidFile = "$data/game-$Instance.pid"
if (Test-Path $pidFile) { Get-Process -Id (Get-Content $pidFile) -ErrorAction SilentlyContinue | Stop-Process -Force; Start-Sleep 2 }
if (-not $NoBuild) {
    python "$repo/native/build_plugin.py" --install $Sar | Select-String '^installed' | Out-Host
    Copy-Item "$data/keys/lobby-cert.pem" "$Sar\mods\starfoxmp\lobby-ca.pem"
}
$log = "$data/recomp_run-$Instance.log"
$env:RECOMP_MODS = 'starfoxmp'; $env:RECOMP_INSTANCE = "$Instance"; $env:SFMP_PLAYER = "$Instance"
$env:SFMP_NAME = @('Fox', 'Falco', 'Peppy', 'Slippy')[($Instance - 1) % 4]; $env:SFMP_MODE = 'online'
$env:SFMP_SERVER = '127.0.0.1:8905'; $env:SFMP_AUTOPILOT = if ($Manual) { '0' } else { '1' }; $env:SFMP_VERBOSE = '1'
# The dev accounts (gamertag + PIN on the dev seat server; the PIN is in the mod's settings once registered), friends
# of each other: instance 1 FoxMcCloud, 2 FalcoLombardi... (-PinName for another; an SFMP_SEAT in the environment wins).
$devTags = @('FoxMcCloud', 'FalcoLombardi', 'PeppyHare', 'SlippyToad')
if (-not $env:SFMP_SEAT) { $env:SFMP_SEAT = 'http://127.0.0.1:7000' }
$env:SFMP_CONSENT18 = '1'
if ($Directory) { $env:SFMP_DIRECTORY = $Directory } else { Remove-Item Env:SFMP_DIRECTORY -ErrorAction SilentlyContinue }
if ($Identity) { $env:SFMP_IDENTITY = $Identity } else { Remove-Item Env:SFMP_IDENTITY -ErrorAction SilentlyContinue }
$pinName = if ($PinName) { $PinName } else { $devTags[($Instance - 1) % 4] }
$env:SFMP_PIN_NAME = $pinName
$args2 = @('--log', $log, '--window', 'windowed')
if ($Instance -gt 1) {
    # Old runtimes (combo5) take --instance; newer ones (combo6 on) keep a copy apart with RECOMP_SAVE_DIR: saves there,
    # mod-settings (the seat PIN) and mod-data beside it. Never share instance 1's save.
    $args2 = @('--instance', "$Instance") + $args2
    $env:RECOMP_SAVE_DIR = "$env:APPDATA\SpaceAnimalsRecomp\instance-$Instance\save"
    New-Item -ItemType Directory -Force $env:RECOMP_SAVE_DIR | Out-Null
} else { Remove-Item Env:RECOMP_SAVE_DIR -ErrorAction SilentlyContinue }
if ($Fresh) {
    # everything the setup asks for comes from the menus: no account, server, consent or online mode from the environment
    foreach ($v in 'SFMP_IDENTITY', 'SFMP_SEAT', 'SFMP_PIN_NAME', 'SFMP_CONSENT18', 'SFMP_SERVER', 'SFMP_MODE', 'SFMP_NAME', 'SFMP_PLAYER') { Remove-Item "Env:$v" -ErrorAction SilentlyContinue }
    $env:SFMP_AUTOPILOT = '0'; $Manual = $true
    $env:RECOMP_SAVE_DIR = "$env:APPDATA\SpaceAnimalsRecomp\instance-fresh-$Instance\save"
    if (-not $Keep) { Remove-Item -Recurse -Force (Split-Path $env:RECOMP_SAVE_DIR) -ErrorAction SilentlyContinue }
    New-Item -ItemType Directory -Force $env:RECOMP_SAVE_DIR | Out-Null
    # The game's progress is the instance's usual save (instance 1: save, N: instance-N\save), so the game starts at its
    # main menu and not the tutorial; only the mod's settings (the account) start empty.
    $own = if ($Instance -gt 1) { "$env:APPDATA\SpaceAnimalsRecomp\instance-$Instance\save" } else { "$env:APPDATA\SpaceAnimalsRecomp\save" }
    if (-not $Keep -and (Test-Path "$own\save_game_data.save")) { Copy-Item "$own\save_game_data.save" $env:RECOMP_SAVE_DIR }
    if ($args2[0] -ne '--instance') { $args2 = @('--instance', "$Instance") + $args2 }
}
$lobbyMark =(Get-Content "$data/lobby.err.log" -ErrorAction SilentlyContinue | Measure-Object -Line).Lines
$p = Start-Process "$bin\$Exe" -ArgumentList $args2 -WorkingDirectory $bin -PassThru
$p.Id | Set-Content $pidFile
if ($Manual) { Write-Host "instance $Instance started (pid $($p.Id)); the menus are yours"; return }
Start-Sleep 5
for ($i = 0; $i -lt 60; $i++) { if (Select-String $log -Pattern 'fps \(frame [1-9]' -Quiet -ErrorAction SilentlyContinue) { break }; Start-Sleep 5 }
Start-Sleep 20
$pilot = "$PSScriptRoot/pilot.ps1"
& $pilot -Instance $Instance A; Start-Sleep 25
& $pilot -Instance $Instance DOWN DOWN A; Start-Sleep 12
& $pilot -Instance $Instance A; Start-Sleep 4      # the How to play box
& $pilot -Instance $Instance DOWN A; Start-Sleep $Settle
$modLog = if ($Instance -gt 1) { "$Sar\mods\starfoxmp\starfoxmp-$Instance.log" } else { "$Sar\mods\starfoxmp\starfoxmp.log" }
Write-Host "== mod"
Get-Content $modLog | Where-Object { $_ -match 'onnect|sendmsg|recvmsg|online: .*(refused|of \d+)|ssl' -and $_ -notmatch '4000[02]|BuiltIn' } |
    Select-Object -Last 30 | ForEach-Object { $_.Substring(0, [Math]::Min(220, $_.Length)) }
Write-Host "== runtime"
Select-String $log -Pattern '\[bsd|PANIC|\[crash \] *#[0-5] ' | Select-Object -Last 14 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(220, $_.Line.Length)) }
Write-Host "== lobby"
Get-Content "$data/lobby.err.log" | Select-Object -Skip $lobbyMark | Select-Object -Last 30 | ForEach-Object { $_.Substring(0, [Math]::Min(300, $_.Length)) }
& $pilot -Instance $Instance -Shot -After 0
