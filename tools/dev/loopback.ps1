# The development loop: a local SpaceAnimalsMP server on 127.0.0.1 and two game instances on it.
#
#   tools/dev/loopback.ps1 [-Sar <SpaceAnimalsRecomp install>] [-Server <server.exe>] [-Identity <url>] [-ServerOnly] [-Stop]
#
# -Identity http://127.0.0.1:7999: the seat server trusts that Identity Provider (`server identity`, NPLN's
#    docs/identity-provider.md) for its accounts, its tokens addressed to the seat (http://127.0.0.1:7000).
#
# 1. Builds the server from rust/ and npln/rust (cargo build --release -p starfoxmp-server; -Server <server.exe> runs that binary
#    instead) and starts its two parts, seat (127.0.0.1:7000) and lobby (8905, TURN 3478), with their data in
#    scratch/dev-server, tickets off (require_ticket = false: the mod's dev tokens sign in as local users 1 and 2).
# 2. Builds the mod and installs it into <Sar>/mods/starfoxmp with the server's certificate as lobby-ca.pem.
# 3. Starts instance 1 (Fox) and instance 2 (Falco), mode online, each with its own SFMP_PLAYER and
#    RECOMP_INSTANCE. Needs SpaceAnimalsRecomp with the plugin loader and --instance (STARFOX-RECOMP).
# Logs: scratch/dev-server/server.log, <Sar>/mods/starfoxmp/starfoxmp.log, recomp_run.log of each instance.
param(
    [string]$Sar = "$HOME/Downloads/GAMES/StarFox/SpaceAnimalsRecomp-1.2.0",
    # a server binary to run as it is; without it the server is built from rust/ (into CARGO_TARGET_DIR, else rust/target)
    [string]$Server,
    [string]$Exe,
    # an Identity Provider the dev seat server trusts (its [identity] url); none: the server keeps its own accounts
    [string]$Identity,
    [switch]$NoServer,
    [switch]$ServerOnly,
    [switch]$Stop
)
$ErrorActionPreference = 'Stop'
$repo = Resolve-Path "$PSScriptRoot/../.."
$data = "$repo/scratch/dev-server"
$pidFile = "$data/server.pid"

function Stop-DevServer {
    if (Test-Path $pidFile) {
        foreach ($p in Get-Content $pidFile) {
            try { Stop-Process -Id $p -ErrorAction Stop; Write-Host "server part $p stopped" } catch { }
        }
        Remove-Item $pidFile
    }
}
if ($Stop) { Stop-DevServer; return }

# ---- 1. the server
if (-not $NoServer) {
Stop-DevServer   # before the build: a running server.exe cannot be replaced
if (-not $Server) {
    if (-not (Test-Path "$repo/npln/rust/Cargo.toml")) { throw "npln/ is empty: git submodule update --init" }
    cargo build --release --manifest-path "$repo/rust/Cargo.toml" -p starfoxmp-server | Out-Host
    if ($LASTEXITCODE) { throw "the server did not build (cargo build --release -p starfoxmp-server in rust/)" }
    $Server = "$(if ($env:CARGO_TARGET_DIR) { $env:CARGO_TARGET_DIR } else { "$repo/rust/target" })/release/server.exe"
}
if (-not (Test-Path $Server)) { throw "no server binary at $Server" }
if (-not (Test-Path "$data/server.toml")) {
    & $Server host --public-ip 127.0.0.1 --name starfoxmp-dev --seat-bind 127.0.0.1:7000 --data $data --init-only | Out-Host
}
# `server host` rewrites server.toml at every start, so the dev loop runs its two parts from a patched copy:
# tickets off, every listener on loopback only (a dev server is not for the LAN).
(Get-Content "$data/server.toml") -replace '^require_ticket = true', 'require_ticket = false' -replace '"0\.0\.0\.0:', '"127.0.0.1:' -replace '^host = "0\.0\.0\.0"', 'host = "127.0.0.1"' |
    Set-Content "$data/dev.toml"
if ($Identity) {
    # the tokens' audience is [announce] endpoint; no beholder_url: the dev server is announced nowhere
    Add-Content "$data/dev.toml" "`n[identity]`nurl = `"$Identity`"`n`n[announce]`nendpoint = `"http://127.0.0.1:7000`"`n"
}
# every connection and RPC in the logs (the dev loop is for finding out what a game asks); RUST_LOG set outside wins
if (-not $env:RUST_LOG) { $env:RUST_LOG = 'debug,h2=info,hyper=info,hyper_util=info,rustls=info,tower=info,tokio_util=info' }
$pids = @()
foreach ($part in 'seat', 'lobby') {
    $p = Start-Process -FilePath $Server -ArgumentList @($part, "$data/dev.toml") -PassThru -WindowStyle Hidden `
        -WorkingDirectory $data -RedirectStandardOutput "$data/$part.log" -RedirectStandardError "$data/$part.err.log"
    $pids += $p.Id
}
$pids | Set-Content $pidFile
Start-Sleep -Seconds 2
foreach ($p in $pids) {
    if (-not (Get-Process -Id $p -ErrorAction SilentlyContinue)) { Get-Content "$data/*.err.log" | Out-Host; throw "a server part exited" }
}
$listening = $pids | ForEach-Object { Get-NetTCPConnection -State Listen -OwningProcess $_ -ErrorAction SilentlyContinue } |
    ForEach-Object { "$($_.LocalAddress):$($_.LocalPort)" } | Sort-Object -Unique
Write-Host "server (seat $($pids[0]), lobby $($pids[1])) listening on $($listening -join ', ')"
if ($ServerOnly) { return }
}

# ---- 2. the mod
python "$repo/native/build_plugin.py" --install $Sar | Out-Host
Copy-Item "$data/keys/lobby-cert.pem" "$Sar/mods/starfoxmp/lobby-ca.pem"

# ---- 3. two instances
# the runtime with the plugin loader (STARFOX-RECOMP's plugin-abi build) until a release has it
# the runtime with the plugin loader and --instance (SAR plugin-abi + instance), else the plugin-only build
if (-not $Exe) {
    $Exe = "$Sar/recomp/build/full/recomp_main_combo.exe"
    if (-not (Test-Path $Exe)) { $Exe = "$Sar/recomp/build/full/recomp_main_plugin.exe" }
}
$game = $Exe
if (-not (Test-Path $game)) { throw "no game binary at $game (pass -Exe)" }
foreach ($i in 1, 2) {
    $name = @('Fox', 'Falco')[$i - 1]
    $envs = @{
        RECOMP_MODS = 'starfoxmp'; RECOMP_INSTANCE = "$i"; SFMP_PLAYER = "$i"; SFMP_NAME = $name
        SFMP_MODE = 'online'; SFMP_SERVER = '127.0.0.1:8905'; SFMP_VERBOSE = '1'; SFMP_AUTOPILOT = '1'
    }
    foreach ($k in $envs.Keys) { Set-Item "env:$k" $envs[$k] }
    # --instance N (N >= 2) gives the runtime its own save folder, log and window title; instance 1 takes no flag.
    # --log keeps the two runtime logs apart.
    $log = "$data/recomp_run-$i.log"
    $gameArgs = @('--log', $log, '--window', 'windowed')
    if ($i -ge 2) { $gameArgs += @('--instance', "$i") }
    $proc = Start-Process -FilePath $game -ArgumentList $gameArgs -WorkingDirectory (Split-Path $game) -PassThru
    $proc.Id | Set-Content "$data/game-$i.pid"   # tools/dev/pilot.ps1 finds the window by it
    Write-Host "instance $i ($name) started"
    Start-Sleep -Seconds 5
}
