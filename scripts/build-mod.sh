#!/bin/sh
# Compiles the Windhawk mod for both kinds of app, exactly as Windhawk does.
cd "$(dirname "$0")/.." || exit 1
W="/c/Program Files/Windhawk"
E=$(ls -d "$W"/Engine/*/ | tail -1)
for t in "x86_64 64 mod.dll" "i686 32 mod32.dll"; do
  set -- $t
  "$W/Compiler/bin/clang++.exe" -std=c++23 -O2 -shared -DUNICODE -D_UNICODE -DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 -D_WIN32_IE=0x0A00 \
    -DNTDDI_VERSION=0x0A000008 -D__USE_MINGW_ANSI_STDIO=0 -DWH_MOD '-DWH_MOD_ID=L"local@filet-explorer"' '-DWH_MOD_VERSION=L"0.2.0"' \
    "$E$2/windhawk.lib" -x c++ explorer/mod/filet-explorer.wh.cpp -include windhawk_api.h -target $1-w64-mingw32 \
    -Wl,--export-all-symbols -ladvapi32 -o build/Release/$3 || exit 1
done
"$W/Compiler/bin/clang++.exe" -std=c++23 -O2 -shared -DUNICODE -D_UNICODE -DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 -D_WIN32_IE=0x0A00 \
  -DNTDDI_VERSION=0x0A000008 -D__USE_MINGW_ANSI_STDIO=0 -DWH_MOD '-DWH_MOD_ID=L"local@explorer-browser-tabs"' '-DWH_MOD_VERSION=L"1.0"' \
  "${E}64/windhawk.lib" -x c++ publish/mods/explorer-browser-tabs.wh.cpp -include windhawk_api.h -target x86_64-w64-mingw32 \
  -Wl,--export-all-symbols -lruntimeobject -lole32 -loleaut32 -lshlwapi -lshell32 -ladvapi32 -lgdi32 -ldwmapi -luser32 -lcomctl32 -o build/Release/tabs.dll || exit 1
"$W/Compiler/bin/clang++.exe" -std=c++23 -O2 -shared -DUNICODE -D_UNICODE -DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 -D_WIN32_IE=0x0A00 \
  -DNTDDI_VERSION=0x0A000008 -D__USE_MINGW_ANSI_STDIO=0 -DWH_MOD '-DWH_MOD_ID=L"local@filet-terminal-tabs"' '-DWH_MOD_VERSION=L"0.1.0"' \
  "${E}64/windhawk.lib" -x c++ explorer/mod/filet-terminal-tabs.wh.cpp -include windhawk_api.h -target x86_64-w64-mingw32 \
  -Wl,--export-all-symbols -lruntimeobject -lole32 -loleaut32 -lgdi32 -ldwmapi -luser32 -ladvapi32 -o build/Release/term.dll || exit 1
