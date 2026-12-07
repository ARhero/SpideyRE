<#
.SYNOPSIS
  Builds SpideyMod (32-bit dinput8.dll proxy) and copies it into the game-work folder.
.PARAMETER Config
  Release (default) or Debug.
.PARAMETER GameDir
  Folder containing SpideyPC.exe. Defaults to C:\SpideyRE\game-work.
.PARAMETER ForceIni
  Overwrite SpideyMod.ini in the game folder with the repo default. Without it, an existing ini is kept.
.PARAMETER NoDeploy
  Build only; do not copy anything.
#>
param(
    [ValidateSet('Release', 'Debug')] [string]$Config = 'Release',
    [string]$GameDir = 'C:\SpideyRE\game-work',
    [switch]$ForceIni,
    [switch]$NoDeploy
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$build = Join-Path $root 'build'

$cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
if (-not $cmake) { $cmake = 'C:\Program Files\CMake\bin\cmake.exe' }
if (-not (Test-Path $cmake)) { throw "cmake not found" }

# Native tools write warnings to stderr; in Windows PowerShell 5.1 that would be fatal under 'Stop',
# so run them with 'Continue' and check exit codes instead.
$ErrorActionPreference = 'Continue'
& $cmake -S $root -B $build -G 'Visual Studio 17 2022' -A Win32
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }
& $cmake --build $build --config $Config --parallel
if ($LASTEXITCODE -ne 0) { throw "Build failed ($LASTEXITCODE)" }
$ErrorActionPreference = 'Stop'

$dll = Join-Path $build "$Config\dinput8.dll"
if (-not (Test-Path $dll)) { throw "Build output missing: $dll" }
Write-Host "Built $dll"

if ($NoDeploy) { return }
if (-not (Test-Path (Join-Path $GameDir 'SpideyPC.exe'))) { throw "SpideyPC.exe not found in $GameDir" }
if ($GameDir -match 'game-original' -or $GameDir -match 'Saved Games') { throw "Refusing to deploy into $GameDir (read-only/original folder)" }

Copy-Item $dll (Join-Path $GameDir 'dinput8.dll') -Force
$pdb = Join-Path $build "$Config\dinput8.pdb"
if (Test-Path $pdb) { Copy-Item $pdb (Join-Path $GameDir 'dinput8.pdb') -Force }
$ini = Join-Path $GameDir 'SpideyMod.ini'
if ($ForceIni -or -not (Test-Path $ini)) {
    Copy-Item (Join-Path $root 'SpideyMod.ini') $ini -Force
    Write-Host "Copied default SpideyMod.ini"
} else {
    Write-Host "Kept existing SpideyMod.ini (use -ForceIni to overwrite)"
}
Write-Host "Deployed to $GameDir"
