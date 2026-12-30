[CmdletBinding()]
param(
    [ValidateSet('Release', 'RelWithDebInfo')]
    [string]$Configuration = 'Release',
    # Extracted FH2 disc directory (game:\ and d:\). Defaults to .local/game/disc.
    [Alias('DiscRoot')]
    [string]$GameRoot = '',
    # Extracted FH2 TU v2 directory (update:\). Defaults to .local/game/update.
    [string]$UpdateRoot = '',
    # Player data (saves, cache, logs, reports). Accepts -UserRoot for backward compatibility.
    [Alias('UserRoot')]
    [string]$StateRoot = '',
    [string]$BuildDirectory = '',
    [string]$ShaderCaptureDir = '',
    [string]$DiscShaderCorpusDir = '',
    [string]$RenderTestScript = '',
    [string]$RenderTestOutput = '',
    [string]$RenderDocCommand = '',
    [string]$RenderDocCapturePrefix = '',
    # Nsight Graphics GPU Trace: ngfx.exe, the folder for the trace, and the
    # frame (presents counted from the start) to trace.
    [string]$NsightCommand = '',
    [string]$NsightOutputDir = '',
    [int]$NsightStartAfterFrames = 0,
    [ValidateRange(1, 10)]
    [int]$NsightFrames = 1,
    [ValidateRange(1, 3600)]
    [int]$RenderTestTimeoutSeconds,
    [Alias('CollectFh1PassInventory')]
    [switch]$CollectFh2PassInventory,
    # Start without writing the ahead-of-time pipelines (cold-cache tests).
    [switch]$SkipShaderPreparation,
    [switch]$RenderTestIncludeOpeningMovies,
    [switch]$DirectChildProcess,
    # Record a self-serve playtest session and auto-run analyze-playtest-session.py on exit.
    [switch]$RecordSession,
    # Extra cvars, e.g. '--log_level=debug'.
    [string[]]$GameArguments = @(),
    [string]$GameArgumentsJson = '',
    [switch]$Json,
    [switch]$JsonEvents,
    [switch]$Hidden,
    [switch]$CrashSelfTest,
    [switch]$SkipProfileBackup
)

# Starts Lavender Shift against the extracted FH2 USA disc (.local/game/disc as
# game:\ and d:\) and title update v2 (.local/game/update as update:\).

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'release-common.ps1')

