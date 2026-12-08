<#
.SYNOPSIS
  Installs SpideyMod into a Spider-Man (2000) PC game folder.
.DESCRIPTION
  1. Checks that the folder holds SpideyPC.exe v1.0 (the only build the mod supports).
  2. Downloads dgVoodoo2 2.87.6 from its official GitHub release (github.com/dege-diosg/dgVoodoo2),
     checks its SHA-256, and copies its 32-bit DDraw.dll and D3DImm.dll into the game folder.
     dgVoodoo2 runs the game's old DirectDraw/Direct3D 7 renderer on modern Windows, caps it at the
     30 fps the game was made for, and offers widescreen resolutions. An existing dgVoodoo2 is kept.
  3. Writes dgVoodoo.conf with the settings the mod was tested with (30 fps cap, borderless window
     or -Fullscreen, aspect-correct scaling, no watermark). An existing dgVoodoo.conf is updated.
  4. Copies dinput8.dll (the mod) and SpideyMod.ini (its settings; an existing one is kept).
  Every file it replaces is first copied to <game>\SpideyMod-backup, and uninstall.ps1 puts them back.
.PARAMETER GameDir
  Folder containing SpideyPC.exe. If left out, a folder picker opens.
.PARAMETER Dll
  dinput8.dll to install. Default: the one next to this script, else build\Release\dinput8.dll.
.PARAMETER Fullscreen
  Exclusive fullscreen instead of a borderless window.
.PARAMETER SkipDgVoodoo
  Don't download or configure dgVoodoo2 (only if you set it up yourself).
.PARAMETER ForceIni
  Replace an existing SpideyMod.ini with the default one.
.EXAMPLE
  powershell -ExecutionPolicy Bypass -File install.ps1 -GameDir "C:\Games\Spider-Man"
