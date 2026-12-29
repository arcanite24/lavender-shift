[CmdletBinding()]
param(
    [Parameter(Mandatory)] [ValidateNotNullOrEmpty()] [string]$ExtractedRoot,
    [ValidateSet('auto', 'disc', 'update')]
    [string]$Kind = 'auto',
    [string]$CatalogPath,
    [switch]$Json
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Get-ExtractedFileSha256([string]$Path) {
    $stream = [IO.File]::OpenRead($Path)
    $hasher = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($hasher.ComputeHash($stream)).Replace('-', '') }
    finally { $hasher.Dispose(); $stream.Dispose() }
}

# Verified FH2 USA disc (media 7C7779D1) and title update v2 (media 54FD9324)
# executable/patch SHA-256 digests matching tools/lavender_setup.py.
$supportedDiscModules = [ordered]@{
    'default.xex'              = '516B04D7C69313CC581062E44030AF3636F689E7F09EED1A709E4319F031FEB7'
    'XMediaFacade_default.xex' = '1B0801641622F04390ECE6CDC0E2D1C0AF3AEE47CAD59EC5C4999A3A3EA56490'
    'SpeechFacade_default.xex' = '275ED7039B08F3D9BFB0FB690B641DC9D97323E73BCF7A4618C84C0306227878'
}
$supportedUpdatePatches = [ordered]@{
    'default.xexp'              = '7D7DD5DE3142CA10A1F20F202C4275CA3BD763117A59B7A6A65F364BF52296C9'
    'SpeechFacade_default.xexp' = 'E524C76E947F34A822BB785FBF791A137C307DD0B34EF7CDE9E291F66F336B5F'
    'XMediaFacade_default.xexp' = 'E629891D5697AEF11761225AC8C4BD51F41947E62DFABF9B405473623250BC1F'
}

$resolvedRoot = (Resolve-Path -LiteralPath $ExtractedRoot).Path
$rootInfo = Get-Item -LiteralPath $resolvedRoot
if (-not $rootInfo.PSIsContainer -or ($rootInfo.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
    throw 'Choose a real extracted game directory, without links or junctions.'
}

$files = [Collections.Generic.Dictionary[string, object]]::new([StringComparer]::OrdinalIgnoreCase)
$pending = [Collections.Generic.Queue[object[]]]::new()
$pending.Enqueue(@($resolvedRoot, ''))
while ($pending.Count -gt 0) {
    $directory, $parent = $pending.Dequeue()
    foreach ($item in Get-ChildItem -LiteralPath $directory -Force) {
        $relative = $parent + $item.Name
        if ($relative -eq '$SystemUpdate') { continue }
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Linked game input is unsupported: $relative"
        }
        if ($item.PSIsContainer) { $pending.Enqueue(@($item.FullName, "$relative/")) }
        else { $files.Add($relative, $item) }
    }
}

$detectedKind = $Kind
if ($detectedKind -eq 'auto') {
    if ($files.ContainsKey('default.xexp')) { $detectedKind = 'update' }
    else { $detectedKind = 'disc' }
}

$expectedMap = if ($detectedKind -eq 'update') { $supportedUpdatePatches } else { $supportedDiscModules }
$mismatches = [Collections.Generic.List[string]]::new()

foreach ($name in $expectedMap.Keys) {
    $actual = $null
    if (-not $files.TryGetValue($name, [ref]$actual)) {
        $mismatches.Add("Missing: $name")
        continue
    }
    $hash = Get-ExtractedFileSha256 $actual.FullName
    if ($hash -ne $expectedMap[$name]) {
        $mismatches.Add("SHA-256 mismatch: $name")
    }
}

$catalogChecked = $false
if ($CatalogPath) {
    $resolvedCatalog = (Resolve-Path -LiteralPath $CatalogPath).Path
    $catalog = Get-Content -LiteralPath $resolvedCatalog -Raw -Encoding UTF8 | ConvertFrom-Json
    $entries = if ($catalog.PSObject.Properties['files']) { @($catalog.files) } else { @() }
    if ($entries.Count -gt 0) {
        $catalogChecked = $true
        if ($files.Count -ne $entries.Count) {
            $mismatches.Add("File count mismatch: found $($files.Count), catalog has $($entries.Count).")
        }
        foreach ($expected in $entries) {
            $rel = if ($expected.PSObject.Properties['guest_path']) { [string]$expected.guest_path } else { [string]$expected.path }
            if ([IO.Path]::IsPathRooted($rel) -or $rel -match '(^|[/\\])\.\.([/\\]|$)') {
                throw "Invalid relative path in catalog: $rel"
            }
            $actual = $null
            if (-not $files.TryGetValue($rel, [ref]$actual)) { $mismatches.Add("Missing: $rel"); continue }
            $expectedSize = if ($expected.PSObject.Properties['size_bytes']) { [int64]$expected.size_bytes } else { [int64]$expected.size }
            if ($actual.Length -ne $expectedSize) { $mismatches.Add("Size mismatch: $rel"); continue }
            if ((Get-ExtractedFileSha256 $actual.FullName) -ne ([string]$expected.sha256).ToUpperInvariant()) {
                $mismatches.Add("SHA-256 mismatch: $rel")
            }
        }
    }
}

$recognized = ($mismatches.Count -eq 0)
$result = [ordered]@{
    recognized                   = $recognized
    source_kind                  = 'extracted'
    content_kind                 = $detectedKind
    title_id                     = '4D530AA4'
    media_id                     = if ($detectedKind -eq 'update') { '54FD9324' } else { '7C7779D1' }
    extracted_files_checked      = $files.Count
    catalog_checked              = $catalogChecked
    extracted_executables_match  = $recognized
    reason                       = if ($recognized) { $null } else { 'Extracted FH2 files do not match the supported USA disc / TU v2 digests.' }
    mismatches                   = @($mismatches | Select-Object -First 20)
}
if ($Json) { $result | ConvertTo-Json -Depth 6 }
else { [pscustomobject]$result | Format-List }
if (-not $recognized) { exit 1 }
