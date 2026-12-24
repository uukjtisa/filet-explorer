# Installs a tab mod under the name it has in Windhawk's market, so Windhawk itself
# offers the updates. Run as administrator. Works in Windows PowerShell 5.1.
#   -Id      explorer-browser-tabs or terminal-browser-tabs
#   -Remove  takes it off again
param([Parameter(Mandatory)][ValidateSet('explorer-browser-tabs', 'terminal-browser-tabs')][string]$Id, [switch]$Remove, [string]$Log)
$ErrorActionPreference = 'Stop'
$code = 0
$out = try {
    $root = Split-Path $PSScriptRoot
    $wind = "$env:ProgramData\Windhawk"
    $mods = 'HKLM:\SOFTWARE\Windhawk\Engine\Mods'
    $m = "$mods\$Id"
    $dlls = "$wind\Engine\Mods\64"
    if ($Remove) {
        if (Test-Path -LiteralPath $m) {
            Set-ItemProperty -LiteralPath $m Disabled 1
            Start-Sleep 3
            Remove-Item -LiteralPath $m -Recurse
        }
        Remove-Item -LiteralPath "$wind\ModsSource\$Id.wh.cpp" -EA SilentlyContinue
        Get-ChildItem $dlls -Filter "${Id}_*.dll" -EA SilentlyContinue | Remove-Item -Force -EA SilentlyContinue
        "REMOVED $Id"
    } else {
        if (-not (Test-Path 'HKLM:\SOFTWARE\Windhawk\Engine')) { throw "Windhawk isn't installed" }
        $source = "$root\publish\mods\$Id.wh.cpp"
        $built = "$root\build\Release\$Id.dll"
        $head = @{}
        foreach ($line in Get-Content $source -TotalCount 20) { if ($line -match '^// @(\w+)\s+(.+?)\s*$') { $head[$Matches[1]] = $Matches[2] } }
        $had = $null
        if (Test-Path -LiteralPath $m) { $had = (Get-ItemProperty -LiteralPath $m).Version }
        if ($had -and [version]$had -gt [version]$head.version) {
            "KEPT $Id $had, which is newer"
        } else {
            # Mods need these beside them. Windhawk only puts them there once it has compiled one.
            New-Item $dlls, "$wind\ModsSource" -ItemType Directory -Force | Out-Null
            $folder = Split-Path ((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\Windhawk' -EA SilentlyContinue).ImagePath -replace '^"([^"]+)".*', '$1')
            if (-not $folder) { $folder = "$env:ProgramFiles\Windhawk" }
            foreach ($lib in 'libc++', 'libunwind') {
                if (-not (Test-Path "$dlls\$lib.whl")) { Copy-Item "$folder\Compiler\x86_64-w64-mingw32\bin\$lib.dll" "$dlls\$lib.whl" }
            }
            # Two copies of one mod would both take hold of the tabs.
            $twins = @('local@explorer-browser-tabs', 'local@filet-explorer-tabs')
            if ($Id -eq 'terminal-browser-tabs') { $twins = @('local@filet-terminal-tabs') }
            foreach ($t in @($Id) + $twins) { if (Test-Path -LiteralPath "$mods\$t") { Set-ItemProperty -LiteralPath "$mods\$t" Disabled 1 -Type DWord } }
            Start-Sleep 3
            $dll = "${Id}_$($head.version)_$(Get-Date -Format 'HHmmss').dll"
            Copy-Item $built "$dlls\$dll"
            Copy-Item $source "$wind\ModsSource\$Id.wh.cpp" -Force
            [Microsoft.Win32.Registry]::LocalMachine.CreateSubKey("SOFTWARE\Windhawk\Engine\Mods\$Id").Close()
            $values = @{ LibraryFileName = $dll; Include = $head.include; Exclude = ''; Architecture = $head.architecture; Version = $head.version }
            foreach ($n in $values.Keys) { Set-ItemProperty -LiteralPath $m $n $values[$n] }
            Set-ItemProperty -LiteralPath $m SettingsChangeTime ([int][DateTimeOffset]::UtcNow.ToUnixTimeSeconds()) -Type DWord
            Set-ItemProperty -LiteralPath $m Disabled 0 -Type DWord
            Get-ChildItem $dlls -Filter "${Id}_*.dll" | Where-Object Name -ne $dll | Remove-Item -Force -EA SilentlyContinue
            "INSTALLED $Id $($head.version)"
        }
    }
} catch {
    "FAILED: $_ (line $($_.InvocationInfo.ScriptLineNumber))"
    $code = 1
}
if ($Log) { Add-Content $Log $out } else { $out }
exit $code
