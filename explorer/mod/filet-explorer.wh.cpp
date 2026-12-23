// ==WindhawkMod==
// @id              filet-explorer
// @name            Filet-Explorer
// @description     A mod by the creator of Filet to make Explorer better: a home page for This PC and instant search
// @version         0.2.0
// @author          Niccc2007
// @github          https://github.com/uukjtisa
// @include         *
// @exclude         WindowsTerminal.exe
// @architecture    x86
// @architecture    x86-64
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Filet-Explorer

Replaces the This PC page with your drives, categories, new files and recently
opened files, and answers Explorer's search box from an index of every drive.
The same page shows in the file pickers of other apps.

This mod only loads the Filet-Explorer program. Install it with
`scripts/install.ps1`; without it, the mod does nothing.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- fillRows: true
  $name: Fill the empty space
  $description: Cards on Home get wider so that every row is full
- openToHome: true
  $name: Explorer opens to Home
- thisPC: true
  $name: Filet view in This PC
- categories: true
  $name: Categories
  $description: Photos, Videos and so on, on Home
- recycleBin: true
  $name: Recycle Bin
  $description: Previews, search and quick look
- instantSearch: true
  $name: Instant search
  $description: Results from every drive in the search box
- oneClick: selects
  $name: One click on a file
  $options:
  - selects: Selects
  - opens: Opens
- filetShift: true
  $name: Filet-style Shift
  $description: Starts from the last file, in folders and on the desktop
- rightClick: windows
  $name: Right-click menu
  $options:
  - windows: Windows
  - simple: Simple
- checkNetwork: true
  $name: Check network drives first
  $description: A dead drive can't freeze the others
- keepNetwork: false
  $name: Keep Filet drives indexed
  $description: Needs the free Filet Desktop Network Tool, which makes drives of your phones (uukjtisa.github.io/filet/pc/). They are read folder by folder over Wi-Fi, so they can be searched at once. Pause it any time at the bottom of Home
- indexEvery: 6h
  $name: Read Filet drives again every
  $description: Lower is fresher, but uses more of a phone's battery and Wi-Fi. Higher is gentler, but new files take longer to show up. The settings on Home show how long each drive really takes
  $options:
  - 1h: 1 hour, freshest, for phones that are often charging
  - 6h: 6 hours, a good middle
  - 12h: 12 hours, for a slow phone or a weak battery
  - 1d: 1 day, lightest, if you rarely look for new files
- phonesInNew: true
  $name: Phone files in New files
- phonesInPhotos: true
  $name: Phone files in Photos
- phonesInVideos: true
  $name: Phone files in Videos
- phonesInAudio: true
  $name: Phone files in Audio
- phonesInDocuments: true
  $name: Phone files in Documents
- phonesInArchives: true
  $name: Phone files in Archives
- phonesInApps: true
  $name: Phone files in Apps
- ffmpeg: true
  $name: Video previews with ffmpeg
  $description: Used only when it is on this PC
*/
// ==/WindhawkModSettings==

#include <windows.h>

using Create_t = decltype(&CreateWindowExW);
Create_t Create_Original;
void (*g_attach)();
void (*g_detach)();
void (*g_created)(HWND);
INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

BOOL CALLBACK Load(PINIT_ONCE, PVOID, PVOID*) {
    WCHAR file[MAX_PATH];
    DWORD size = sizeof file;
#ifdef _WIN64
    PCWSTR name = L"View";
#else
    PCWSTR name = L"View32";
#endif
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Filet-Explorer", name, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, file, &size)) {
        Wh_Log(L"Filet-Explorer isn't installed");
        return TRUE;
    }
    HMODULE dll = LoadLibraryExW(file, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) {
        Wh_Log(L"Can't load %s: %u", file, GetLastError());
        return TRUE;
    }
    auto attach = (void (*)())GetProcAddress(dll, "FexAttach");
    g_detach = (void (*)())GetProcAddress(dll, "FexDetach");
    auto created = (void (*)(HWND))GetProcAddress(dll, "FexViewCreated");
    if (!attach || !g_detach || !created) return TRUE;
    g_attach = attach;
    g_attach();
    g_created = created;
    return TRUE;
}

HWND WINAPI Create_Hook(DWORD ex, LPCWSTR cls, LPCWSTR name, DWORD style, int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) {
    HWND made = Create_Original(ex, cls, name, style, x, y, w, h, parent, menu, inst, param);
    if (made && cls && !IS_INTRESOURCE(cls) && !_wcsicmp(cls, L"SHELLDLL_DefView")) {
        DWORD error = GetLastError();
        // An app gets the page only once it opens a file picker, so all the
        // others carry nothing but this check.
        WCHAR top[16];
        HWND root = GetAncestor(made, GA_ROOT);
        bool wanted = g_created || (GetClassNameW(root, top, 16) && (!wcscmp(top, L"#32770") || !wcscmp(top, L"CabinetWClass")));
        if (wanted) {
            InitOnceExecuteOnce(&g_once, Load, nullptr, nullptr);
            if (g_created) g_created(made);
        }
        SetLastError(error);
    }
    return made;
}

bool InExplorer() {
    WCHAR p[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, p, MAX_PATH);
    return n > 13 && !_wcsicmp(p + n - 13, L"\\explorer.exe");
}

BOOL Wh_ModInit() {
    Wh_SetFunctionHook((void*)CreateWindowExW, (void*)Create_Hook, (void**)&Create_Original);
    return TRUE;
}
void Wh_ModAfterInit() {
    // Folder windows that are open already.
    if (InExplorer()) InitOnceExecuteOnce(&g_once, Load, nullptr, nullptr);
}
// The page sees the settings change by itself. Without this, Windhawk would load
// the mod anew each time.
void Wh_ModSettingsChanged() {}
void Wh_ModBeforeUninit() {
    if (g_created) g_detach();
}
