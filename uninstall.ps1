<#
.SYNOPSIS
  Removes SpideyMod (and the dgVoodoo2 files install.ps1 added) from a Spider-Man (2000) game folder.
.DESCRIPTION
  Uses <game>\SpideyMod-backup\manifest.txt written by install.ps1: files it added are deleted,
  files it replaced are restored from the backup. Also deletes SpideyMod.log and the SpideyMod
  folder (generated pictures) unless -KeepPictures is given.
.PARAMETER GameDir
  Folder containing SpideyPC.exe. If left out, a folder picker opens.
.PARAMETER KeepPictures
  Keep the SpideyMod folder (menu, title and legal pictures).
#>
param([string]$GameDir, [switch]$KeepPictures)
$ErrorActionPreference = 'Stop'
function Fail($msg) { Write-Host "`n$msg" -ForegroundColor Red; exit 1 }

if (-not $GameDir) {
    Add-Type -AssemblyName System.Windows.Forms
    $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
    $dlg.Description = 'Select your Spider-Man folder (the one containing SpideyPC.exe)'
    if ($dlg.ShowDialog() -ne 'OK') { Fail 'No folder selected.' }
    $GameDir = $dlg.SelectedPath
}
$GameDir = (Resolve-Path -LiteralPath $GameDir).Path
$backupDir = Join-Path $GameDir 'SpideyMod-backup'
$manifest = Join-Path $backupDir 'manifest.txt'
if (-not (Test-Path -LiteralPath $manifest)) { Fail "No SpideyMod install record found in $backupDir." }

foreach ($line in Get-Content -LiteralPath $manifest) {
    $parts = $line -split ' ', 2
    if ($parts.Count -ne 2) { continue }
    $target = Join-Path $GameDir $parts[1]
    if ($parts[0] -eq 'replaced') {
        Copy-Item -LiteralPath (Join-Path $backupDir $parts[1]) -Destination $target -Force
        Write-Host "  restored $($parts[1])"
    } elseif (Test-Path -LiteralPath $target) {
        Remove-Item -LiteralPath $target -Force
        Write-Host "  removed $($parts[1])"
    }
}
foreach ($extra in 'SpideyMod.log', 'dinput8.pdb') {
    $p = Join-Path $GameDir $extra
    if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force; Write-Host "  removed $extra" }
}
$pics = Join-Path $GameDir 'SpideyMod'
if (-not $KeepPictures -and (Test-Path -LiteralPath $pics)) {
    Remove-Item -LiteralPath $pics -Recurse -Force
    Write-Host "  removed the SpideyMod folder"
}
Remove-Item -LiteralPath $backupDir -Recurse -Force
Write-Host "`nSpideyMod is removed; the game folder is back to how it was before install.ps1." -ForegroundColor Green
