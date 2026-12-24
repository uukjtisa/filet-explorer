# Takes Filet-Explorer off this PC. Run as administrator.
#   -KeepIndex  leaves the saved index, for a quicker install later
#   -FromSetup  leaves the installer's own folder, which takes itself away
param([switch]$KeepIndex, [switch]$FromSetup, [string]$Log)
if ($Log) { Start-Transcript $Log -Force | Out-Null }
$id = 'local@filet-explorer'
$m = "HKLM:\SOFTWARE\Windhawk\Engine\Mods\$id"
if (Test-Path -LiteralPath $m) {
    Set-ItemProperty -LiteralPath $m Disabled 1
    Start-Sleep 3
    Remove-Item -LiteralPath $m -Recurse
}
Remove-Item -LiteralPath "$env:ProgramData\Windhawk\ModsSource\$id.wh.cpp" -EA SilentlyContinue
Get-ChildItem "$env:ProgramData\Windhawk\Engine\Mods\64", "$env:ProgramData\Windhawk\Engine\Mods\32" -Filter 'local@filet-explorer_*.dll' | Remove-Item -EA SilentlyContinue
if (Get-Service FiletExplorerIndex -EA SilentlyContinue) {
    Stop-Service FiletExplorerIndex -Force
    sc.exe delete FiletExplorerIndex | Out-Null
}
Remove-Item HKLM:\SOFTWARE\Filet-Explorer -Recurse -EA SilentlyContinue
if (-not $KeepIndex) { Remove-Item "$env:ProgramData\Filet-Explorer" -Recurse -Force -EA SilentlyContinue }
# What it kept for the person signed in: thumbnails, the last lists, the places
# Back returns to, and settings.
Remove-Item "$env:LOCALAPPDATA\Filet-Explorer", HKCU:\Software\Filet-Explorer -Recurse -Force -EA SilentlyContinue
# Open folder windows may still hold the page's file.
$program = "$env:ProgramFiles\Filet-Explorer"
Get-ChildItem $program -EA SilentlyContinue | Where-Object { -not ($FromSetup -and $_.Name -eq 'setup') } | Remove-Item -Recurse -Force -EA SilentlyContinue
if (-not (Get-ChildItem $program -EA SilentlyContinue)) { Remove-Item $program -EA SilentlyContinue }
if (Get-ChildItem $program -Filter *.dll -EA SilentlyContinue) { "Removed. One file is still in use; delete $program after signing out." }
else { 'Removed.' }
if ($Log) { Stop-Transcript | Out-Null }
