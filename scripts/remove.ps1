# Takes Filet-Explorer off this PC. Run as administrator.
#   -KeepIndex  leaves the saved index, for a quicker install later
param([switch]$KeepIndex, [string]$Log)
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
Remove-Item "$env:ProgramFiles\Filet-Explorer" -Recurse -Force -EA SilentlyContinue
if (Test-Path "$env:ProgramFiles\Filet-Explorer") { 'Removed. One file is still in use; delete C:\Program Files\Filet-Explorer after signing out.' }
else { 'Removed.' }
if ($Log) { Stop-Transcript | Out-Null }
