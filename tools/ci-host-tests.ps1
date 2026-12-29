<#
.SYNOPSIS
Builds and runs the host-side C++ tests without game files.

.DESCRIPTION
Configures a build with LAVENDER_SHIFT_HOST_TESTS_ONLY=ON, which needs no
generated game code, builds the lavender_tests target (and the GPU plugin
with Vulkan enabled so it stays green), and runs all registered CTest suites
with -UNDEBUG active.
CI runs it after tools/provision-toolchain.ps1; locally it uses the
provisioned toolchain as the other build scripts do.
#>
[CmdletBinding()]
param(
    [string]$BuildDirectory = 'out/build/ci-host-tests',
    [ValidateSet('Release', 'RelWithDebInfo', 'Debug')]
    [string]$Configuration = 'Release',
    [int]$Parallel = 0
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (Test-Path variable:PSNativeCommandUseErrorActionPreference) {
    $PSNativeCommandUseErrorActionPreference = $false
}

. (Join-Path $PSScriptRoot 'release-common.ps1')
$root = Get-LavenderRepoRoot
$environment = Enter-LavenderBuildEnvironment
if ($Parallel -le 0) { $Parallel = Get-LavenderBuildJobCount }

Push-Location $root
try {
    $sdk = Join-Path $root 'thirdparty/shiftglue-sdk'
    $python = (Get-LavenderPython).Replace('\', '/')
    $arguments = @(
        '-S', '.', '-B', $BuildDirectory, '-G', 'Ninja',
        "-DCMAKE_MAKE_PROGRAM=$($environment.Ninja)",
        "-DCMAKE_BUILD_TYPE=$Configuration",
        '-DCMAKE_C_COMPILER=clang', '-DCMAKE_CXX_COMPILER=clang++',
        '-DCMAKE_C_FLAGS=-ffp-contract=off -msse4.1',
        '-DCMAKE_CXX_FLAGS=-ffp-contract=off -msse4.1',
        "-DREXSDK_DIR=$sdk",
        '-DREXGLUE_ENABLE_TRACY=OFF',
        '-DLAVENDER_SHIFT_HOST_TESTS_ONLY=ON',
        '-DREXGLUE_USE_VULKAN=ON',
        "-DPython3_EXECUTABLE=$python",
        "-DPYTHON_EXECUTABLE=$python")
    & $environment.CMake @arguments
    if ($LASTEXITCODE -ne 0) { throw "Configuring the host tests failed ($LASTEXITCODE)." }
    & $environment.CMake --build $BuildDirectory --target lavender_tests --parallel $Parallel
    if ($LASTEXITCODE -ne 0) { throw "Building the host tests failed ($LASTEXITCODE)." }
    & $environment.CMake --build $BuildDirectory --target rexgpu-fh1 --parallel $Parallel
    if ($LASTEXITCODE -ne 0) { throw "Building the GPU plugin with Vulkan failed ($LASTEXITCODE)." }

    # Tests that link the SDK runtime load its DLL from the build/SDK artifacts folders.
    $artifacts = [IO.Path]::GetFullPath((Join-Path $BuildDirectory 'rexglue-artifacts'))
    $sdkOut = [IO.Path]::GetFullPath((Join-Path $sdk 'out/win-amd64'))
    $env:PATH = "$artifacts;$sdkOut;$env:PATH"
    $ctest = Join-Path (Split-Path $environment.CMake -Parent) 'ctest.exe'
    if (-not (Test-Path -LiteralPath $ctest -PathType Leaf)) { $ctest = 'ctest' }
    & $ctest --test-dir $BuildDirectory --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "Host tests failed ($LASTEXITCODE)." }
    Write-Host 'Host tests passed.'
} finally {
    Pop-Location
}
