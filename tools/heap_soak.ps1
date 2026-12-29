<#
.SYNOPSIS
Runs repeatable, automated races to collect guest heap fragmentation logs.

.EXAMPLE
powershell -ExecutionPolicy Bypass -File tools/heap_soak.ps1 -Races 8 -VideoMode 720 -RenderScale 2 -Upscaler 1
#>
param(
    [ValidateRange(1, 1000)][int]$Races = 8,
    [ValidateSet(480, 720, 1080)][int]$VideoMode = 480,
    [ValidateRange(1, 4)][int]$RenderScale = 2,
    [ValidateRange(0, 3)][int]$Upscaler = 1,
    [ValidateRange(1, 1440)][int]$TimeoutMinutes = 240,
    [ValidateRange(2, 60)][int]$MenuRepeatSeconds = 3,
    [switch]$ManualDrive
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$sourceGame = Join-Path $repo 'game'
$sourceBuild = Join-Path $repo 'build'
$sourceExe = Join-Path $sourceBuild 'redline.exe'
$sourceDll = Join-Path $sourceBuild 'forza_recomp.dll'
$media = Join-Path $sourceGame 'media'
if (!(Test-Path -LiteralPath $sourceExe) -or !(Test-Path -LiteralPath $sourceDll)) {
    throw 'Build the game first with python tools/build.py.'
}
if (!(Test-Path -LiteralPath $sourceGame) -or !(Test-Path -LiteralPath $media)) {
    throw 'The extracted game folder and its media directory are required.'
}

$runs = Join-Path $sourceBuild 'heap-soak'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$runRoot = Join-Path $runs $stamp
$runBuild = Join-Path $runRoot 'build'
$runGame = Join-Path $runRoot 'game'
New-Item -ItemType Directory -Force -Path $runBuild, $runGame | Out-Null

# Keep runtime outputs and save data inside this run. The large disc data stays read-only and shared.
Copy-Item -LiteralPath $sourceExe -Destination $runBuild
Copy-Item -LiteralPath $sourceDll -Destination $runBuild
Get-ChildItem -LiteralPath $sourceBuild -File -Filter '*.dll' | Copy-Item -Destination $runBuild
$ini = Join-Path $sourceBuild 'recomp.ini'
if (Test-Path -LiteralPath $ini) { Copy-Item -LiteralPath $ini -Destination $runBuild }
Get-ChildItem -LiteralPath $sourceGame -File | Copy-Item -Destination $runGame
New-Item -ItemType Junction -Path (Join-Path $runGame 'media') -Target $media | Out-Null
$sourceHdd = Join-Path $repo 'hdd'
if (Test-Path -LiteralPath $sourceHdd) {
    Copy-Item -LiteralPath $sourceHdd -Destination (Join-Path $runRoot 'hdd') -Recurse
    Write-Host 'Copied existing hdd saves into this isolated run.'
}

$keyFile = Join-Path $runRoot 'testkeys.txt'
$logFile = Join-Path $runBuild 'redline.log'
[IO.File]::WriteAllText($keyFile, '', [Text.Encoding]::ASCII)

$settings = @{
    HEAPDUMP = '1'
    HEAPSTOP = '1'
    UILOG = '1'
    TESTKEYS = $keyFile
    VIDEOMODE = "$VideoMode"
    RENDERSCALE = "$RenderScale"
    FSR = "$Upscaler"
    FRAMERATE = '60'
    ULTRAWIDE = '0'
    WIDESCREEN = '1'
    MUTE = '1'
}
if (!$ManualDrive) {
    $settings.AUTODRIVE = '1'
    $settings.NO_CONTROLLER = '1'
    $settings.TESTMINIMIZED = '1'
}
$oldEnvironment = @{}
foreach ($name in $settings.Keys) {
    $item = Get-Item -LiteralPath "Env:$name" -ErrorAction SilentlyContinue
    $oldEnvironment[$name] = if ($null -eq $item) { $null } else { $item.Value }
    Set-Item -LiteralPath "Env:$name" -Value $settings[$name]
}

$script:logOffset = 0L
$script:logPartial = ''
function Read-NewLogLines {
    if (!(Test-Path -LiteralPath $logFile)) { return @() }
    $share = [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete
    $stream = [IO.File]::Open($logFile, [IO.FileMode]::Open, [IO.FileAccess]::Read, $share)
    try {
        if ($stream.Length -lt $script:logOffset) {
            $script:logOffset = 0
            $script:logPartial = ''
        }
        $stream.Position = $script:logOffset
        $buffer = New-Object byte[] 16384
        $builder = New-Object Text.StringBuilder
        while (($read = $stream.Read($buffer, 0, $buffer.Length)) -gt 0) {
            [void]$builder.Append([Text.Encoding]::UTF8.GetString($buffer, 0, $read))
        }
        $script:logOffset = $stream.Position
        $text = $script:logPartial + $builder.ToString()
        $lines = $text -split "`n"
        if ($text.EndsWith("`n")) { $script:logPartial = '' }
        else {
            $script:logPartial = $lines[-1]
            if ($lines.Count -gt 1) { $lines = $lines[0..($lines.Count - 2)] }
            else { $lines = @() }
        }
        return @($lines | ForEach-Object { $_.TrimEnd("`r") })
    } finally { $stream.Dispose() }
}

function Set-TestKey([int]$key) {
    [IO.File]::WriteAllText($keyFile, "$key`n", [Text.Encoding]::ASCII)
    Start-Sleep -Milliseconds 250
    [IO.File]::WriteAllText($keyFile, '', [Text.Encoding]::ASCII)
}

$process = $null
$racesStarted = 0
$racesCompleted = 0
$inRace = $false
$raceCounted = $false
$currentScreen = $null
$actionedScreen = ''
$screenChangedAt = Get-Date
$lastActionAt = [DateTime]::MinValue
try {
    $gameExe = Join-Path $runBuild 'redline.exe'
    $arguments = '"' + $runGame + '"'
    $process = Start-Process -FilePath $gameExe -ArgumentList $arguments -WorkingDirectory $runRoot -PassThru
    $deadline = (Get-Date).AddMinutes($TimeoutMinutes)
    Write-Host "Heap soak run: $runRoot"
    Write-Host "Settings: video=$VideoMode render=$RenderScale upscaler=$Upscaler fps=60; target races=$Races"
    if ($ManualDrive) { Write-Host 'Manual driving enabled; menu automation and heap snapshots remain active.' }

    while (!$process.HasExited -and (Get-Date) -lt $deadline) {
        foreach ($line in (Read-NewLogLines)) {
            if ($line -match '^\[ui\] top screen ([0-9A-Fa-f]{8}) (.*?) \(vtable ([0-9A-Fa-f]{8})\)') {
                $top = $Matches[1].ToUpperInvariant()
                $class = $Matches[2]
                $vtable = $Matches[3].ToUpperInvariant()
                $currentScreen = [pscustomobject]@{ Top = $top; Class = $class; Vtable = $vtable }
                $screenChangedAt = Get-Date
                if ($vtable -eq '004BCC04') {
                    if (!$raceCounted) {
                        $racesStarted++
                        Write-Host "Race $racesStarted started ($class, vtable $vtable)"
                        $raceCounted = $true
                    }
                    $inRace = $true
                } elseif ($vtable -eq '004958E4') {
                    # CGameWindow also appears on the pre-race backdrop and after race results.
                    # Only keep it in the race phase if this run already saw the countdown.
                    if ($raceCounted) { $inRace = $true }
                } elseif ($class -match 'CRaceResultsWindow') {
                    if ($raceCounted) { $racesCompleted++ }
                    $inRace = $false
                    $raceCounted = $false
                    Write-Host "Race $racesCompleted completed ($class)"
                }
            }
        }

        # CGameWindow is already on top before the player confirms the track's CPreEventOverlay.
        # That overlay is the start prompt and must receive Enter even though the game view is active.
        $startPrompt = $currentScreen -and $currentScreen.Class -match '^CPreEventOverlay'
        if ($currentScreen -and (!$inRace -or $startPrompt)) {
            $loading = $currentScreen.Class -match 'LoadGame|Loading'
            $results = $currentScreen.Class -match 'CRaceResultsWindow'
            $stable = ((Get-Date) - $screenChangedAt).TotalSeconds -ge 2
            $repeatDue = ((Get-Date) - $lastActionAt).TotalSeconds -ge $MenuRepeatSeconds
            $screenKey = "$($currentScreen.Top)|$($currentScreen.Class)"
            $newScreen = $screenKey -ne $actionedScreen
            if (!$loading -and $stable -and ($newScreen -or $repeatDue)) {
                if ($results -and $racesCompleted -ge $Races) { break }
                Write-Host "Confirming menu action on $($currentScreen.Class)"
                $lastActionAt = Get-Date
                $actionedScreen = $screenKey
                Set-TestKey 13
            }
        }

        $process.Refresh()
        Start-Sleep -Milliseconds 250
    }

    if ((Get-Date) -ge $deadline) { throw "Soak timed out after $TimeoutMinutes minutes." }
    if ($process.HasExited -and $racesCompleted -lt $Races) {
        Write-Warning "Game exited after $racesCompleted of $Races races (exit code $($process.ExitCode))."
    }
    if (!$process.HasExited -and $racesCompleted -ge $Races) {
        Write-Host "Target reached: $racesCompleted races. Closing the isolated test game."
        $process.CloseMainWindow() | Out-Null
        if (!$process.WaitForExit(10000)) { Stop-Process -Id $process.Id }
    }
} finally {
    [IO.File]::WriteAllText($keyFile, '', [Text.Encoding]::ASCII)
    if ($process -and !$process.HasExited) {
        $process.CloseMainWindow() | Out-Null
        if (!$process.WaitForExit(10000)) { Stop-Process -Id $process.Id -ErrorAction SilentlyContinue }
    }
    foreach ($name in $settings.Keys) {
        if ($null -eq $oldEnvironment[$name]) { Remove-Item -LiteralPath "Env:$name" -ErrorAction SilentlyContinue }
        else { Set-Item -LiteralPath "Env:$name" -Value $oldEnvironment[$name] }
    }
}

Write-Host "Completed $racesCompleted of $Races races. Log: $logFile"
