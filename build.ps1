#requires -Version 5.1
<#
.SYNOPSIS
  Builds the PSDToolKit GiNZA add-on.

.DESCRIPTION
  Builds PSDToolKitGinzaNative.dll and GinzaWarmup.auf and the portable
  Python packages.
  Outputs are written under build\ginza\ and dist\packages\.

.PARAMETER ToolRoot
  Directory containing cmake, ninja and llvm-mingw. Defaults to build\tools.

.PARAMETER SkipNative
  Skip the native DLL build and reuse the existing build output.
  Builds only the portable packages. The native tools under -ToolRoot
  are not required in this mode.

.PARAMETER Refresh
  Recreate the Python build environments and redownload cached files.

.PARAMETER NoZip
  Create the staging directories but not the zip files.

.PARAMETER Python
  Python 3.13.x 64-bit executable used to create the build environments.
#>
[CmdletBinding()]
param(
  [string]$ToolRoot = "",
  [switch]$SkipNative,
  [switch]$Refresh,
  [switch]$NoZip,
  [string]$Python = ""
)

$ErrorActionPreference = "Stop"
$Root = $PSScriptRoot
$BuildDir = Join-Path $Root "build\i686"
$NativeDll = Join-Path $BuildDir "out\script\PSDToolKit\PSDToolKitGinzaNative.dll"
$WarmupAuf = Join-Path $BuildDir "out\GinzaWarmup.auf"

function Invoke-Checked {
  param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Arguments
  )
  & $Exe @Arguments
  if ($LASTEXITCODE -ne 0) {
    throw "Command failed with exit code $LASTEXITCODE`: $Exe $($Arguments -join ' ')"
  }
}

if (-not $SkipNative) {
  if (-not $ToolRoot) {
    $ToolRoot = Join-Path $Root "build\tools"
  }
  if (-not (Test-Path $ToolRoot)) {
    throw "ToolRoot not found: $ToolRoot`r`nSpecify -ToolRoot or place cmake/ninja/llvm-mingw under build\tools."
  }

  $Cmake = Join-Path $ToolRoot "cmake-4.0.0-windows-x86_64\bin\cmake.exe"
  $Ninja = Join-Path $ToolRoot "ninja-win-1.12.1\ninja.exe"
  $Clang = Join-Path $ToolRoot "llvm-mingw-20250319-ucrt-x86_64\bin\i686-w64-mingw32-clang.exe"

  foreach ($tool in @($Cmake, $Ninja, $Clang)) {
    if (-not (Test-Path $tool)) {
      throw "Required tool not found: $tool"
    }
  }

  $env:PATH = "$(Split-Path $Clang);$env:PATH"

  Write-Host "=== Building PSDToolKitGinzaNative.dll ==="
  Invoke-Checked -Exe $Cmake -Arguments @(
    "-S", $Root,
    "-B", $BuildDir,
    "-G", "Ninja",
    "-DCMAKE_C_COMPILER=$Clang",
    "-DCMAKE_MAKE_PROGRAM=$Ninja",
    "-DCMAKE_BUILD_TYPE=Release",
    "-DFORMAT_SOURCES=OFF",
    "-DLEAK_DETECTOR=OFF"
  )
  Invoke-Checked -Exe $Cmake -Arguments @(
    "--build", $BuildDir, "--target", "psdtoolkit_ginza_native", "--target", "ginza_warmup", "--parallel"
  )
}

if (-not (Test-Path $NativeDll)) {
  throw "Native DLL not found: $NativeDll"
}
if (-not (Test-Path $WarmupAuf)) {
  throw "Warmup plugin not found: $WarmupAuf"
}

$BuildScript = Join-Path $Root "src\ginza\build_addon.py"
if (-not (Test-Path $BuildScript)) {
  throw "Build script not found: $BuildScript"
}

$PythonExe = if ($Python) { $Python } else { "python" }
$PythonArgs = @()
if ($Python) {
  $PythonArgs += @("--python", $Python)
}
if ($Refresh) {
  $PythonArgs += "--refresh"
}
if ($NoZip) {
  $PythonArgs += "--no-zip"
}

Write-Host "=== Building GiNZA packages ==="
& $PythonExe $BuildScript @PythonArgs
if ($LASTEXITCODE -ne 0) {
  throw "GiNZA build failed."
}

Write-Host "Native DLL: $NativeDll"
Write-Host "Packages  : build\ginza\packages"
if (-not $NoZip) {
  Write-Host "Zips      : dist\packages"
}
Write-Host "Done."