#>
param(
    [string]$GameDir,
    [string]$Dll,
    [switch]$Fullscreen,
    [switch]$SkipDgVoodoo,
    [switch]$ForceIni
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot

$DgVersion = '2.87.6'
$DgUrl = 'https://github.com/dege-diosg/dgVoodoo2/releases/download/2.87.6/dgVoodoo2_87_6.zip'
$DgSha256 = '9AFA493396FEEC7108F42A2D97661EEF96BBAAC5ADDF0DFB5CFBC3001CD76A0A'
$ExpectedTimestamp = 0x3B7A3167

function Fail($msg) { Write-Host "`n$msg" -ForegroundColor Red; exit 1 }

# --- Game folder ---------------------------------------------------------------------------------
if (-not $GameDir) {
    Add-Type -AssemblyName System.Windows.Forms
    $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
    $dlg.Description = 'Select your Spider-Man folder (the one containing SpideyPC.exe)'
    if ($dlg.ShowDialog() -ne 'OK') { Fail 'No folder selected.' }
    $GameDir = $dlg.SelectedPath
}
$GameDir = (Resolve-Path -LiteralPath $GameDir).Path
$exe = Join-Path $GameDir 'SpideyPC.exe'
if (-not (Test-Path -LiteralPath $exe)) { Fail "SpideyPC.exe not found in $GameDir" }

$bytes = [IO.File]::ReadAllBytes($exe)
$pe = [BitConverter]::ToInt32($bytes, 0x3C)
$stamp = [BitConverter]::ToUInt32($bytes, $pe + 8)
if ($stamp -ne $ExpectedTimestamp) {
    Fail (("This SpideyPC.exe is a different build (PE timestamp 0x{0:X8}, expected 0x{1:X8}).`n" +
           "SpideyMod only supports the v1.0 PC release; on other builds it would do nothing.") -f $stamp, $ExpectedTimestamp)
}

try {
    $probe = Join-Path $GameDir 'SpideyMod-write-test.tmp'
    [IO.File]::WriteAllText($probe, 'x'); Remove-Item -LiteralPath $probe
} catch {
    Fail ("Can't write to $GameDir.`nIf the game is under Program Files, run PowerShell as administrator, " +
          "or copy the game folder somewhere else (for example C:\Games\Spider-Man) and install there.")
}

if (-not $Dll) {
    $Dll = Join-Path $here 'dinput8.dll'
    if (-not (Test-Path -LiteralPath $Dll)) { $Dll = Join-Path $here 'build\Release\dinput8.dll' }
}
if (-not (Test-Path -LiteralPath $Dll)) {
    Fail "dinput8.dll not found next to this script. Download the release zip, or build it first with build.ps1."
}
$defaultIni = Join-Path $here 'SpideyMod.ini'
if (-not (Test-Path -LiteralPath $defaultIni)) { Fail "SpideyMod.ini not found next to this script." }

Write-Host "Installing SpideyMod into $GameDir"

# --- Backups ---------------------------------------------------------------------------------------
# The manifest lists each file this installer put into the game folder: 'replaced' (the original is
# in the backup folder) or 'added' (there was none). Entries from earlier runs are kept, so the backup
# always holds the state from before the first install.
$backupDir = Join-Path $GameDir 'SpideyMod-backup'
$manifest = Join-Path $backupDir 'manifest.txt'
New-Item -ItemType Directory -Force -Path $backupDir | Out-Null
$known = @{}
if (Test-Path -LiteralPath $manifest) {
    foreach ($line in Get-Content -LiteralPath $manifest) {
        $parts = $line -split ' ', 2
        if ($parts.Count -eq 2) { $known[$parts[1]] = $parts[0] }
    }
}
function Prepare-File([string]$name) {
    if ($known.ContainsKey($name)) { return }
    $target = Join-Path $GameDir $name
    if (Test-Path -LiteralPath $target) {
        Copy-Item -LiteralPath $target -Destination (Join-Path $backupDir $name) -Force
        $known[$name] = 'replaced'
        Write-Host "  backed up $name"
    } else {
        $known[$name] = 'added'
    }
    Add-Content -LiteralPath $manifest -Value "$($known[$name]) $name"
}
function Install-File([string]$source, [string]$name) {
    Prepare-File $name
    Copy-Item -LiteralPath $source -Destination (Join-Path $GameDir $name) -Force
    Write-Host "  installed $name"
}

# --- dgVoodoo2 -------------------------------------------------------------------------------------
function Set-ConfValue([System.Collections.Generic.List[string]]$lines, [string]$section, [string]$key, [string]$value) {
    $start = -1
    for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($lines[$i].Trim() -ieq "[$section]") { $start = $i; break }
    }
    if ($start -lt 0) {
        $lines.Add(''); $lines.Add("[$section]"); $lines.Add("$key = $value"); return
    }
    $end = $lines.Count
    for ($i = $start + 1; $i -lt $lines.Count; $i++) {
        if ($lines[$i].TrimStart().StartsWith('[')) { $end = $i; break }
    }
    $pattern = '^(\s*' + [regex]::Escape($key) + '\s*=\s*).*$'
    for ($i = $start + 1; $i -lt $end; $i++) {
        $m = [regex]::Match($lines[$i], $pattern, 'IgnoreCase')
        if ($m.Success) { $lines[$i] = $m.Groups[1].Value + $value; return }
    }
    $lines.Insert($start + 1, "$key = $value")
}

