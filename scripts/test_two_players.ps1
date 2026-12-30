# Runs two copies of the mod against each other on this PC, without the game, and checks in their
# logs when "share quests and boss fights" (src/common/share_gate.h) turns on and off. Six pairs at
# the same time, about 50 s. Exit code 0 = every check passed.
#
#   .\scripts\test_two_players.ps1        # tests the RelWithDebInfo build
#
# Nothing leaves this PC and the real saves are out of reach: the copies talk through cdmp_relay on
# 127.0.0.1, and each one has its own folder under %TEMP% (deleted at the end) with its own
# %LOCALAPPDATA% and a made-up save. The co-op code only runs in a program called CrimsonDesert.exe,
# so cdmp_host is started through a link with that name (needs Windows' Developer Mode or an
# administrator); the process list still says cdmp_host.

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$bin = Join-Path $root 'build\bin\RelWithDebInfo'
foreach ($f in 'CrimsonTogether.asi', 'cdmp_host.exe', 'cdmp_relay.exe') {
    if (-not (Test-Path "$bin\$f")) { throw "Build first: $f not found in $bin" }
}

# Today the mod finds the save folder through %LOCALAPPDATA% only. With any other way it would reach
# the real saves from here.
$code = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes("$bin\CrimsonTogether.asi")).Replace("`0", '')
if ($code -cmatch 'SHGet(Known|Special)?Folder|GetUserProfile|USERPROFILE|HOMEPATH|(?<!LOCAL)APPDATA') {
    throw "Not started: CrimsonTogether.asi may find the real save folder by itself ($($Matches[0]))"
}

# The mod keeps a second game on the same PC offline with a mutex of this name. While something that
# is not a mutex has the name, every copy believes it is the only one.
try {
    $alone = New-Object Threading.EventWaitHandle $false, 'ManualReset', 'Local\CrimsonTogether-CrimsonDesert-Game'
} catch {
    throw 'Crimson Desert is running with the mod; close it first'
}

$udp = New-Object Net.Sockets.UdpClient (New-Object Net.IPEndPoint ([Net.IPAddress]::Loopback, 0))
$port = $udp.Client.LocalEndPoint.Port  # a free one, for the relay
$udp.Close()

$tmp = Join-Path ([IO.Path]::GetTempPath()) "CrimsonTogether-two-$([IO.Path]::GetRandomFileName())"
$started = @()
$failed = 0

