# Filet-Explorer

Makes Windows 11's Explorer better: a home page worth opening, search that answers as you type, and tabs
that move like a browser's. By the maker of [Filet](https://github.com/uukjtisa/filet), and works through
[Windhawk](https://windhawk.net).

**Early development.** It has run on one PC so far.

## What it does

**Home**
- Your drives, network locations, categories, new files and recently opened files on one page.
- The files of your phones among your own, by name and in the categories, with [Filet Desktop Network Tool](https://uukjtisa.github.io/filet/pc/). Off until you turn it on.
- **Edit Home**: drag sections and cards into any order, hide them, change their size, pin your own folders.
- A drive that doesn't answer says so, and doesn't freeze the others.

**Search and categories**
- Explorer's search box answers from an index of every drive.
- Photos, Videos, Audio, Documents, Archives and Apps each have a page, with real previews.

**Recycle Bin**
- Previews, filters, search and a quick look with Space. Files open without being restored.

**Selecting**
- Shift starts from the last file you clicked and keeps what was already selected, in folders and on the desktop.

**Tabs**, as mods of their own
- *Browser-Like Explorer Tabs*: drag to reorder, pull a tab out into its own window, drop it into another.
- *Browser-Like Terminal Tabs*: the same for Windows Terminal, with what runs in the tab kept running.

![An Explorer tab is moved along the strip, pulled out into a window, and dropped back in](docs/media/explorer-tabs.gif)

![The same with a tab of Windows Terminal](docs/media/terminal-tabs.gif)

Every switch is in the panel behind the gear on Home, and in Windhawk's settings for the mod.

## Installing it

You need Windows 11, [Windhawk](https://windhawk.net), Visual Studio 2022 or newer with C++, and Git Bash.
There is no ready-made installer yet.

```
cmake -B build -A x64
cmake -B build32 -A Win32
cmake --build build --config Release --parallel
cmake --build build32 --config Release --parallel
sh scripts/build-mod.sh
```

Then, in PowerShell 7 as administrator:

```
scripts\install.ps1                  # Home, search and the index service
scripts\install-tabs.ps1             # tabs in Explorer
scripts\install-tabs.ps1 -Terminal   # tabs in Windows Terminal; close Terminal first
```

Signed in with an account that isn't an administrator? Give `install.ps1` that account's SID with `-UserSid`.

`scripts\remove.ps1` takes Filet-Explorer off again, and `scripts\install-tabs.ps1 -Remove` a tab mod.

## What the service can see

The index is kept by a Windows service that reads file **names**, sizes and dates straight from the drives, not
what is in the files. It runs as SYSTEM, answers only the account that installed it, refuses other computers, and
sends nothing anywhere. Programs running as you can ask it for any file name on the PC, protected ones included.

## How it is built

| Folder | Holds |
|---|---|
| `service/` | the index: reads the drives and follows changes |
| `core/` | search, ranking and categories, without any Windows UI |
| `explorer/` | the page, and the Windhawk mods |
| `publish/` | the two tab mods as Windhawk's market takes them, one file each |
| `protocol/` | how the page and the service talk |
| `tests/` | run `build\Release\*_tests.exe` |

## Licence

[GPL-3.0](LICENSE). Built by [Niccc2007](https://github.com/uukjtisa).
