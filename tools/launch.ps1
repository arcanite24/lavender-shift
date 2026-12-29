[CmdletBinding()]
param(
    [ValidateSet('Release', 'RelWithDebInfo')]
    [string]$Configuration = 'Release',
    # Player data (saves, cache, logs). Defaults to .local/user.
    [string]$UserRoot = '',
    # Extra cvars, e.g. '--log_level=debug'.
    [string[]]$GameArguments = @(),
    # Start without writing the ahead-of-time pipelines (cold-cache tests).
    [switch]$SkipShaderPreparation,
    # Record a self-serve playtest session and auto-run analyze-playtest-session.py on exit.
    [switch]$RecordSession
)

# Starts the Stage 0 reference build against the extracted game:
# .local/game/disc as game:\ and d:\, .local/game/update as update:\ (the
# title update's patches are applied while loading, as at codegen).

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$preset = 'win-amd64-' + $Configuration.ToLowerInvariant()
$exe = Join-Path $root "out/build/$preset/lavender_shift.exe"
if (-not (Test-Path -LiteralPath $exe)) { throw "Build first: $exe" }
$disc = Join-Path $root '.local/game/disc'
$update = Join-Path $root '.local/game/update'
foreach ($folder in @($disc, $update)) {
    if (-not (Test-Path -LiteralPath $folder)) { throw "Run tools/lavender_setup.py first: $folder" }
}
if (-not $UserRoot) { $UserRoot = Join-Path $root '.local/user' }
# The game resolves a relative folder against its own, not this one.
$UserRoot = (New-Item -ItemType Directory -Force -Path $UserRoot).FullName
if (-not $SkipShaderPreparation) {
    & (Join-Path $PSScriptRoot 'prepare_shaders.ps1') -UserRoot $UserRoot
}
if (Get-Process -Name 'lavender_shift' -ErrorAction SilentlyContinue) {
    throw 'lavender_shift is already running.'
}
# FH2 needs XamXStudioRequest to fail, or the garage stays under its loading
# screen (ShiftGlue keeps FH1's behavior by default). The read pointer is
# published inside bursts so the ring-room wait in src/ring_wait.cpp can
# sleep instead of spinning (docs/STAGE0.md, "Ring-room wait").
$sessionDir = ''
$arguments = @("--game_data_root=$disc", "--update_data_root=$update",
    "--user_data_root=$UserRoot", '--xex_apply_patches=true', '--gpu_backend=vulkan',
    '--xam_xstudio_request_unsupported=true', '--gpu_read_pointer_publish_dwords=1024') +
    $GameArguments
if ($RecordSession) {
    $stamp = (Get-Date).ToUniversalTime().ToString('yyyyMMddTHHmmssZ')
    $sessionDir = Join-Path $UserRoot "sessions/fh2_$stamp"
    $sessionDir = (New-Item -ItemType Directory -Force -Path $sessionDir).FullName
    $arguments += @('--lavender_session_record=true', "--lavender_session_dir=$sessionDir")
    Write-Host "Recording playtest session to: $sessionDir"
}
# Start-Process joins the arguments with spaces as they are, so one with a
# space (a sync folder in "Google Drive") is quoted for the game's command
# line parser: backslashes before the closing quote are doubled.
$arguments = @($arguments | ForEach-Object {
    if ($_ -match '[\s"]') { '"' + ($_ -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"' } else { $_ }
})
Write-Host "$exe $($arguments -join ' ')"
if ($RecordSession) {
    Start-Process -FilePath $exe -ArgumentList $arguments -WorkingDirectory (Split-Path $exe) -Wait -PassThru | Out-Null
    $analyzer = Join-Path (Split-Path -Parent $root) 'shift-engine/tools/analyze-playtest-session.py'
    if (Test-Path -LiteralPath $analyzer) {
        Write-Host "Analyzing session with $analyzer ..."
        & python $analyzer $sessionDir
        $report = Join-Path $sessionDir 'SESSION_REPORT.md'
        if (Test-Path -LiteralPath $report) {
            $uri = 'file:///' + ($report -replace '\\', '/')
            Write-Host "Session report ready: $uri"
        }
    } else {
        Write-Warning "Analyzer not found at $analyzer"
    }
} else {
    Start-Process -FilePath $exe -ArgumentList $arguments -WorkingDirectory (Split-Path $exe) -PassThru
}
