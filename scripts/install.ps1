# Installs or updates Filet-Explorer: the index service, the page, and the
# Windhawk mod that shows it. Run as administrator.
#   -UserSid  the account that may ask the index; the one signed in by default
param([string]$UserSid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value, [string]$Log)
$ErrorActionPreference = 'Stop'
if ($Log) { Start-Transcript $Log -Force | Out-Null }
$code = 0
try {
    $root = Split-Path $PSScriptRoot
    $built = "$root\build\Release"
    $program = "$env:ProgramFiles\Filet-Explorer"
    $data = "$env:ProgramData\Filet-Explorer"
    $key = 'HKLM:\SOFTWARE\Filet-Explorer'
    $wind = "$env:ProgramData\Windhawk"
    $mods = 'HKLM:\SOFTWARE\Windhawk\Engine\Mods'
    $id = 'local@filet-explorer'
    $stamp = Get-Date -Format 'yyMMddHHmmss'
    $built32 = "$root\build32\Release"
    foreach ($f in "$built\FiletExplorerIndex.exe", "$built\FiletExplorerView.dll", "$built\mod.dll", "$built\mod32.dll", "$built32\FiletExplorerView.dll") {
        if (-not (Test-Path $f)) { throw "$f isn't built" }
    }
    if (-not (Test-Path $mods)) { throw "Windhawk isn't installed" }

    # The mod first lets go of Explorer, so nothing uses the old page.
    if (Test-Path -LiteralPath "$mods\$id") {
        Set-ItemProperty -LiteralPath "$mods\$id" Disabled 1
        Start-Sleep 2
    }
    # An unchanged service goes on running, and so does an index being built.
    $same = (Test-Path "$program\FiletExplorerIndex.exe") -and
        (Get-FileHash "$program\FiletExplorerIndex.exe").Hash -eq (Get-FileHash "$built\FiletExplorerIndex.exe").Hash
    if (-not $same -and (Get-Service FiletExplorerIndex -EA SilentlyContinue)) {
        Stop-Service FiletExplorerIndex -Force
    }

    New-Item $program, $data -ItemType Directory -Force | Out-Null
    # File names from every account are in here.
    # The person it is for may look inside, but not change it.
    icacls $data /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' "*${UserSid}:(OI)(CI)RX" | Out-Null
    if (-not $same) { Copy-Item "$built\FiletExplorerIndex.exe" $program -Force }
    # A loaded page can't be replaced, so each install has a name of its own.
    $view = "$program\FiletExplorerView-$stamp.dll"
    Copy-Item "$built\FiletExplorerView.dll" $view
    New-Item -ItemType Directory -Force "$program\icons" | Out-Null
    Copy-Item "$root\explorer\icons\*.ico" "$program\icons" -Force
    $view32 = "$program\FiletExplorerView32-$stamp.dll"
    Copy-Item "$built32\FiletExplorerView.dll" $view32
    Get-ChildItem "$program\FiletExplorerView*.dll" | Where-Object FullName -notin $view, $view32 | Remove-Item -Force -EA SilentlyContinue

    New-Item $key -Force | Out-Null
    Set-ItemProperty $key DataFolder $data
    Set-ItemProperty $key UserSid $UserSid
    Set-ItemProperty $key View $view
    Set-ItemProperty $key View32 $view32

    if (-not (Get-Service FiletExplorerIndex -EA SilentlyContinue)) {
        New-Service FiletExplorerIndex -BinaryPathName "`"$program\FiletExplorerIndex.exe`"" -DisplayName 'Filet-Explorer index' `
            -Description 'Keeps an index of file names so that Explorer can search every drive at once.' -StartupType Automatic | Out-Null
        sc.exe failure FiletExplorerIndex reset= 86400 actions= restart/5000/restart/30000// | Out-Null
        sc.exe privs FiletExplorerIndex SeChangeNotifyPrivilege/SeBackupPrivilege/SeManageVolumePrivilege | Out-Null
    }
    Start-Service FiletExplorerIndex

    $dll = "${id}_0.2.0_$stamp.dll"
    Copy-Item "$built\mod.dll" "$wind\Engine\Mods\64\$dll"
    Copy-Item "$built\mod32.dll" "$wind\Engine\Mods\32\$dll"
    Copy-Item "$root\explorer\mod\filet-explorer.wh.cpp" "$wind\ModsSource\$id.wh.cpp" -Force
    [Microsoft.Win32.Registry]::LocalMachine.CreateSubKey("SOFTWARE\Windhawk\Engine\Mods\$id").Close()
    $m = "$mods\$id"
    $values = @{ LibraryFileName = $dll; Include = '*'; Exclude = 'WindowsTerminal.exe'; Architecture = 'x86|x86-64'; Version = '0.2.0' }
    foreach ($n in $values.Keys) { Set-ItemProperty -LiteralPath $m $n $values[$n] }
    Set-ItemProperty -LiteralPath $m SettingsChangeTime ([int][DateTimeOffset]::UtcNow.ToUnixTimeSeconds()) -Type DWord
    Set-ItemProperty -LiteralPath $m Disabled 0 -Type DWord
    Get-ChildItem "$wind\Engine\Mods\64", "$wind\Engine\Mods\32" -Filter 'local@filet-explorer_*.dll' | Where-Object Name -ne $dll | Remove-Item -Force -EA SilentlyContinue
    "INSTALLED $stamp"
} catch {
    "FAILED: $_ (line $($_.InvocationInfo.ScriptLineNumber))"
    $code = 1
} finally { if ($Log) { Stop-Transcript | Out-Null } }
exit $code
