# Adds a Startup-folder shortcut that launches the HermesVale watcher
# hidden at login. The watcher waits for Wow.exe; Ctrl+Shift+H shows or hides
# the HUD.
#
# Usage (PowerShell):
#   .\install-autostart-windows.ps1 -ExePath "C:\Tools\hermesvale.exe"
# Remove it with:
#   .\install-autostart-windows.ps1 -Remove

param(
    [string]$ExePath = (Join-Path $PSScriptRoot "hermesvale.exe"),
    [switch]$Remove
)

$startup = [Environment]::GetFolderPath("Startup")
$link = Join-Path $startup "HermesVale watcher.lnk"

if ($Remove) {
    if (Test-Path $link) { Remove-Item $link; Write-Host "Removed $link" }
    else { Write-Host "No autostart shortcut found." }
    exit 0
}

if (-not (Test-Path $ExePath)) {
    Write-Error "hermesvale.exe not found at $ExePath. Pass -ExePath."
    exit 1
}

$shell = New-Object -ComObject WScript.Shell
$shortcut = $shell.CreateShortcut($link)
$shortcut.TargetPath = (Resolve-Path $ExePath).Path
$shortcut.Arguments = "--watch-wow"
$shortcut.WorkingDirectory = Split-Path (Resolve-Path $ExePath).Path
$shortcut.WindowStyle = 7
$shortcut.Description = "HermesVale HUD watcher"
$shortcut.Save()
Write-Host "Created $link"
