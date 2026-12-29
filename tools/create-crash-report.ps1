[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$StateRoot,
    [Parameter(Mandatory)] [string]$Executable,
    [Parameter(Mandatory)] [datetime]$StartedUtc,
    [Parameter(Mandatory)] [int64]$ProcessId,
    [Parameter(Mandatory)] [int64]$ExitCode,
    [string]$RepositoryUrl = 'https://github.com/arcanite24/lavender-shift',
    [switch]$Json
)

# Bundles a crash for an issue report: a sanitized ZIP in <state>/reports and
# a prefilled GitHub issue link. The work is in tools/lavender_crash.py, the
# single cross-platform implementation; see it for what the bundle holds and
# how local paths and the user name are replaced.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'release-common.ps1')

$pythonExe = $null
try {
    $pythonExe = Get-LavenderPython
}
catch {
    $fallback = Get-Command python -ErrorAction SilentlyContinue
    if ($null -eq $fallback) { $fallback = Get-Command python3 -ErrorAction SilentlyContinue }
    if ($null -eq $fallback) { throw }
    $pythonExe = $fallback.Source
}

$arguments = @(
    (Join-Path $PSScriptRoot 'lavender_crash.py'), 'create',
    '--state-root', [IO.Path]::GetFullPath($StateRoot),
    '--executable', (Resolve-Path -LiteralPath $Executable).Path,
    '--started-utc', $StartedUtc.ToUniversalTime().ToString('o'),
    '--process-id', [string]$ProcessId,
    '--exit-code', [string]$ExitCode,
    '--repository-url', $RepositoryUrl,
    '--json'
)
$output = @(& $pythonExe @arguments)
$toolExit = $LASTEXITCODE
$line = @($output | Where-Object { $_ -is [string] -and $_.StartsWith('{') } | Select-Object -Last 1)
if ($toolExit -ne 0 -or $line.Count -eq 0) {
    $message = 'The crash report could not be prepared.'
    if ($line.Count) { try { $message = ($line[0] | ConvertFrom-Json).error } catch { } }
    throw $message
}
if ($Json) { $line[0] } else { $line[0] | ConvertFrom-Json }
