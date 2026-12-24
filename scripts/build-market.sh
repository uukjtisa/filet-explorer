#!/bin/sh
# Compiles the tab mods as Windhawk's market has them, for the installer.
# One at a time: each needs a lot of memory.
cd "$(dirname "$0")/.." || exit 1
W="/c/Program Files/Windhawk"
E=$(ls -d "$W"/Engine/*/ | tail -1)
for id in explorer-browser-tabs terminal-browser-tabs; do
  src=publish/mods/$id.wh.cpp
  v=$(sed -n 's|^// @version *||p' $src | tr -d '\r')
  opts=$(sed -n 's|^// @compilerOptions *||p' $src | tr -d '\r')
  rm -f build/Release/$id.dll
  "$W/Compiler/bin/clang++.exe" -std=c++23 -O2 -shared -DUNICODE -D_UNICODE -DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 -D_WIN32_IE=0x0A00 \
    -DNTDDI_VERSION=0x0A000008 -D__USE_MINGW_ANSI_STDIO=0 -DWH_MOD "-DWH_MOD_ID=L\"$id\"" "-DWH_MOD_VERSION=L\"$v\"" \
    "${E}64/windhawk.lib" -x c++ $src -include windhawk_api.h -target x86_64-w64-mingw32 -Wl,--export-all-symbols $opts \
    -o build/Release/$id.dll || exit 1
done
