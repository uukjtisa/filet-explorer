// The home page and search results, as one child window. Used by the Windhawk
// mod inside Explorer and by the preview program outside it.
#pragma once
#include <windows.h>

#ifdef FEX_BUILD
#define FEX_API extern "C" __declspec(dllexport)
#else
#define FEX_API extern "C" __declspec(dllimport)
#endif

enum FexItem { FexFile, FexFolder, FexDrive };
// What is done with the selected files.
enum FexAct { FexCopy, FexCut, FexDelete, FexErase, FexProperties, FexMenu, FexDrag, FexRename, FexRestore, FexRestoreAll, FexEmpty, FexOriginalBin };

struct FexHost {
    void* context;
    // Shows a folder in the tab, by a path or a shell name such as "::{...}".
    void (*navigate)(void* context, const wchar_t* path);
    void (*open)(void* context, const wchar_t* path);
    // Set only in a file picker: puts the file in the picker's name box, and
    // with `done` also presses its Open button. Null in Explorer.
    void (*choose)(void* context, const wchar_t* path, BOOL done);
    // Goes to the folder the file is in, with the file selected.
    void (*reveal)(void* context, const wchar_t* path);
    // The right-click menu, at a point on the screen.
    void (*menu)(void* context, const wchar_t* path, FexItem item, POINT at);
    void (*originalView)(void* context);
    // The view changed the query itself (a chip, a category, See all).
    void (*queryChanged)(void* context, const wchar_t* query);
    // A category or a "See all" was opened from the home page, and is shown.
    void (*opened)(void* context);
    // The person left a category by the arrow beside its name.
    void (*home)(void* context);
    // One line about the index or the results, for the status bar.
    void (*status)(void* context, const wchar_t* text);
    // Something for one or more files. Each path ends with a null, the last with
    // two; to rename, the new name comes before them. The point is for the menu. The view may be gone when it returns.
    void (*act)(void* context, FexAct what, const wchar_t* paths, POINT at);
};

FEX_API HWND FexCreate(HWND parent, const FexHost* host);
// An empty query shows the home page, or nothing when `folder` is set. `folder`
// is where the tab is, or null on This PC.
FEX_API void FexSetQuery(HWND view, const wchar_t* query, const wchar_t* folder);
// Whether the page without a query is only the drives, as on This PC, or all
// of it, as on Home.
FEX_API void FexSetDrivesOnly(HWND view, BOOL only);
// Keys typed in the search box that belong to the list. True when used.
FEX_API BOOL FexKey(HWND view, UINT key);
FEX_API void FexRefresh(HWND view);
// Files that were deleted or moved away, as in FexHost::act.
FEX_API void FexGone(HWND view, const wchar_t* paths);
// The Recycle Bin, or what is in it with `text` in its name or folder.
FEX_API void FexShowBin(HWND view, const wchar_t* text);
FEX_API void FexQuickLook(HWND view);
// Lets the person type a new name for what is selected.
FEX_API void FexStartRename(HWND view);
// In a picker: what may be shown ("srt,vtt", "folders", or empty for anything),
// and whether the picker is dark, which not every app's is.
FEX_API void FexSetPicker(HWND view, const wchar_t* only, BOOL dark);
// Opens a category as a click on the home page does.
FEX_API void FexOpenPage(HWND view, const wchar_t* query);
// What the page shows: its query, a name for it, and whether it is a category
// or a "See all" and not a search. False on the home page.
FEX_API BOOL FexGetState(HWND view, wchar_t* query, int querySize, wchar_t* name, int nameSize, BOOL* own);
// Moves the page to another host. Null while it has none.
FEX_API void FexSetHost(HWND view, const FexHost* host);
// A short message at the bottom of the page.
FEX_API void FexSay(HWND view, const wchar_t* text);

// For the mod: watch this process' Explorer windows, and stop doing so.
FEX_API void FexAttach();
FEX_API void FexDetach();
// A SHELLDLL_DefView was just made, on the calling thread.
FEX_API void FexViewCreated(HWND defView);