function Start-Program($exe, $arguments, $local) {
    $psi = New-Object Diagnostics.ProcessStartInfo $exe, $arguments
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.EnvironmentVariables['LOCALAPPDATA'] = $local
    if (-not $psi.EnvironmentVariables['LOCALAPPDATA'].StartsWith("$tmp\")) { throw 'Not started: it would see the real save folder' }
    $p = [Diagnostics.Process]::Start($psi)
    $script:started += $p
    $p
}

# A copy stops by itself after $seconds and says goodbye; 120 is for when this script is killed.
function Start-Player($name, $seconds = 120) {
    Start-Program "$tmp\CrimsonDesert.exe" "`"$tmp\$name\CrimsonTogether.asi`" $seconds" "$tmp\$name\local"
}

function Get-Files($dir) {
    (Get-ChildItem $dir -Recurse -File | ForEach-Object { $_.FullName.Substring($dir.Length) + '=' + (Get-Content $_.FullName -Raw) }) -join '|'
}

$copied = 'your save folder was copied'
$on = 'quests and boss fights are now shared'
$off = 'quests and boss fights are no longer shared'

# $atHost, $atGuest: what their logs must say, in this order.
function Test-Pair($pair, $title, $atHost, $atGuest, [switch]$NeverOn) {
    $problems = foreach ($role in 'host', 'guest') {
        $dir = "$tmp\$pair-$role"
        $p = $players["$pair-$role"]
        if ($p.HasExited) { "$role`: this copy stopped by itself (exit code 0x{0:X})" -f $p.ExitCode }

        $log = @(Get-Content "$dir\CrimsonTogether.log" -ErrorAction SilentlyContinue)
        $wanted = @('Co-op: connected to') + @(if ($role -eq 'host') { $atHost } else { $atGuest })
        $found = 0
        $lost = [TimeSpan]::Zero
        foreach ($line in $log) {
            if ($found -lt $wanted.Count -and $line -cmatch $wanted[$found]) { $found++ }
            if ($line -match 'Session: peer (said goodbye|timed out)') { $lost = [TimeSpan]$line.Substring(1, 12) }
            if ($line.Contains($off) -and ([TimeSpan]$line.Substring(1, 12) - $lost).TotalSeconds -gt 1) {
                "$role`: sharing did not turn off together with the link: $line"
            }
        }
        if ($found -lt $wanted.Count) { "$role`: no '$($wanted[$found])' in the log, or not in the right order" }

        $turns = @($log -match "$on|$off")
        if ($NeverOn -and $turns) { "$role`: sharing turned on" }
        if (-not $NeverOn -and $turns[-1] -notmatch $on) { "$role`: sharing is off at the end" }

        $copies = @(Get-ChildItem "$dir\local\Pearl Abyss\CD\save_crimson_together_backups" -ErrorAction SilentlyContinue)
        if (($log -match $copied) -and (-not $copies -or ($copies | Where-Object { (Get-Files $_.FullName) -ne $save }))) {
            "$role`: the backup is not a copy of the save"
        }
    }
    if (-not $problems) { Write-Host "PASS  $pair. $title"; return }
    $script:failed++
    Write-Host "FAIL  $pair. $title"
    $problems | ForEach-Object { Write-Host "      $_" }
    foreach ($role in 'host', 'guest') {
        Get-Content "$tmp\$pair-$role\*.log" | Where-Object { $_ -cmatch 'Start-up: |Network: |Session: |Save backup: |Co-op: ' } | ForEach-Object { Write-Host "        $role $_" }
    }
}

New-Item -ItemType Directory $tmp | Out-Null
try {
    New-Item -ItemType Directory "$tmp\save\1000\slot1", "$tmp\save\1000\slot2" | Out-Null
    foreach ($f in '1000\slot1\save.save', '1000\slot2\save.save', '1000\user.save') { Set-Content "$tmp\save\$f" ("made up: $f " * 100) }  # an almost empty folder is no save
    $save = Get-Files "$tmp\save"

    cmd /c mklink "$tmp\CrimsonDesert.exe" "$bin\cdmp_host.exe" | Out-Null
    if ($LASTEXITCODE) { throw "No link to cdmp_host.exe: turn on Windows' Developer Mode or run this as an administrator" }

    # shortcut: the relay has no time limit, so it stays if this script itself is killed; give
    # cdmp_relay one if that ever happens.
    [void](Start-Program "$bin\cdmp_relay.exe" "--loopback --quiet --port $port" "$tmp\relay")

    $players = @{}
    foreach ($name in 1..6 | ForEach-Object { "$_-host"; "$_-guest" }) {
        $pair, $role = $name -split '-'
        New-Item -ItemType Directory "$tmp\$name\local\Pearl Abyss\CD" | Out-Null
        if ($name -ne '4-guest') { Copy-Item "$tmp\save" "$tmp\$name\local\Pearl Abyss\CD\save" -Recurse }
        Copy-Item "$bin\CrimsonTogether.asi" "$tmp\$name"
        @"
[general]
player_name=$role
[net]
transport=relay
role=$role
[relay]
server=127.0.0.1:$port
room=0000-0000-0000-000$pair
[coop]
enabled=1
share_story=$([int]($name -notin '1-host', '1-guest', '2-guest'))
[overlay]
enabled=0
[sniffer]
enabled=0
[voice]
enabled=0
"@ | Set-Content "$tmp\$name\CrimsonTogether.ini" -Encoding ascii
        $players[$name] = Start-Player $name $(if ($name -eq '5-guest') { 20 } else { 120 })
    }

    # Fixed waits instead of watching the logs: they leave room for a PC that is busy with a build.
    Start-Sleep 18
    $outside = @(Get-NetUDPEndpoint) + @(Get-NetTCPConnection) | Where-Object { $_.OwningProcess -in $started.Id -and $_.LocalAddress -ne '127.0.0.1' }
    if ($outside) { throw "Stopped: the mod opened $($outside[0].LocalAddress):$($outside[0].LocalPort), not only 127.0.0.1" }

    [void]$players['5-guest'].WaitForExit(30000)
    $players['6-host'] | Stop-Process -Force
    $players['5-guest'] = Start-Player '5-guest'
    Start-Sleep 8  # the guest of a game that crashed notices after 5 s
    $players['6-host'] = Start-Player '6-host'
    Start-Sleep 18

    Test-Pair 1 'nobody ticked the box: never shared' @() @() -NeverOn
    Test-Pair 2 'only the host ticked it: never shared, and both are told why' 'guest has not turned it on' 'host wants to share' -NeverOn
    Test-Pair 3 'both ticked it: both saves copied, then shared' $copied, $on $copied, $on
    Test-Pair 4 'the guest has no save folder: never shared, and both are told why' 'could not be backed up' 'Save backup: .*no save', 'could not be backed up' -NeverOn
    Test-Pair 5 'the guest leaves and comes back: off at once, then on again' $on, 'said goodbye', $off, 'Co-op: connected to', $on $copied, $on
    Test-Pair 6 'the game of the host crashes and comes back: off at once, then on again' $copied, $on $on, 'timed out', $off, 'Co-op: connected to', $on
} finally {
    $started | Stop-Process -Force -ErrorAction SilentlyContinue
    $started | ForEach-Object { [void]$_.WaitForExit(5000) }  # they hold their files until then
    Remove-Item $tmp -Recurse -Force
    $alone.Dispose()
}
exit $failed