function Backup-LavenderPreLaunchProfile {
    param([Parameter(Mandatory)] [string]$RootPath)
    $searchRoot = if (Test-Path -LiteralPath (Join-Path $RootPath 'user') -PathType Container) {
        Join-Path $RootPath 'user'
    } else {
        $RootPath
    }
    $skipDirs = @('backups', 'cache', 'config', 'crashes', 'logs', 'photos', 'reports', 'sessions', 'shaders')
    $profileFiles = New-Object System.Collections.Generic.List[System.IO.FileInfo]
    foreach ($xuidDir in @(Get-ChildItem -LiteralPath $searchRoot -Directory -ErrorAction SilentlyContinue)) {
        if ($skipDirs -contains $xuidDir.Name.ToLowerInvariant()) { continue }
        $direct = Join-Path $xuidDir.FullName '4D530AA4\00000001\ForzaProfile\ForzaProfile'
        if (Test-Path -LiteralPath $direct -PathType Leaf) {
            $profileFiles.Add([System.IO.FileInfo]$direct)
            continue
        }
        foreach ($titleDir in @(Get-ChildItem -LiteralPath $xuidDir.FullName -Directory -ErrorAction SilentlyContinue)) {
            $cand = Join-Path $titleDir.FullName '00000001\ForzaProfile\ForzaProfile'
            if (Test-Path -LiteralPath $cand -PathType Leaf) {
                $profileFiles.Add([System.IO.FileInfo]$cand)
            }
        }
    }
    if ($profileFiles.Count -eq 0) { return $null }
    $backupsDir = Join-Path $RootPath 'backups'
    $stamp = [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ')
    $backupRoot = Join-Path $backupsDir ("pre-launch-" + $stamp)
    [void](New-Item -ItemType Directory -Force -Path $backupRoot)
    foreach ($file in $profileFiles) {
        $folder = $file.Directory.FullName
        $dest = Join-Path $backupRoot (Split-Path $folder -Leaf)
        if (-not (Test-Path -LiteralPath $dest -PathType Container)) {
            Copy-Item -LiteralPath $folder -Destination $dest -Recurse -Force
        }
    }
    # Retain the 10 most recent pre-launch backups without touching live saves.
    $existing = @(Get-ChildItem -LiteralPath $backupsDir -Directory -Filter 'pre-launch-*' -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending)
    if ($existing.Count -gt 10) {
        foreach ($stale in $existing[10..($existing.Count - 1)]) {
            Remove-Item -LiteralPath $stale.FullName -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
    return $backupRoot
}

function Format-NativeArgList {
    param([AllowEmptyCollection()] [string[]]$Items = @())
    @($Items | ForEach-Object {
        if ($_ -match '[\s"]') {
            '"' + ($_ -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
        } else {
            $_
        }
    })
}

$repoRoot = Get-LavenderRepoRoot
$resolvedBuildDirectory = if ($BuildDirectory) {
    (Resolve-Path -LiteralPath $BuildDirectory).Path
} else {
    Join-Path $repoRoot ('out/build/win-amd64-' + $Configuration.ToLowerInvariant())
}
$executable = Join-Path $resolvedBuildDirectory 'lavender_shift.exe'
if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
    throw "Build first: $executable"
}

$resolvedDisc = if ($GameRoot) {
    [IO.Path]::GetFullPath($GameRoot)
} else {
    Join-Path $repoRoot '.local/game/disc'
}
$resolvedUpdate = if ($UpdateRoot) {
    [IO.Path]::GetFullPath($UpdateRoot)
} else {
    Join-Path $repoRoot '.local/game/update'
}
foreach ($folder in @($resolvedDisc, $resolvedUpdate)) {
    if (-not (Test-Path -LiteralPath $folder -PathType Container)) {
        throw "Run tools/lavender_setup.py first: $folder"
    }
}

$resolvedStateRoot = if ($StateRoot) {
    [IO.Path]::GetFullPath($StateRoot)
} else {
    Join-Path $repoRoot '.local/user'
}
$resolvedStateRoot = (New-Item -ItemType Directory -Force -Path $resolvedStateRoot).FullName

foreach ($directory in @('cache', 'config', 'crashes', 'logs', 'reports')) {
    [void](New-Item -ItemType Directory -Force -Path (Join-Path $resolvedStateRoot $directory))
}
$pendingReport = Join-Path $resolvedStateRoot 'reports/pending-report.json'
if (Test-Path -LiteralPath $pendingReport -PathType Leaf) {
    Remove-Item -LiteralPath $pendingReport -Force
}

if (@(Get-Process -Name 'lavender_shift' -ErrorAction SilentlyContinue).Count -ne 0) {
    throw 'lavender_shift is already running.'
}

$profileBackup = $null
if (-not ($RenderTestScript -or $CrashSelfTest -or $SkipProfileBackup)) {
    $profileBackup = Backup-LavenderPreLaunchProfile -RootPath $resolvedStateRoot
}

function Test-LavenderNeedsXenosAotPrep {
    param(
        [Parameter(Mandatory)] [string]$StateRoot,
        [AllowEmptyCollection()] [string[]]$ArgsList = @()
    )
    $renderer = 'native'
    $compare = 0
    $forceAot = $false
    $cfgPath = Join-Path $StateRoot 'config\lavender_shift.toml'
    if (Test-Path -LiteralPath $cfgPath -PathType Leaf) {
        $cfgText = Get-Content -Raw -LiteralPath $cfgPath -ErrorAction SilentlyContinue
        if ($cfgText -match '(?m)^\s*lavender_native_renderer\s*=\s*"([^"]+)"') { $renderer = $Matches[1].ToLowerInvariant() }
        if ($cfgText -match '(?m)^\s*lavender_native_renderer_compare\s*=\s*(\d+)') { $compare = [int]$Matches[1] }
        if ($cfgText -match '(?m)^\s*lavender_precompile_aot_shaders\s*=\s*true') { $forceAot = $true }
    }
    foreach ($a in $ArgsList) {
        if ($a -match '^--lavender_native_renderer=(.+)$') { $renderer = $Matches[1].Trim('"').ToLowerInvariant() }
        elseif ($a -match '^--lavender_native_renderer_compare=(\d+)$') { $compare = [int]$Matches[1] }
        elseif ($a -match '^--lavender_precompile_aot_shaders=(true|1)$') { $forceAot = $true }
        elseif ($a -match '^--vulkan_aot_pipelines=(true|1)$') { $forceAot = $true }
    }
    return $forceAot -or ($renderer -eq 'xenos') -or ($compare -ne 0)
}

$launchArgProbe = @($GameArguments)
if ($GameArgumentsJson) {
    $launchArgProbe += @(ConvertFrom-Json -InputObject $GameArgumentsJson | ForEach-Object { [string]$_ })
}
if (-not ($RenderTestScript -or $ShaderCaptureDir -or $DiscShaderCorpusDir -or $CrashSelfTest -or $SkipShaderPreparation)) {
    if (Test-LavenderNeedsXenosAotPrep -StateRoot $resolvedStateRoot -ArgsList $launchArgProbe) {
        $prepScript = Join-Path $PSScriptRoot 'prepare_shaders.ps1'
        if (Test-Path -LiteralPath $prepScript -PathType Leaf) {
            & $prepScript -UserRoot $resolvedStateRoot
        }
    }
}

$savedStateRoot = $env:LAVENDER_SHIFT_STATE_ROOT
$savedGameRoot = $env:LAVENDER_SHIFT_GAME_ROOT
$savedTearing = $env:REX_D3D12_ALLOW_VARIABLE_REFRESH_RATE_AND_TEARING
$savedCrashTest = $env:LAVENDER_SHIFT_CRASH_SELF_TEST
$savedShaderCaptureDir = $env:LAVENDER_SHIFT_NATIVE_SHADER_CAPTURE_DIR
$savedDiscShaderCorpusDir = $env:LAVENDER_SHIFT_FH2_DISC_SHADER_CORPUS_DIR
$savedRenderTestScript = $env:LAVENDER_SHIFT_FH2_RENDER_TEST_SCRIPT
$savedRenderTestOutput = $env:LAVENDER_SHIFT_FH2_RENDER_TEST_OUTPUT
$savedWindowHidden = $env:REX_WINDOW_HIDDEN
$startedUtc = [DateTime]::UtcNow
$process = $null
$sessionDir = ''

try {
    $env:REX_WINDOW_HIDDEN = if ($Hidden) { '1' } else { $null }
    $env:LAVENDER_SHIFT_STATE_ROOT = $resolvedStateRoot
    $env:LAVENDER_SHIFT_GAME_ROOT = $resolvedDisc
    $env:REX_D3D12_ALLOW_VARIABLE_REFRESH_RATE_AND_TEARING = 'false'
    $env:LAVENDER_SHIFT_CRASH_SELF_TEST = if ($CrashSelfTest) { '1' } else { $null }
    $env:LAVENDER_SHIFT_NATIVE_SHADER_CAPTURE_DIR = if ($ShaderCaptureDir) {
        [IO.Path]::GetFullPath($ShaderCaptureDir)
    } else {
        $null
    }
    $env:LAVENDER_SHIFT_FH2_DISC_SHADER_CORPUS_DIR = if ($DiscShaderCorpusDir) {
        (Resolve-Path -LiteralPath $DiscShaderCorpusDir).Path
    } else {
        $null
    }
    $env:LAVENDER_SHIFT_FH2_RENDER_TEST_SCRIPT = if ($RenderTestScript) {
        (Resolve-Path -LiteralPath $RenderTestScript).Path
    } else {
        $null
    }
    $env:LAVENDER_SHIFT_FH2_RENDER_TEST_OUTPUT = if ($RenderTestOutput) {
        [IO.Path]::GetFullPath($RenderTestOutput)
    } else {
        $null
    }

    # FH2 needs XamXStudioRequest to fail so the garage does not stay behind
    # its loading screen, and read-pointer publishing inside bursts lets the
    # ring-room wait sleep instead of spinning.
    $normalizedGameArguments = @(
        "--game_data_root=$resolvedDisc",
        "--update_data_root=$resolvedUpdate",
        "--user_data_root=$resolvedStateRoot",
        '--xex_apply_patches=true',
        '--gpu_backend=vulkan',
        '--xam_xstudio_request_unsupported=true',
        '--gpu_read_pointer_publish_dwords=1024'
    ) + @($GameArguments)

    if ($GameArgumentsJson) {
        $parsedArgs = ConvertFrom-Json -InputObject $GameArgumentsJson
        foreach ($gameArgument in @($parsedArgs)) {
            $normalizedGameArguments += [string]$gameArgument
        }
    }
    if ($Hidden) {
        $normalizedGameArguments += '--audio_mute=true'
    }
    if ($RenderTestScript) {
        $normalizedGameArguments += ('--fh2_render_test_script=' + (Resolve-Path -LiteralPath $RenderTestScript).Path)
        if ($RenderTestOutput) {
            $normalizedGameArguments += ('--fh2_render_test_output=' + [IO.Path]::GetFullPath($RenderTestOutput))
        }
        if (-not $RenderTestIncludeOpeningMovies) {
            $normalizedGameArguments += '--lavender_skip_intro_movies=true'
        }
    }
    if ($CollectFh2PassInventory) {
        $normalizedGameArguments += '--pinyon_shift_fh1_gpu_corpus=true'
    }
    if ($RecordSession) {
        $stamp = [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ')
        $sessionDir = Join-Path $resolvedStateRoot ("sessions/fh2_$stamp")
        $sessionDir = (New-Item -ItemType Directory -Force -Path $sessionDir).FullName
        $normalizedGameArguments += @('--lavender_session_record=true', "--lavender_session_dir=$sessionDir")
        if (-not $Json) { Write-Host "Recording playtest session to: $sessionDir" }
    }

    $quotedGameArgs = Format-NativeArgList -Items $normalizedGameArguments
    $start = @{
        FilePath         = $executable
        WorkingDirectory = (Split-Path $executable -Parent)
        ArgumentList     = $quotedGameArgs
        PassThru         = $true
    }
    if ($Hidden -and -not $DirectChildProcess) {
        $start.WindowStyle = 'Hidden'
    }
    if ($RenderDocCommand) {
        if (-not $RenderDocCapturePrefix) {
            throw '-RenderDocCapturePrefix is required with -RenderDocCommand.'
        }
        if ($NsightCommand) {
            throw '-NsightCommand and -RenderDocCommand are exclusive.'
        }
        $start.FilePath = (Resolve-Path -LiteralPath $RenderDocCommand).Path
        $start.ArgumentList = Format-NativeArgList -Items (
            @('capture', '--wait-for-exit',
              '-d', (Split-Path $executable -Parent),
              '-c', [IO.Path]::GetFullPath($RenderDocCapturePrefix),
              $executable) + $normalizedGameArguments
        )
    }
    elseif ($NsightCommand) {
        if (-not $NsightOutputDir) {
            throw '-NsightOutputDir is required with -NsightCommand.'
        }
        $resolvedNsightDir = [IO.Path]::GetFullPath($NsightOutputDir)
        [void][IO.Directory]::CreateDirectory($resolvedNsightDir)
        $start.FilePath = (Resolve-Path -LiteralPath $NsightCommand).Path
        $start.ArgumentList = @(
            '--activity', '"GPU Trace Profiler"',
            '--exe', ('"' + $executable + '"'),
            '--dir', ('"' + (Split-Path $executable -Parent) + '"'),
            '--args', ('"' + ($quotedGameArgs -join ' ') + '"'),
            '--start-after-frames', [string]$NsightStartAfterFrames,
            '--limit-to-frames', [string]$NsightFrames,
            '--auto-export',
            '--output-dir', ('"' + $resolvedNsightDir + '"')
        )
        $start.RedirectStandardOutput = Join-Path $resolvedNsightDir 'ngfx.log'
        $start.RedirectStandardError = Join-Path $resolvedNsightDir 'ngfx.err.log'
    }
    if ($DirectChildProcess) {
        $start.NoNewWindow = $true
    }

    if ($JsonEvents) {
        Write-LavenderEvent -Stage 'play' -Percent 100 -Message 'Starting Lavender Shift.' -JsonEvents
    }
    elseif (-not $Json) {
        Write-Host "$($start.FilePath) $($start.ArgumentList -join ' ')"
    }

    $process = Start-Process @start
    if ($DirectChildProcess) {
        $null = $process.Handle
    }
    if ($PSBoundParameters.ContainsKey('RenderTestTimeoutSeconds')) {
        if (-not $process.WaitForExit($RenderTestTimeoutSeconds * 1000)) {
            Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
            $process.WaitForExit()
            throw "Lavender Shift render test timed out after $RenderTestTimeoutSeconds seconds."
        }
    }
    else {
        $process.WaitForExit()
    }
    $process.Refresh()
}
finally {
    $env:LAVENDER_SHIFT_STATE_ROOT = $savedStateRoot
    $env:LAVENDER_SHIFT_GAME_ROOT = $savedGameRoot
    $env:REX_D3D12_ALLOW_VARIABLE_REFRESH_RATE_AND_TEARING = $savedTearing
    $env:LAVENDER_SHIFT_CRASH_SELF_TEST = $savedCrashTest
    $env:LAVENDER_SHIFT_NATIVE_SHADER_CAPTURE_DIR = $savedShaderCaptureDir
    $env:LAVENDER_SHIFT_FH2_DISC_SHADER_CORPUS_DIR = $savedDiscShaderCorpusDir
    $env:LAVENDER_SHIFT_FH2_RENDER_TEST_SCRIPT = $savedRenderTestScript
    $env:LAVENDER_SHIFT_FH2_RENDER_TEST_OUTPUT = $savedRenderTestOutput
    $env:REX_WINDOW_HIDDEN = $savedWindowHidden
}

if ($null -eq $process) { throw 'Windows did not start Lavender Shift.' }
$exitCode = [int64]$process.ExitCode

if ($RenderDocCommand) {
    $result = [ordered]@{
        result         = if ($exitCode -eq 0) { 'capture-wrapper-exit' } else { 'capture-wrapper-failed' }
        process_id     = $process.Id
        exit_code      = $exitCode
        capture_prefix = [IO.Path]::GetFullPath($RenderDocCapturePrefix)
    }
    if ($Json) { $result | ConvertTo-Json -Compress } else { $result }
    if ($exitCode -ne 0) { exit 1 }
    return
}

if ($exitCode -eq 1308) {
    $result = [ordered]@{
        result     = 'graphics-unavailable'
        process_id = $process.Id
        exit_code  = $exitCode
    }
    if ($Json) { $result | ConvertTo-Json -Compress } else { $result }
    exit 1
}

if ($exitCode -eq 1306) {
    $result = [ordered]@{
        result     = 'config-unavailable'
        process_id = $process.Id
        exit_code  = $exitCode
        config     = Join-Path $resolvedStateRoot 'config\lavender_shift.toml'
    }
    if ($Json) { $result | ConvertTo-Json -Compress } else { $result }
    exit 1
}

if ($exitCode -eq 1307) {
    $result = [ordered]@{
        result     = 'saved-content-unavailable'
        process_id = $process.Id
        exit_code  = $exitCode
    }
    if ($Json) { $result | ConvertTo-Json -Compress } else { $result }
    exit 1
}

if ($exitCode -ne 0) {
    $report = & (Join-Path $PSScriptRoot 'create-crash-report.ps1') `
        -StateRoot $resolvedStateRoot -Executable $executable `
        -StartedUtc $startedUtc -ProcessId $process.Id -ExitCode $exitCode -Json |
        ConvertFrom-Json
    $result = [ordered]@{
        result     = 'crash'
        process_id = $process.Id
        exit_code  = $exitCode
        crash_id   = $report.crash_id
        bundle     = $report.bundle
        issue_url  = $report.issue_url
    }
    if ($Json) { $result | ConvertTo-Json -Compress } else { $result }
    exit 1
}

$result = [ordered]@{
    result         = 'normal-exit'
    process_id     = $process.Id
    exit_code      = $exitCode
    state_root     = $resolvedStateRoot
    profile_backup = $profileBackup
}

if ($sessionDir) {
    $analyzer = Join-Path (Split-Path -Parent $repoRoot) 'shift-engine/tools/analyze-playtest-session.py'
    if (Test-Path -LiteralPath $analyzer -PathType Leaf) {
        if (-not $Json) { Write-Host "Analyzing session with $analyzer ..." }
        & python $analyzer $sessionDir
        $reportMd = Join-Path $sessionDir 'SESSION_REPORT.md'
        $result['session_dir'] = $sessionDir
        if (Test-Path -LiteralPath $reportMd -PathType Leaf) {
            $result['session_report'] = $reportMd
            if (-not $Json) {
                $uri = 'file:///' + ($reportMd -replace '\\', '/')
                Write-Host "Session report ready: $uri"
            }
        }
    }
    else {
        Write-Warning "Analyzer not found at $analyzer"
    }
}

if ($Json) { $result | ConvertTo-Json -Compress } else { $result }
