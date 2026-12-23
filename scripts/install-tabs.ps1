# Installs or updates a tab mod alone, or takes it off with -Remove. Run as administrator.
# -Terminal: the one for Windows Terminal. -Only <path>: just for that program file.
param([switch]$Remove, [string]$Log, [switch]$Terminal, [string]$Only)
$ErrorActionPreference = 'Stop'
$out = try {
    $root = Split-Path $PSScriptRoot
    $name = $Terminal ? 'filet-terminal-tabs' : 'explorer-browser-tabs'
    $source = $Terminal ? "$root\explorer\mod\$name.wh.cpp" : "$root\publish\mods\$name.wh.cpp"
    $version = $Terminal ? '0.1.0' : '1.0'
    $built = $Terminal ? 'term.dll' : 'tabs.dll'
    $for = $Only ? $Only : $Terminal ? 'WindowsTerminal.exe' : 'explorer.exe'
    $id = "local@$name"
    $wind = "$env:ProgramData\Windhawk"
    $m = "HKLM:\SOFTWARE\Windhawk\Engine\Mods\$id"
    # Before the one that works is turned off.
    if (-not $Remove -and -not (Test-Path "$root\build\Release\$built")) { throw "$built isn't built" }
    if (Test-Path -LiteralPath $m) { Set-ItemProperty -LiteralPath $m Disabled 1; Start-Sleep 3 }
    if ($Remove) {
        if (Test-Path -LiteralPath $m) { Remove-Item -LiteralPath $m -Recurse }
        Remove-Item -LiteralPath "$wind\ModsSource\$id.wh.cpp" -EA SilentlyContinue
        Get-ChildItem "$wind\Engine\Mods\64" -Filter "${id}_*.dll" | Remove-Item -EA SilentlyContinue
        'REMOVED'
    } else {
        $stamp = Get-Date -Format 'yyMMddHHmmss'
        $dll = "${id}_${version}_$stamp.dll"
        Copy-Item "$root\build\Release\$built" "$wind\Engine\Mods\64\$dll"
        Copy-Item $source "$wind\ModsSource\$id.wh.cpp" -Force
        [Microsoft.Win32.Registry]::LocalMachine.CreateSubKey("SOFTWARE\Windhawk\Engine\Mods\$id").Close()
        $values = @{ LibraryFileName = $dll; Include = $for; Exclude = ''; Architecture = 'x86-64'; Version = $version }
        foreach ($n in $values.Keys) { Set-ItemProperty -LiteralPath $m $n $values[$n] }
        Set-ItemProperty -LiteralPath $m SettingsChangeTime ([int][DateTimeOffset]::UtcNow.ToUnixTimeSeconds()) -Type DWord
        Set-ItemProperty -LiteralPath $m Disabled 0 -Type DWord
        Get-ChildItem "$wind\Engine\Mods\64" -Filter "${id}_*.dll" | Where-Object Name -ne $dll | Remove-Item -Force -EA SilentlyContinue
        "INSTALLED $stamp"
    }
} catch { "FAILED: $_" }
if ($Log) { Set-Content $Log $out } else { $out }