if (-not $SkipDgVoodoo) {
    $ddraw = Join-Path $GameDir 'DDraw.dll'
    $haveDg = $false
    if (Test-Path -LiteralPath $ddraw) {
        $info = (Get-Item -LiteralPath $ddraw).VersionInfo
        $haveDg = "$($info.ProductName) $($info.FileDescription) $($info.CompanyName)" -match 'dgVoodoo'
    }
    $conf = Join-Path $GameDir 'dgVoodoo.conf'
    if (-not $haveDg -or -not (Test-Path -LiteralPath $conf)) {
        $zip = Join-Path $env:TEMP 'SpideyMod-dgVoodoo2_87_6.zip'
        if (-not (Test-Path -LiteralPath $zip) -or (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne $DgSha256) {
            Write-Host "Downloading dgVoodoo2 $DgVersion from GitHub..."
            [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
            $ProgressPreference = 'SilentlyContinue'
            Invoke-WebRequest -Uri $DgUrl -OutFile $zip -UseBasicParsing
        }
        $hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash
        if ($hash -ne $DgSha256) {
            Remove-Item -LiteralPath $zip -Force
            Fail "The dgVoodoo2 download has the wrong checksum ($hash). Nothing was changed by this step; try again later."
        }
        $dgDir = Join-Path $env:TEMP 'SpideyMod-dgVoodoo2_87_6'
        if (Test-Path -LiteralPath $dgDir) { Remove-Item -LiteralPath $dgDir -Recurse -Force }
        Expand-Archive -LiteralPath $zip -DestinationPath $dgDir
        if (-not $haveDg) {
            Write-Host "dgVoodoo2 ${DgVersion}:"
            Install-File (Join-Path $dgDir 'MS\x86\DDraw.dll') 'DDraw.dll'
            Install-File (Join-Path $dgDir 'MS\x86\D3DImm.dll') 'D3DImm.dll'
            Install-File (Join-Path $dgDir 'dgVoodooCpl.exe') 'dgVoodooCpl.exe'
        } else {
            Write-Host "dgVoodoo2 is already installed in the game folder; keeping it."
        }
        if (-not (Test-Path -LiteralPath $conf)) { Install-File (Join-Path $dgDir 'dgVoodoo.conf') 'dgVoodoo.conf' }
    } else {
        Write-Host "dgVoodoo2 is already installed in the game folder; keeping it."
    }

    Prepare-File 'dgVoodoo.conf'
    (Get-Item -LiteralPath $conf).IsReadOnly = $false   # files copied from a CD are often read-only
    $lines = New-Object 'System.Collections.Generic.List[string]'
    foreach ($l in [IO.File]::ReadAllLines($conf)) { $lines.Add($l) }
    $settings = @(
        @('General', 'OutputAPI', 'bestavailable'),
        @('General', 'FullScreenMode', $(if ($Fullscreen) { 'true' } else { 'false' })),
        @('General', 'ScalingMode', 'stretched_ar'),
        @('General', 'KeepWindowAspectRatio', 'true'),
        @('General', 'CaptureMouse', 'true'),
        @('GeneralExt', 'FPSLimit', '30'),
        @('DirectX', 'VideoCard', 'geforce_fx_5700_ultra'),
        @('DirectX', 'VRAM', '256'),
        @('DirectX', 'Filtering', 'appdriven'),
        @('DirectX', 'Resolution', 'unforced'),
        @('DirectX', 'Antialiasing', '8x'),
        @('DirectX', 'AppControlledScreenMode', 'true'),
        @('DirectX', 'DisableAltEnterToToggleScreenMode', 'true'),
        @('DirectX', 'ForceVerticalSync', 'true'),
        @('DirectX', 'dgVoodooWatermark', 'false'))
    if (-not $Fullscreen) { $settings += , @('GeneralExt', 'WindowedAttributes', 'borderless, fullscreensize') }
    foreach ($s in $settings) { Set-ConfValue $lines $s[0] $s[1] $s[2] }
    [IO.File]::WriteAllLines($conf, $lines)
    Write-Host ("  configured dgVoodoo.conf (30 fps cap, {0})" -f $(if ($Fullscreen) { 'fullscreen' } else { 'borderless window' }))
}

# --- The mod ---------------------------------------------------------------------------------------
Write-Host "SpideyMod:"
Install-File $Dll 'dinput8.dll'
$ini = Join-Path $GameDir 'SpideyMod.ini'
if ($ForceIni -or -not (Test-Path -LiteralPath $ini)) {
    Install-File $defaultIni 'SpideyMod.ini'
} else {
    Write-Host "  kept your SpideyMod.ini (use -ForceIni to replace it with the default)"
}
New-Item -ItemType Directory -Force -Path (Join-Path $GameDir 'SpideyMod') | Out-Null

# --- Read-only game archives ------------------------------------------------------------------------
# The game opens data.pkr and media.pkr for reading and writing ("rb+"). On a read-only file (common
# after copying from a CD) that fails and the game crashes when it loads a level. The vanilla game has
# the same problem; clearing the flag fixes it.
foreach ($pkr in Get-ChildItem -LiteralPath $GameDir -Filter '*.pkr' -File) {
    if ($pkr.IsReadOnly) {
        $pkr.IsReadOnly = $false
        Write-Host "  made $($pkr.Name) writable (the game crashes on read-only archives)"
    }
}

Write-Host "`nDone. Start SpideyPC.exe as usual, then pick a resolution under Options > Video." -ForegroundColor Green
Write-Host "Settings: $ini"
Write-Host "To remove everything again: uninstall.ps1 -GameDir `"$GameDir`""
