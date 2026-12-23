// Puts the page into Explorer's tabs and listens to its search box.
//
// Each tab is a ShellTabWindowClass holding one SHELLDLL_DefView, which is made
// anew for every folder. The page is a child of that view, so it goes when the
// folder does. Nothing of Explorer is patched: folders are read and changed
// through IShellBrowser, and the search box through UI Automation.
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <exdisp.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <uiautomation.h>
#include <winrt/base.h>

#include <atomic>
#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "explorer/view/crawl.h"
#include "explorer/view/settings.h"
#include "explorer/view/sources.h"
#include "explorer/view/view.h"

namespace {

constexpr UINT WM_GETBROWSER = WM_USER + 7;  // Answered with the tab's IShellBrowser.
constexpr UINT_PTR SubclassId = 0xFE7;
constexpr UINT_PTR AttachTimer = 0xFE8;
constexpr wchar_t Bin[] = L"::{645FF040-5081-101B-9F08-00AA002F954E}";
constexpr wchar_t ThisPC[] = L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
constexpr wchar_t Home[] = L"::{F874310E-B6B7-47DC-BC84-B9E6B38F5903}";  // The full page; This PC has the drives.
constexpr wchar_t Settings[] = L"Software\\Filet-Explorer";

UINT msgAttach() { static UINT m = RegisterWindowMessageW(L"FiletExplorer.Attach"); return m; }
UINT msgQuery() { static UINT m = RegisterWindowMessageW(L"FiletExplorer.Query"); return m; }      // lParam: new std::wstring
UINT msgGo() { static UINT m = RegisterWindowMessageW(L"FiletExplorer.Go"); return m; }            // lParam: PIDL
UINT msgSay() { static UINT m = RegisterWindowMessageW(L"FiletExplorer.Say"); return m; }          // lParam: new std::wstring
UINT msgStop() { static UINT m = RegisterWindowMessageW(L"FiletExplorer.Stop"); return m; }
UINT msgDetach() { static UINT m = RegisterWindowMessageW(L"FiletExplorer.Detach"); return m; }

// What a tab was doing, kept while its views come and go. Only touched by the
// tab's own thread, except for finding it.
struct Tab {
    std::wstring folder;  // As the shell names it; ThisPC for This PC.
    std::wstring query;
    HWND spare = nullptr;    // The page, between one view and the next.
    std::wstring own;             // A category shown, which is no search.
    std::wstring place;           // The place in history the tab is at, or empty.
    bool typedHere = false;       // Typed in the box since coming to it.
    PIDLIST_ABSOLUTE next = nullptr;  // Where to go on to from there.
    bool leaving = false;    // For a folder we were asked to open.
    bool searching = false;  // On Explorer's own search page, which ours covers.
    std::wstring select;                 // To be selected in the next folder.
};
struct Page {
    HWND tab = nullptr, view = nullptr, button = nullptr;
    int tries = 0;
    bool ready = false;
    winrt::com_ptr<IContextMenu2> menu2;
    winrt::com_ptr<IContextMenu3> menu3;
};

std::mutex g_lock;

// Written only while %TEMP%\\filet-explorer.log exists, to follow what a tab does.
void note(const wchar_t* format, ...) {
    wchar_t path[MAX_PATH], line[1024];
    GetTempPathW(MAX_PATH, path);
    wcscat_s(path, L"filet-explorer.log");
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    va_list a;
    va_start(a, format);
    int n = _vsnwprintf_s(line, _TRUNCATE, format, a);
    va_end(a);
    if (n < 0) n = (int)wcslen(line);
    char out[3100];
    int m = sprintf_s(out, "%llu %lu ", GetTickCount64(), GetCurrentProcessId());
    m += WideCharToMultiByte(CP_UTF8, 0, line, n, out + m, 3000, nullptr, nullptr);
    out[m++] = '\n';
    DWORD done;
    WriteFile(f, out, m, &done, nullptr);
    CloseHandle(f);
}
std::map<HWND, Tab> g_tabs;
std::map<HWND, Page> g_pages;  // By SHELLDLL_DefView.
std::map<HWND, std::wstring> g_box;  // What each tab's search box says.
std::map<DWORD, HHOOK> g_hooks;
std::vector<std::pair<HWND, std::wstring>> g_write;  // Text to put in a window's search box.
std::atomic<bool> g_on{false};
thread_local std::vector<HWND> t_waiting;  // Views whose folder isn't known yet.
std::atomic<ULONGLONG> g_typed{0}, g_clicked{0};  // When the box last changed, and the mouse was last used.
std::atomic<HWND> g_typing{nullptr};  // The window whose search box has the keyboard.
// Never destroyed: Explorer exits without telling the mod, and a std::thread
// that is still running when it is destroyed ends the process with a crash.
std::thread& g_watch = *new std::thread;
HANDLE g_wake;

bool originalBin() {
    DWORD v = 0, n = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, Settings, L"OriginalBin", RRF_RT_REG_DWORD, nullptr, &v, &n);
    return v != 0;
}
bool original() {
    DWORD v = 0, n = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, Settings, L"OriginalView", RRF_RT_REG_DWORD, nullptr, &v, &n);
    return v;
}
bool isClass(HWND h, const wchar_t* name) {
    wchar_t c[64];
    return GetClassNameW(h, c, 64) && !wcscmp(c, name);
}
// A file picker, whichever app it belongs to. It stands in for the tab, since
// it answers for its folder just as a tab does.
bool isPicker(HWND h) { return isClass(h, L"#32770") && FindWindowExW(h, nullptr, L"DUIViewWndClassName", nullptr); }
bool inExplorer() {
    static const bool yes = [] {
        wchar_t p[MAX_PATH];
        GetModuleFileNameW(nullptr, p, MAX_PATH);
        return !_wcsicmp(PathFindFileNameW(p), L"explorer.exe");
    }();
    return yes;
}
HWND tabOf(HWND h) {
    if (HWND top = GetAncestor(h, GA_ROOT); isPicker(top)) return top;
    for (h = GetParent(h); h; h = GetParent(h))
        if (isClass(h, L"ShellTabWindowClass")) return h;
    return nullptr;
}
IShellBrowser* browserOf(HWND tab) { return (IShellBrowser*)SendMessageW(tab, WM_GETBROWSER, 0, 0); }
Page* pageOf(HWND def) {
    std::lock_guard g(g_lock);
    auto it = g_pages.find(def);
    return it == g_pages.end() ? nullptr : &it->second;
}
Tab& tabState(HWND tab) {
    std::lock_guard g(g_lock);
    return g_tabs[tab];
}
// By what kind of folder it is, since its name is in Windows' language.
bool isSearch(IPersistFolder2* folder, const std::wstring& name) {
    CLSID id{};
    static constexpr CLSID Results{0xE17D4FC0, 0x5564, 0x11D1, {0x83, 0xF2, 0x00, 0xA0, 0xC9, 0x0D, 0xC8, 0x49}};
    static constexpr CLSID Typed{0xB2952B16, 0x0E07, 0x4E5A, {0xB9, 0x93, 0x58, 0xC5, 0x2C, 0xB9, 0x4C, 0xAE}};
    HRESULT ok = folder->GetClassID(&id);
    wchar_t text[64] = L"";
    StringFromGUID2(id, text, 64);
    note(L"folder kind %08X %s", ok, text);
    if (SUCCEEDED(ok) && (id == Results || id == Typed)) return true;
    return name.find(L"search-ms:") != std::wstring::npos;
}

// The question in the name of one of Explorer's search pages.
std::wstring questionIn(const std::wstring& name) {
    if (name.find(L"search-ms:") == std::wstring::npos) {
        // "Search Results in This PC&mockups"
        size_t cut = name.find(L'&');
        return cut == std::wstring::npos ? L"" : name.substr(cut + 1);
    }
    if (size_t at = name.find(L"query="); at != std::wstring::npos) {
        at += 6;
        std::wstring part = name.substr(at, name.find(L'&', at) - at);
        DWORD n = (DWORD)part.size() + 1;
        if (SUCCEEDED(UrlUnescapeW(part.data(), nullptr, &n, URL_UNESCAPE_INPLACE | URL_UNESCAPE_AS_UTF8))) return part.c_str();
    }
    return {};
}

void post(HWND h, UINT m, std::wstring text) {
    auto* s = new std::wstring(std::move(text));
    if (!PostMessageW(h, m, 0, (LPARAM)s)) delete s;
}
void write(HWND top, std::wstring text) {
    {
        std::lock_guard g(g_lock);
        g_write.emplace_back(top, std::move(text));
    }
    SetEvent(g_wake);
}

// Results and categories lie over a folder, so Explorer's history knows nothing
// of them and Back would skip them. Before a folder is opened from one, the tab
// first goes to an empty folder that stands for it. Coming back there shows the
// same page again, and one more Back is where the person was before that.
struct Place {
    std::wstring query, scope;
    bool own = false;
    bool operator==(const Place&) const = default;
};
// Categories have a folder each, always the same, with an icon of its own: the
// tab and the address bar take their name and picture from it.
struct Category { const wchar_t *name, *query, *icon; };
constexpr Category Categories[] = {
    {L"All Photos", L"type:image", L"photos"},      {L"All Videos", L"type:video", L"videos"},         {L"All Audio", L"type:audio", L"audio"},
    {L"All Documents", L"type:document", L"documents"}, {L"All Archives", L"type:archive", L"archives"}, {L"All Apps", L"type:app", L"apps"},
    {L"New files", L"new:7d", L"new"},          {L"Recently opened", L"opened:recently", L"recent"}};
const Category* categoryNamed(std::wstring_view name) {
    for (auto& c : Categories)
        // Also without "All ", as they were called before: Back may lead there.
        for (const wchar_t* n : {c.name, wcsncmp(c.name, L"All ", 4) ? c.name : c.name + 4})
            if (CompareStringOrdinal(name.data(), (int)name.size(), n, -1, TRUE) == CSTR_EQUAL) return &c;
    return nullptr;
}
void giveIcon(const std::wstring& folder, const Category& c) {
    wchar_t dll[MAX_PATH];
    DWORD size = sizeof dll;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Filet-Explorer", L"View", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, dll, &size)) return;
    PathRemoveFileSpecW(dll);
    std::wstring text = std::wstring(L"\xFEFF[.ShellClassInfo]\r\nIconResource=") + dll + L"\\icons\\" + c.icon + L".ico,0\r\n", file = folder + L"\\desktop.ini";
    if (GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES) return;
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD done;
    WriteFile(h, text.data(), (DWORD)text.size() * 2, &done, nullptr);
    CloseHandle(h);
    SetFileAttributesW(folder.c_str(), FILE_ATTRIBUTE_READONLY);  // How a folder says it has one.
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, folder.c_str(), nullptr);
}
std::map<std::wstring, Place>& g_places = *new std::map<std::wstring, Place>;  // By folder.

const std::wstring& placesRoot() {
    static const std::wstring& root = *new std::wstring([] {
        PWSTR p = nullptr;
        std::wstring s;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) s = std::wstring(p) + L"\\Filet-Explorer";
        CoTaskMemFree(p);
        CreateDirectoryW(s.c_str(), nullptr);
        s += L"\\Search results";
        CreateDirectoryW(s.c_str(), nullptr);
        return s;
    }());
    return root;
}
bool isPlace(const std::wstring& folder) {
    auto& root = placesRoot();
    return folder.size() > root.size() + 1 && !_wcsnicmp(folder.c_str(), root.c_str(), root.size()) && folder[root.size()] == L'\\';
}
// The folder's name is what the tab and the address bar will say.
std::wstring placeFor(const Place& what, std::wstring name) {
    for (wchar_t& c : name)
        if (c < 32 || wcschr(L"\\/:*?\"<>|", c)) c = L' ';
    name = name.substr(0, 60);
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
    name.erase(0, name.find_first_not_of(L' '));
    if (name.empty()) name = L"Results";
    const Category* category = categoryNamed(name);
    std::lock_guard g(g_lock);
    // A search for "photos" isn't the category.
    for (int n = category && !what.own ? 2 : 1;; n++) {
        std::wstring path = placesRoot() + L"\\" + name + (n > 1 ? L" (" + std::to_wstring(n) + L")" : L"");
        auto it = g_places.find(path);
        if (it != g_places.end() && !(it->second == what)) continue;
        if (!CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
        if (category && what.own && n == 1) giveIcon(path, *category);
        g_places[path] = what;
        return path;
    }
}
// Those of earlier days. Only ever takes away folders that are empty.
void tidyPlaces() {
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((placesRoot() + L"\\*").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    auto ticks = [](FILETIME t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    do {
        if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY && f.cFileName[0] != L'.' && ticks(now) - ticks(f.ftCreationTime) > 7ull * 864000000000ull)
            RemoveDirectoryW((placesRoot() + L"\\" + f.cFileName).c_str());
    } while (FindNextFileW(h, &f));
    FindClose(h);
}

// Whether a network place answers. Any other trouble (a password, no rights) is
// left to Explorer, which knows how to ask.
bool answers(const std::wstring& path) {
    if (path.size() > 1 && path[1] == L':' && crawl::offline(path[0])) return false;
    if (!settings::get(settings::Net)) return true;
    const bool drive = path.size() >= 2 && path[1] == L':';
    if (!(path.rfind(L"\\\\", 0) == 0 || (drive && GetDriveTypeW(path.substr(0, 2).append(L"\\").c_str()) == DRIVE_REMOTE))) return true;
    // Its files are asked for: a drive can say from memory that it is there, and
    // Filet's do, long after the phone has gone.
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((path + (path.back() == L'\\' ? L"*" : L"\\*")).c_str(), &f);
    if (h != INVALID_HANDLE_VALUE) return FindClose(h), true;
    switch (GetLastError()) {
        case ERROR_REM_NOT_LIST: case ERROR_BAD_NETPATH: case ERROR_DEV_NOT_EXIST: case ERROR_BAD_NET_RESP: case ERROR_UNEXP_NET_ERR:
        case ERROR_NETNAME_DELETED: case ERROR_BAD_NET_NAME: case ERROR_SEM_TIMEOUT: case ERROR_CONNECTION_UNAVAIL: case ERROR_NO_NET_OR_BAD_PATH:
        case ERROR_NO_NETWORK: case ERROR_NETWORK_UNREACHABLE: case ERROR_HOST_UNREACHABLE: case ERROR_HOST_DOWN: case ERROR_NOT_CONNECTED: return false;
    }
    return true;
}
// The page's requests. The context is the SHELLDLL_DefView.
std::mutex g_askedLock;
std::map<HWND, unsigned> g_asked;  // How many places each page was asked for.
void navigate(void* context, const wchar_t* path) {
    auto def = (HWND)context;
    unsigned mine;
    {
        std::lock_guard g(g_askedLock);
        std::erase_if(g_asked, [](auto& a) { return !IsWindow(a.first); });
        mine = ++g_asked[def];
    }
    // Naming a folder on a phone can take seconds, so never on Explorer's thread.
    // Nor is Explorer sent to a drive that doesn't answer: it would open nothing
    // else in that tab until it gave up.
    std::thread([def, mine, name = std::wstring(path)] {
        const auto began = GetTickCount64();
        const bool there = answers(name);
        {
            // Another place was clicked meanwhile, and that is the one wanted.
            std::lock_guard g(g_askedLock);
            auto it = g_asked.find(def);
            if (it == g_asked.end() || it->second != mine) return;
        }
        note(L"asked %.2s: answers %d after %llu ms", name.c_str(), there, GetTickCount64() - began);
        if (!there) return post(def, msgSay(), (name.size() >= 2 && name[1] == L':' ? name.substr(0, 2) : L"That place") + L" isn't answering. It may be off, or on another network.");
        winrt::init_apartment();
        PIDLIST_ABSOLUTE id = nullptr;
        if (FAILED(SHParseDisplayName(name.c_str(), nullptr, &id, 0, nullptr))) post(def, msgSay(), L"That folder isn't there any more, or its drive is away.");
        else if (!PostMessageW(def, msgGo(), 0, (LPARAM)id)) CoTaskMemFree(id);
        winrt::uninit_apartment();
    }).detach();
}
// Goes to the folder a file is in and selects the file there.
void locate(HWND def, const std::wstring& path) {
    size_t cut = path.find_last_of(L'\\');
    if (cut == std::wstring::npos) return;
    if (Page* page = pageOf(def)) tabState(page->tab).select = path.substr(cut + 1);
    navigate(def, path.substr(0, cut == 2 ? 3 : cut).c_str());
}
void launch(void* context, const wchar_t* path) {
    auto def = (HWND)context;
    AllowSetForegroundWindow(ASFW_ANY);
    std::thread([def, file = std::wstring(path)] {
        // Never opened on the index's word alone.
        if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) {
            DWORD e = GetLastError();
            if (crawl::offline(file[0])) return post(def, msgSay(), crawl::tool().running ? L"That phone is offline, so only its name is known here." : L"That phone is offline. Open Filet Desktop Network Tool to reach it.");
            return post(def, msgSay(), e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? L"That file isn't there any more." : L"That file's drive can't be reached right now.");
        }
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::wstring folder = file.substr(0, file.rfind(L'\\') + 1);
        SHELLEXECUTEINFOW x{sizeof x};
        x.fMask = SEE_MASK_NOASYNC;
        x.lpFile = file.c_str();
        x.lpDirectory = folder.c_str();
        x.nShow = SW_SHOWNORMAL;
        if (ShellExecuteExW(&x)) SHAddToRecentDocs(SHARD_PATHW, file.c_str());
        CoUninitialize();
    }).detach();
}
// Everything Windows and other programs offer. Slow the first time: each
// program that adds an entry is loaded for it, 1.8 s for a file on the PC this was measured on.
void fullMenu(HWND def, const wchar_t* path, POINT at) {
    Page* page = pageOf(def);
    PIDLIST_ABSOLUTE id = nullptr;
    if (!page || FAILED(SHParseDisplayName(path, nullptr, &id, 0, nullptr))) return;
    winrt::com_ptr<IShellFolder> parent;
    PCUITEMID_CHILD child;
    winrt::com_ptr<IContextMenu> m;
    if (SUCCEEDED(SHBindToParent(id, IID_PPV_ARGS(parent.put()), &child)) &&
        SUCCEEDED(parent->GetUIObjectOf(def, 1, &child, IID_IContextMenu, nullptr, m.put_void()))) {
        HMENU h = CreatePopupMenu();
        if (SUCCEEDED(m->QueryContextMenu(h, 0, 1, 0x7FFF, CMF_NORMAL | CMF_EXPLORE))) {
            page->menu2 = m.try_as<IContextMenu2>();
            page->menu3 = m.try_as<IContextMenu3>();
            int cmd = TrackPopupMenuEx(h, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, def, nullptr);
            if ((page = pageOf(def))) page->menu2 = nullptr, page->menu3 = nullptr;
            if (cmd > 0) {
                CMINVOKECOMMANDINFOEX i{sizeof i};
                i.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE | CMIC_MASK_ASYNCOK;
                i.hwnd = GetAncestor(def, GA_ROOT);
                i.lpVerb = MAKEINTRESOURCEA(cmd - 1);
                i.lpVerbW = MAKEINTRESOURCEW(cmd - 1);
                i.nShow = SW_SHOWNORMAL;
                i.ptInvoke = at;
                m->InvokeCommand((CMINVOKECOMMANDINFO*)&i);
            }
        }
        DestroyMenu(h);
    }
    CoTaskMemFree(id);
}
// Puts the files themselves on the clipboard, or their paths as text.
void copy(HWND owner, const std::vector<std::wstring>& paths, bool asText, bool cut = false) {
    const size_t head = asText ? 0 : sizeof(DROPFILES);
    std::wstring text;
    for (auto& p : paths) {
        if (asText) text += (text.empty() ? L"\"" : L"\r\n\"") + p + L"\"";
        else text += p, text += L'\0';
    }
    const size_t bytes = (text.size() + 2) * sizeof(wchar_t);
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, head + bytes);
    if (!g) return;
    auto* p = (char*)GlobalLock(g);
    if (!asText) {
        auto* d = (DROPFILES*)p;
        d->pFiles = sizeof(DROPFILES);
        d->fWide = TRUE;
    }
    memcpy(p + head, text.data(), text.size() * sizeof(wchar_t));
    GlobalUnlock(g);
    if (OpenClipboard(owner)) {
        EmptyClipboard();
        if (SetClipboardData(asText ? CF_UNICODETEXT : CF_HDROP, g)) g = nullptr;
        if (HGLOBAL e = asText ? nullptr : GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD))) {
            *(DWORD*)GlobalLock(e) = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY | DROPEFFECT_LINK;
            GlobalUnlock(e);
            if (!SetClipboardData(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), e)) GlobalFree(e);
        }
        CloseClipboard();
    }
    if (g) GlobalFree(g);
}

void choose(void* context, const wchar_t* path, BOOL done);

bool isReal(const std::wstring& path) { return path.size() > 2 && path[1] == L':'; }  // Not a phone Windows shows by USB.
// Selected files as one object, for dragging and for their properties.
winrt::com_ptr<IDataObject> objectOf(const std::vector<std::wstring>& paths) {
    std::vector<PIDLIST_ABSOLUTE> ids;
    for (auto& p : paths)
        if (auto id = ILCreateFromPathW(p.c_str())) ids.push_back(id);
    winrt::com_ptr<IDataObject> out;
    winrt::com_ptr<IShellItemArray> all;
    if (!ids.empty() && SUCCEEDED(SHCreateShellItemArrayFromIDLists((UINT)ids.size(), (PCIDLIST_ABSOLUTE*)ids.data(), all.put())))
        all->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(out.put()));
    for (auto id : ids) CoTaskMemFree(id);
    return out;
}
// Takes the ones that aren't there any more out of the page's lists.
size_t tellGone(HWND def, const std::vector<std::wstring>& paths) {
    auto list = std::make_unique<std::wstring>();
    size_t n = 0;
    for (auto& p : paths)
        if (GetFileAttributesW((L"\\\\?\\" + p).c_str()) == INVALID_FILE_ATTRIBUTES) {
            DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) *list += p, *list += L'\0', n++;
        }
    if (n && PostMessageW(def, msgSay(), 2, (LPARAM)list.get())) list.release();
    return n;
}
// To the Recycle Bin, or for good, which Windows asks about first. It also asks
// when a file is too big for the bin or its drive has none, as on a network.
void remove(HWND def, std::vector<std::wstring> paths, bool forGood) {
    std::thread([def, top = GetAncestor(def, GA_ROOT), paths = std::move(paths), forGood] {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        std::wstring said;
        {
            winrt::com_ptr<IFileOperation> op;
            size_t n = 0;
            if (SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(op.put())))) {
                op->SetOwnerWindow(top);
                op->SetOperationFlags(forGood ? FOF_WANTNUKEWARNING : FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOFX_ADDUNDORECORD | FOFX_RECYCLEONDELETE);
                for (auto& p : paths) {
                    winrt::com_ptr<IShellItem> item;
                    if (SUCCEEDED(SHCreateItemFromParsingName(p.c_str(), nullptr, IID_PPV_ARGS(item.put()))) && SUCCEEDED(op->DeleteItem(item.get(), nullptr))) n++;
                }
                HRESULT ok = n ? op->PerformOperations() : E_FAIL;
                note(L"delete %d of %d, for good %d: %08X", (int)n, (int)paths.size(), forGood, ok);
            }
            const size_t gone = tellGone(def, paths);
            if (gone) said = (gone == 1 ? L"1 file" : std::to_wstring(gone) + L" files") + (forGood ? L" deleted" : L" deleted. Ctrl+Z in a folder brings back what went to the Recycle Bin");
        }
        if (!said.empty()) post(def, msgSay(), said);
        Sleep(1500);  // By now the index knows.
        PostMessageW(def, msgSay(), 1, 0);
        winrt::uninit_apartment();
    }).detach();
}
void rename(HWND def, std::wstring name, std::vector<std::wstring> paths) {
    std::thread([def, top = GetAncestor(def, GA_ROOT), name = std::move(name), paths = std::move(paths)] {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        {
            winrt::com_ptr<IFileOperation> op;
            if (SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(op.put())))) {
                op->SetOwnerWindow(top);
                op->SetOperationFlags(FOF_ALLOWUNDO | FOFX_ADDUNDORECORD);
                HRESULT ok = E_FAIL;
                if (paths.size() == 1) {
                    winrt::com_ptr<IShellItem> item;
                    if (SUCCEEDED(ok = SHCreateItemFromParsingName(paths[0].c_str(), nullptr, IID_PPV_ARGS(item.put())))) ok = op->RenameItem(item.get(), name.c_str(), nullptr);
                } else if (auto all = objectOf(paths)) ok = op->RenameItems(all.get(), name.c_str());
                if (SUCCEEDED(ok)) ok = op->PerformOperations();
                note(L"rename %d: %08X", (int)paths.size(), ok);
            }
        }
        tellGone(def, paths);
        for (int wait : {700, 1500}) {
            Sleep(wait);
            PostMessageW(def, msgSay(), 1, 0);
        }
        winrt::uninit_apartment();
    }).detach();
}

// Explorer's own menu. Only a list of Explorer's can show it, so there is one,
// out of sight, that is filled with the files that were clicked here and then
// asked for its menu. The new menu of Windows 11 is a service of the browser
// around a list (CDefView::TryGetContextMenuPresenter); this list's asks the
// tab's. Without it the list shows the old menu, as under "Show more options".
constexpr wchar_t MenuClass[] = L"FiletExplorerMenu";
constexpr UINT WM_RENAME = WM_APP + 1;
struct MenuList;
void navigateTo(HWND def, PCIDLIST_ABSOLUTE id);
struct MenuSite : winrt::implements<MenuSite, ::IServiceProvider, IExplorerBrowserEvents> {
    HWND tab = nullptr, def = nullptr;
    bool filling = false, asked = false;
    HRESULT STDMETHODCALLTYPE QueryService(REFGUID service, REFIID iid, void** out) noexcept override {
        *out = nullptr;
        static constexpr GUID Presenter{0xb306c5b1, 0xb4f2, 0x473c, {0xb6, 0xff, 0x70, 0x1b, 0x24, 0x6c, 0xe2, 0xd2}};
        if (service != Presenter) return E_NOINTERFACE;
        asked = true;
        auto* b = browserOf(tab);
        HRESULT ok = b ? IUnknown_QueryService(b, service, iid, out) : E_NOINTERFACE;
        note(L"menu: Windows 11's %08X", ok);
        return ok;
    }
    // "Open" on a folder is for the tab, not for the list out of sight.
    HRESULT STDMETHODCALLTYPE OnNavigationPending(PCIDLIST_ABSOLUTE id) noexcept override {
        if (filling) return S_OK;
        navigateTo(def, id);
        return E_ABORT;
    }
    HRESULT STDMETHODCALLTYPE OnViewCreated(IShellView*) noexcept override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnNavigationComplete(PCIDLIST_ABSOLUTE) noexcept override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnNavigationFailed(PCIDLIST_ABSOLUTE) noexcept override { return S_OK; }
};
struct MenuList {
    HWND host = nullptr, tab = nullptr, def = nullptr;
    winrt::com_ptr<IExplorerBrowser> browser;
    winrt::com_ptr<MenuSite> site;
    std::vector<std::wstring> paths;
    POINT at{};
    ULONGLONG since = 0;
    bool shown = false;
    int tries = 0;
};
thread_local std::unique_ptr<MenuList> t_menu;
void ownMenu(HWND def, const std::vector<std::wstring>& paths, POINT at);

void menuReady(MenuList& m) {
    winrt::com_ptr<IFolderView2> v;
    int n = 0;
    const auto gone = GetTickCount64() - m.since;
    const bool full = SUCCEEDED(m.browser->GetCurrentView(IID_PPV_ARGS(v.put()))) && SUCCEEDED(v->ItemCount(SVGIO_ALLVIEW, &n)) && n >= (int)m.paths.size();
    if (!full && gone < 2500) return;
    KillTimer(m.host, 1);
    m.site->filling = false;
    if (!n) {
        note(L"menu: nothing in the list after %llu ms", gone);
        return ownMenu(m.def, m.paths, m.at);
    }
    if (m.tries % 4 == 0) for (int i = 0; i < n; i++) v->SelectItem(i, SVSI_SELECT | (i ? 0 : SVSI_FOCUSED));
    HWND view = nullptr;
    v.as<IShellView>()->GetWindow(&view);
    HWND list = FindWindowExW(view, nullptr, L"DirectUIHWND", nullptr);
    note(L"menu: %d of %d in the list after %llu ms", n, (int)m.paths.size(), gone);
    m.shown = true;
    SetTimer(m.host, 2, 600, nullptr);  // What the menu does to the files is seen from here.
    // A list only answers a click on itself. So it goes under the page, where the
    // rest of the tab covers it, with its first file below the mouse.
    PITEMID_CHILD first = nullptr;
    POINT p{30, 40}, corner{};
    if (SUCCEEDED(v->Item(0, &first))) {
        v->GetItemPosition(first, &p);
        CoTaskMemFree(first);
    }
    ClientToScreen(view, &corner);
    RECT is;
    GetWindowRect(m.host, &is);
    POINT to{m.at.x - (corner.x - is.left) - p.x - 24, m.at.y - (corner.y - is.top) - p.y - 10};
    ScreenToClient(m.tab, &to);
    SetWindowPos(m.host, HWND_BOTTOM, to.x, to.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    SetFocus(list ? list : view);  // Without it a list shows no menu.
    auto site = m.site;
    site->asked = false;
    const HWND host = m.host;
    const auto began = GetTickCount64();
    SendMessageW(view, WM_CONTEXTMENU, (WPARAM)(list ? list : view), MAKELPARAM(m.at.x, m.at.y));
    if (site->asked || GetTickCount64() - began > 60 || !t_menu || t_menu->host != host) return;
    // Nothing came of it: the files aren't laid out yet.
    if (++m.tries < 15) {
        SetTimer(host, 1, 15, nullptr);
        return;
    }
    note(L"menu: the list showed none");
    ownMenu(m.def, std::vector(m.paths), m.at);
}
LRESULT CALLBACK onMenuHost(HWND h, UINT msg, WPARAM w, LPARAM l) {
    MenuList* m = t_menu && t_menu->host == h ? t_menu.get() : nullptr;
    if (m && msg == WM_TIMER && w == 1) {
        menuReady(*m);
        return 0;
    }
    if (m && msg == WM_TIMER && w == 2) {
        if (GetTickCount64() - m->since > 120000 || !IsWindow(m->def)) KillTimer(h, 2);
        else if (size_t n = tellGone(m->def, m->paths)) {
            std::erase_if(m->paths, [](auto& p) { return GetFileAttributesW((L"\\\\?\\" + p).c_str()) == INVALID_FILE_ATTRIBUTES; });
            PostMessageW(m->def, msgSay(), 1, 0);
        }
        return 0;
    }
    // Rename opens a box in the list, where nobody sees it.
    if (m && m->shown && msg == WM_PARENTNOTIFY && LOWORD(w) == WM_CREATE && isClass((HWND)l, L"Edit")) PostMessageW(h, WM_RENAME, 0, l);
    if (m && msg == WM_RENAME) {
        if (IsWindow((HWND)l)) SendMessageW((HWND)l, WM_KEYDOWN, VK_ESCAPE, 0);
        if (Page* page = pageOf(m->def); page && page->view) {
            SetFocus(page->view);
            FexStartRename(page->view);
        }
        return 0;
    }
    if (m && msg == WM_DESTROY) {
        if (m->browser) {
            if (auto s = m->browser.try_as<IObjectWithSite>()) s->SetSite(nullptr);
            m->browser->Destroy();
            m->browser = nullptr;
        }
        m->host = nullptr;
    }
    return DefWindowProcW(h, msg, w, l);
}
bool explorerMenu(HWND def, const std::vector<std::wstring>& paths, POINT at) {
    Page* page = pageOf(def);
    if (!page || isPicker(page->tab) || paths.empty() || settings::get(settings::Menu)) return false;
    HWND tab = page->tab;
    auto data = objectOf(paths);
    if (!data) return false;
    // A new list each time: one that is filled again shows no second menu.
    if (t_menu && t_menu->host) DestroyWindow(t_menu->host);
    {
        HINSTANCE self;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&onMenuHost, &self);
        WNDCLASSW c{};
        c.lpfnWndProc = onMenuHost;
        c.hInstance = self;
        c.lpszClassName = MenuClass;
        RegisterClassW(&c);
        t_menu = std::make_unique<MenuList>();
        auto& m = *t_menu;
        m.tab = tab;
        m.host = CreateWindowExW(0, MenuClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, -3000, -3000, 600, 400, tab, nullptr, self, nullptr);
        m.site = winrt::make_self<MenuSite>();
        m.site->tab = tab;
        RECT r{0, 0, 600, 400};
        FOLDERSETTINGS how{FVM_DETAILS, FWF_NOSUBFOLDERS | FWF_NOCOLUMNHEADER | FWF_FULLROWSELECT};
        HRESULT ok = m.host ? CoCreateInstance(CLSID_ExplorerBrowser, nullptr, CLSCTX_ALL, IID_PPV_ARGS(m.browser.put())) : E_FAIL;
        if (SUCCEEDED(ok)) {
            if (auto s = m.browser.try_as<IObjectWithSite>()) s->SetSite(static_cast<::IServiceProvider*>(m.site.get()));
            m.browser->SetOptions(EBO_NOBORDER | EBO_NOTRAVELLOG | EBO_NOPERSISTVIEWSTATE);
            ok = m.browser->Initialize(m.host, &r, &how);
            DWORD cookie;
            m.browser->Advise(m.site.get(), &cookie);
        }
        if (FAILED(ok)) {
            note(L"menu: no list, %08X", ok);
            if (m.host) DestroyWindow(m.host);
            t_menu = nullptr;
            return false;
        }
    }
    auto& m = *t_menu;
    m.def = m.site->def = def;
    m.paths = paths;
    m.at = at;
    m.shown = false;
    m.tries = 0;
    m.since = GetTickCount64();
    m.site->filling = true;
    KillTimer(m.host, 2);
    HRESULT ok = m.browser->FillFromObject(data.get(), EBF_NODROPTARGET);
    if (FAILED(ok)) {
        note(L"menu: can't fill the list, %08X", ok);
        m.site->filling = false;
        return false;
    }
    SetTimer(m.host, 1, 10, nullptr);
    return true;
}
void navigateTo(HWND def, PCIDLIST_ABSOLUTE id) {
    if (auto* own = ILCloneFull(id); own && !PostMessageW(def, msgGo(), 0, (LPARAM)own)) CoTaskMemFree(own);
}
void menuOf(HWND def, const wchar_t* where, FexItem item, POINT at);

void setOriginalBin(void* context, DWORD on) {
    RegSetKeyValueW(HKEY_CURRENT_USER, Settings, L"OriginalBin", REG_DWORD, &on, sizeof on);
    PostMessageW((HWND)context, msgAttach(), 1, 0);
}
// The Recycle Bin. What is done to files in it is done by Windows' own commands
// for them, so names, the places they were in and undo stay right.
bool isBinned(const std::wstring& path) { return path.size() > 15 && !_wcsnicmp(path.c_str() + 1, L":\\$Recycle.Bin\\", 15); }
struct Binned {
    winrt::com_ptr<IShellFolder> bin;
    std::vector<PITEMID_CHILD> ids;
    ~Binned() { for (auto id : ids) CoTaskMemFree(id); }
};
// `paths` as they lie on the drive; all of them when empty.
void findBinned(Binned& b, const std::vector<std::wstring>& paths) {
    PIDLIST_ABSOLUTE at = nullptr;
    if (FAILED(SHGetKnownFolderIDList(FOLDERID_RecycleBinFolder, 0, nullptr, &at))) return;
    SHBindToObject(nullptr, at, nullptr, IID_PPV_ARGS(b.bin.put()));
    CoTaskMemFree(at);
    winrt::com_ptr<IEnumIDList> each;
    if (!b.bin || b.bin->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS | SHCONTF_INCLUDEHIDDEN | SHCONTF_INCLUDESUPERHIDDEN, each.put()) != S_OK) return;
    auto less = [](const std::wstring& x, const std::wstring& y) { return _wcsicmp(x.c_str(), y.c_str()) < 0; };
    std::set<std::wstring, decltype(less)> want(paths.begin(), paths.end(), less);
    PITEMID_CHILD id = nullptr;
    while (each->Next(1, &id, nullptr) == S_OK) {
        bool take = paths.empty();
        STRRET s{};
        PWSTR name = nullptr;
        if (!take && SUCCEEDED(b.bin->GetDisplayNameOf(id, SHGDN_FORPARSING, &s)) && SUCCEEDED(StrRetToStrW(&s, id, &name))) take = want.count(name) != 0;
        CoTaskMemFree(name);
        if (take) b.ids.push_back(id);
        else CoTaskMemFree(id);
        if (!paths.empty() && b.ids.size() == want.size()) break;
    }
}
HRESULT binVerb(HWND top, const std::vector<std::wstring>& paths, const char* verb) {
    Binned b;
    findBinned(b, paths);
    if (b.ids.empty()) return S_FALSE;
    winrt::com_ptr<IContextMenu> m;
    HRESULT ok = b.bin->GetUIObjectOf(top, (UINT)b.ids.size(), (PCUITEMID_CHILD*)b.ids.data(), IID_IContextMenu, nullptr, m.put_void());
    if (FAILED(ok)) return ok;
    HMENU h = CreatePopupMenu();
    m->QueryContextMenu(h, 0, 1, 0x7FFF, CMF_NORMAL);
    CMINVOKECOMMANDINFO i{sizeof i};
    i.fMask = CMIC_MASK_NOASYNC;
    i.hwnd = top;
    i.lpVerb = verb;
    i.nShow = SW_SHOWNORMAL;
    ok = m->InvokeCommand(&i);
    DestroyMenu(h);
    note(L"bin: %S on %d: %08X", verb, (int)b.ids.size(), ok);
    return ok;
}
void binAct(HWND def, FexAct what, std::vector<std::wstring> paths, POINT at) {
    HWND top = GetAncestor(def, GA_ROOT);
    if (what == FexMenu) {
        enum { Open = 1, Look, Restore, Cut, Delete, Properties };
        HMENU h = CreatePopupMenu();
        const bool folder = paths.size() == 1 && GetFileAttributesW(paths[0].c_str()) & FILE_ATTRIBUTE_DIRECTORY;
        AppendMenuW(h, folder ? MF_GRAYED : 0, Open, L"&Open");
        AppendMenuW(h, 0, Look, L"&Quick look\tSpace");
        AppendMenuW(h, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(h, 0, Restore, L"R&estore");
        AppendMenuW(h, 0, Cut, L"Cu&t\tCtrl+X");
        AppendMenuW(h, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(h, 0, Delete, L"&Delete for good\tDel");
        AppendMenuW(h, 0, Properties, L"P&roperties");
        SetMenuDefaultItem(h, Open, FALSE);
        int cmd = TrackPopupMenuEx(h, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, def, nullptr);
        DestroyMenu(h);
        if (cmd == Open) {
            int n = 0;
            for (auto& p : paths)
                if (!(GetFileAttributesW(p.c_str()) & FILE_ATTRIBUTE_DIRECTORY) && n++ < 15) launch(def, p.c_str());
            return;
        }
        if (cmd == Look) {
            if (Page* page = pageOf(def); page && page->view) FexQuickLook(page->view);
            return;
        }
        what = cmd == Restore ? FexRestore : cmd == Cut ? FexCut : cmd == Delete ? FexDelete : cmd == Properties ? FexProperties : FexMenu;
        if (what == FexMenu) return;
    }
    switch (what) {
        case FexCopy: return post(def, msgSay(), L"Deleted files can't be copied. Restore them, or cut and paste.");
        case FexCut:  // These two live on after the call, so on Explorer's own thread.
            if (SUCCEEDED(binVerb(top, paths, "cut"))) post(def, msgSay(), L"Cut. Paste in any folder to take it out of the bin.");
            return;
        case FexProperties: binVerb(top, paths, "properties"); return;
        case FexDrag: {
            Binned b;
            findBinned(b, paths);
            winrt::com_ptr<IDataObject> o;
            if (b.ids.empty() || FAILED(b.bin->GetUIObjectOf(def, (UINT)b.ids.size(), (PCUITEMID_CHILD*)b.ids.data(), IID_IDataObject, nullptr, o.put_void()))) return;
            DWORD did = 0;
            SHDoDragDrop(def, o.get(), nullptr, DROPEFFECT_MOVE, &did);
            return;
        }
        case FexRestoreAll:
            if (MessageBoxW(top, L"Put everything in the Recycle Bin back where it was?", L"Restore all", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
            paths.clear();
            break;
        case FexEmpty:
        case FexRestore:
        case FexDelete:
        case FexErase: break;
        default: return;
    }
    std::thread([def, top, what, paths = std::move(paths)] {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        if (what == FexEmpty) SHEmptyRecycleBinW(top, nullptr, 0);
        else binVerb(top, paths, what == FexRestore || what == FexRestoreAll ? "undelete" : "delete");
        const size_t n = tellGone(def, paths);
        if (n) post(def, msgSay(), (n == 1 ? L"1 item" : std::to_wstring(n) + L" items") + (what == FexRestore ? L" restored" : L" deleted for good"));
        PostMessageW(def, msgSay(), 1, 0);
        winrt::uninit_apartment();
    }).detach();
}
void act(void* context, FexAct what, const wchar_t* list, POINT at) {
    auto def = (HWND)context;
    std::vector<std::wstring> all, real;
    for (const wchar_t* p = list; *p; p += wcslen(p) + 1) all.push_back(p);
    if (what == FexOriginalBin) return setOriginalBin(def, 1);
    if (what == FexRestoreAll || what == FexEmpty || (!all.empty() && isBinned(all[0]))) return binAct(def, what, std::move(all), at);
    std::wstring name;
    if (what == FexRename && !all.empty()) name = all[0], all.erase(all.begin());
    for (auto& p : all)
        if (isReal(p)) real.push_back(p);
    if (what == FexMenu && real.size() == all.size() && !(at.x & 0x40000000) && explorerMenu(def, real, at)) return;
    at.x &= ~0x40000000;
    if (what == FexMenu) {
        enum { Open = 1, Copy, Cut, CopyPath, Delete, Properties };
        HMENU h = CreatePopupMenu();
        const UINT can = real.empty() ? MF_GRAYED : 0;
        AppendMenuW(h, MF_STRING, Open, L"&Open");
        AppendMenuW(h, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(h, can, Cut, L"Cu&t");
        AppendMenuW(h, can, Copy, L"&Copy");
        AppendMenuW(h, can, CopyPath, L"Copy as &path");
        AppendMenuW(h, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(h, can, Delete, L"&Delete");
        AppendMenuW(h, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(h, can, Properties, L"P&roperties");
        int cmd = TrackPopupMenuEx(h, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, def, nullptr);
        DestroyMenu(h);
        if (cmd == Open) {
            int n = 0;
            for (auto& p : all)
                if (DWORD a = GetFileAttributesW(p.c_str()); a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) && n++ < 15) launch(def, p.c_str());
            return;
        }
        if (cmd == CopyPath) return copy(def, real, true);
        if (cmd != Copy && cmd != Cut && cmd != Delete && cmd != Properties) return;
        what = cmd == Copy ? FexCopy : cmd == Cut ? FexCut : cmd == Delete ? (GetKeyState(VK_SHIFT) < 0 ? FexErase : FexDelete) : FexProperties;
    }
    if (real.empty()) return post(def, msgSay(), L"That only works for files on a drive with a letter.");
    switch (what) {
        case FexCopy:
        case FexCut:
            copy(def, real, false, what == FexCut);
            post(def, msgSay(), (real.size() == 1 ? L"1 file" : std::to_wstring(real.size()) + L" files") + (what == FexCut ? L" cut" : L" copied") + L". Paste in any folder.");
            break;
        case FexDelete:
        case FexErase: remove(def, real, what == FexErase); break;
        case FexRename: rename(def, name, real); break;
        case FexProperties:
            if (real.size() == 1) SHObjectProperties(GetAncestor(def, GA_ROOT), SHOP_FILEPATH, real[0].c_str(), nullptr);
            else if (auto o = objectOf(real)) SHMultiFileProperties(o.get(), 0);
            break;
        case FexDrag:
            if (auto o = objectOf(real)) {
                DWORD did = 0;
                HRESULT ok = SHDoDragDrop(def, o.get(), nullptr, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &did);
                note(L"dragged %d files: %08X, effect %u", (int)real.size(), ok, did);
                // A move goes on after the drop, and isn't always told of.
                if (ok == DRAGDROP_S_DROP) std::thread([def, real] {
                    for (int i = 0; i < 12 && tellGone(def, real) < real.size(); i++) Sleep(500);
                    PostMessageW(def, msgSay(), 1, 0);
                }).detach();
            }
            break;
        default: break;
    }
}

// A row stands for a file that is somewhere else, so it gets a shortcut's menu,
// which needs nothing loaded and appears at once.
void menu(void* context, const wchar_t* where, FexItem item, POINT at) {
    if (isBinned(where)) return binAct((HWND)context, FexMenu, {where}, at);
    if (item != FexDrive && isReal(where) && explorerMenu((HWND)context, {where}, at)) return;
    menuOf((HWND)context, where, item, at);
}
// For when Explorer's can't be had.
void ownMenu(HWND def, const std::vector<std::wstring>& paths, POINT at) {
    if (paths.size() == 1) {
        const DWORD a = GetFileAttributesW(paths[0].c_str());
        return menuOf(def, paths[0].c_str(), a != INVALID_FILE_ATTRIBUTES && a & FILE_ATTRIBUTE_DIRECTORY ? FexFolder : FexFile, at);
    }
    std::wstring list;
    for (auto& p : paths) list += p, list += L'\0';
    list += L'\0';
    act(def, FexMenu, list.c_str(), {at.x | 0x40000000, at.y});
}
void menuOf(HWND def, const wchar_t* where, FexItem item, POINT at) {
    std::wstring path = where;
    enum { Open = 1, Location, With, Window, Copy, CopyPath, Properties, More, Cut, Delete, ReadNow, StopReading, NeverRead };
    const bool real = isReal(path);
    Page* in = pageOf(def);
    const bool changes = item != FexDrive && !(in && isPicker(in->tab));
    HMENU h = CreatePopupMenu();
    auto add = [&](UINT id, const wchar_t* text) { AppendMenuW(h, MF_STRING, id, text); };
    auto gap = [&] { AppendMenuW(h, MF_SEPARATOR, 0, nullptr); };
    add(Open, L"&Open");
    if (item != FexDrive) add(Location, item == FexFolder ? L"Open folder &location" : L"Open file &location");
    if (item == FexFile) add(With, L"Open &with\u2026");
    else if (real) add(Window, L"Open in new &window");
    crawl::Drive network;
    if (item == FexDrive && path.size() == 3 && crawl::tool().there)
        for (auto& d : crawl::drives())
            if (d.letter == path[0]) network = d;
    if (network.letter) {
        const bool reading = network.state == crawl::Reading || network.want;
        gap();
        if (reading) add(StopReading, L"&Stop indexing");
        else add(ReadNow, network.part ? L"&Go on indexing" : L"&Index now");
        AppendMenuW(h, MF_STRING | (network.never ? MF_CHECKED : 0), NeverRead, L"&Never index this drive");
    }
    if (real) {
        gap();
        if (changes) add(Cut, L"Cu&t");
        if (item != FexDrive) add(Copy, L"&Copy");
        add(CopyPath, L"Copy as &path");
        gap();
        if (changes) add(Delete, L"&Delete"), gap();
        add(Properties, L"P&roperties");
    }
    gap();
    add(More, L"&Show more options");
    SetMenuDefaultItem(h, Open, FALSE);
    int cmd = TrackPopupMenuEx(h, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, def, nullptr);
    DestroyMenu(h);
    switch (cmd) {
        case Open:
            if (item != FexFile) navigate(def, path.c_str());
            else if (Page* p = pageOf(def); p && isPicker(p->tab)) choose(def, path.c_str(), TRUE);
            else launch(def, path.c_str());
            break;
        case Location: locate(def, path); break;
        case With:
            std::thread([path] {
                CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                OPENASINFO i{path.c_str(), nullptr, OAIF_EXEC | OAIF_ALLOW_REGISTRATION};
                SHOpenWithDialog(nullptr, &i);
                CoUninitialize();
            }).detach();
            break;
        case Window: ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"\"" + path + (path.back() == L'\\' ? L"\\\"" : L"\"")).c_str(), nullptr, SW_SHOWNORMAL); break;
        case Copy: copy(def, {path}, false); break;
        case Cut: copy(def, {path}, false, true); break;
        case Delete: remove(def, {path}, GetKeyState(VK_SHIFT) < 0); break;
        case CopyPath: copy(def, {path}, true); break;
        case ReadNow: crawl::readNow(network.letter); break;
        case StopReading: crawl::stop(network.letter); break;
        case NeverRead: crawl::never(network.letter, !network.never); break;
        case Properties: SHObjectProperties(GetAncestor(def, GA_ROOT), SHOP_FILEPATH, path.c_str(), nullptr); break;
        case More: fullMenu(def, path.c_str(), at); break;
    }
}
void show(HWND def);
void setOriginal(void* context, DWORD on) {
    RegSetKeyValueW(HKEY_CURRENT_USER, Settings, L"OriginalView", REG_DWORD, &on, sizeof on);
    PostMessageW((HWND)context, msgAttach(), 1, 0);
}
void toOriginal(void* context) { setOriginal(context, 1); }
void queryChanged(void* context, const wchar_t* q) {
    auto def = (HWND)context;
    Page* page = pageOf(def);
    if (!page) return;
    tabState(page->tab).query = q;
    write(GetAncestor(def, GA_ROOT), q);
    if (!*q) PostMessageW(def, msgAttach(), 1, 0);
}
void goHome(void* context) {
    Page* page = pageOf((HWND)context);
    if (!page) return;
    Tab& t = tabState(page->tab);
    t.own.clear();
    if (!t.place.empty()) navigate(context, Home);
}
// A category goes into Explorer's history at once, so the tab gets its name.
void opened(void* context) {
    Page* page = pageOf((HWND)context);
    {
        // A drive that is still being asked mustn't open over it later.
        std::lock_guard g(g_askedLock);
        g_asked[(HWND)context]++;
    }
    if (page && !isPicker(page->tab)) PostMessageW((HWND)context, msgGo(), 0, 0);
}
void status(void* context, const wchar_t* text) {
    // For programs that read the status bar; Explorer itself doesn't show it.
    Page* page = pageOf((HWND)context);
    if (!page) return;
    if (auto* b = browserOf(page->tab)) b->SetStatusTextSB(text);
}

int stripTall(HWND def) { return MulDiv(40, GetDpiForWindow(def), 96); }
void layout(HWND def) {
    Page* page = pageOf(def);
    if (!page) return;
    RECT r;
    GetClientRect(def, &r);
    if (page->view) SetWindowPos(page->view, HWND_TOP, 0, 0, r.right, r.bottom, SWP_NOACTIVATE);
    if (page->button) {
        // A strip of its own over the list, which is moved down for it.
        SetWindowPos(page->button, HWND_TOP, 0, 0, r.right, stripTall(def), SWP_NOACTIVATE);
        if (HWND list = FindWindowExW(def, nullptr, L"DirectUIHWND", nullptr)) SetWindowPos(list, nullptr, 0, stripTall(def), r.right, r.bottom - stripTall(def), SWP_NOACTIVATE | SWP_NOZORDER);
    }
}

winrt::com_ptr<IWebBrowser2> webOf(HWND tab) {
    winrt::com_ptr<IWebBrowser2> web;
    if (auto* b = browserOf(tab)) IUnknown_QueryService(b, SID_SWebBrowserApp, IID_PPV_ARGS(web.put()));
    return web;
}
// Typing makes Explorer leave for its own search page. That page takes seconds
// to load, the tab can't open anything meanwhile, and ours already shows the
// answer, so the move is called off.
void stopSearch(HWND tab) {
    if (auto web = webOf(tab)) note(L"tab %p stop: %08X", tab, web->Stop());
}

winrt::com_ptr<IFileDialog> dialogOf(HWND picker) {
    winrt::com_ptr<IFileDialog> d;
    if (auto* b = browserOf(picker)) IUnknown_QueryService(b, SID_SExplorerBrowserFrame, IID_PPV_ARGS(d.put()));
    return d;
}
// The kinds of file the picker takes: "srt,vtt", "folders", or empty for any.
std::wstring kindsIn(HWND picker) {
    if (auto d = dialogOf(picker)) {
        FILEOPENDIALOGOPTIONS o = 0;
        if (SUCCEEDED(d->GetOptions(&o)) && o & FOS_PICKFOLDERS) return L"folders";
    }
    // Only its label says, as in "Custom files (*.srt;*.vtt)". Without any
    // pattern there, everything is shown and the app has the last word.
    std::wstring label;
    EnumChildWindows(picker, [](HWND h, LPARAM l) -> BOOL {
        wchar_t t[1024];
        if (!isClass(h, L"ComboBox") || !IsWindowVisible(h) || !GetWindowTextW(h, t, 1024) || !wcsstr(t, L"*.")) return TRUE;
        *(std::wstring*)l = t;
        return FALSE;
    }, (LPARAM)&label);
    std::wstring out;
    for (size_t at = 0; (at = label.find(L"*.", at)) != std::wstring::npos;) {
        size_t end = at += 2;
        while (end < label.size() && (iswalnum(label[end]) || label[end] == L'_')) end++;
        if (end == at) return {};  // "*.*"
        out += (out.empty() ? L"" : L",") + label.substr(at, end - at);
    }
    return out;
}
// Not every app has dark pickers. The folder tree's own background tells.
bool darkIn(HWND picker) {
    COLORREF c = CLR_NONE;
    EnumChildWindows(picker, [](HWND h, LPARAM l) -> BOOL {
        if (!isClass(h, L"SysTreeView32")) return TRUE;
        *(COLORREF*)l = (COLORREF)SendMessageW(h, TVM_GETBKCOLOR, 0, 0);
        return FALSE;
    }, (LPARAM)&c);
    if (c == CLR_NONE || c == (COLORREF)-1) c = GetSysColor(COLOR_WINDOW);
    return GetRValue(c) * 3 + GetGValue(c) * 6 + GetBValue(c) < 1280;
}
void choose(void* context, const wchar_t* path, BOOL done) {
    Page* page = pageOf((HWND)context);
    if (!page) return;
    HWND picker = page->tab;
    auto d = dialogOf(picker);
    bool put = d && SUCCEEDED(d->SetFileName(path));
    for (int id : {1148, 1152, 1001}) {
        if (put) break;
        if (HWND e = GetDlgItem(picker, id)) put = SendMessageW(e, WM_SETTEXT, 0, (LPARAM)path);
    }
    // Saving over a file is only ever done with the picker's own button.
    winrt::com_ptr<IFileSaveDialog> saving = d ? d.try_as<IFileSaveDialog>() : nullptr;
    if (put && done && !saving) PostMessageW(picker, WM_COMMAND, IDOK, (LPARAM)GetDlgItem(picker, IDOK));
}

// Puts up, changes or takes down the page, whichever this tab needs now.
// Explorer brings its list to the front once a folder has loaded, over the page.
LRESULT CALLBACK onList(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    if (m == WM_WINDOWPOSCHANGING) {
        Page* page = pageOf(GetParent(h));
        if (page && page->view) ((WINDOWPOS*)l)->flags |= SWP_NOZORDER;
        if (page && page->button && isClass(h, L"DirectUIHWND")) {
            // Explorer gives the list all of the room again whenever it can.
            RECT r;
            GetClientRect(GetParent(h), &r);
            auto& p = *(WINDOWPOS*)l;
            const int top = stripTall(GetParent(h));
            p.x = 0, p.y = top, p.cx = r.right, p.cy = std::max(0L, r.bottom - top);
            p.flags &= ~(SWP_NOMOVE | SWP_NOSIZE);
        }
    }
    if (m == WM_NCDESTROY) RemoveWindowSubclass(h, onList, id);
    return DefSubclassProc(h, m, w, l);
}
void show(HWND def) {
    Page* page = pageOf(def);
    if (!page || !page->ready) return;
    Tab& t = tabState(page->tab);
    const bool home = t.folder == Home;
    // A picker has no other way to the page, so the switches are not for it.
    const bool picks = isPicker(page->tab), bin = t.folder == Bin && t.own.empty() && settings::get(settings::Bin);
    bool pc = (t.folder == ThisPC && (picks || settings::get(settings::Pc))) || home || bin;
    bool results = (!t.query.empty() && (picks || settings::get(settings::Search))) || !t.own.empty(), old = bin ? originalBin() : original();
    if (bin && old) results = false;  // Windows' own search of it, then.
    if (results || (pc && !old)) {
        if (!page->view) {
            // What is selected underneath mustn't be reached by Delete or F2.
            if (auto* b = browserOf(page->tab)) {
                winrt::com_ptr<IShellView> v;
                if (SUCCEEDED(b->QueryActiveShellView(v.put())) && v) v->SelectItem(nullptr, SVSI_DESELECTOTHERS);
            }
            const bool picker = isPicker(page->tab);
            FexHost host{def, navigate, launch, picker ? choose : nullptr, [](void* c, const wchar_t* p) { locate((HWND)c, p); }, menu, toOriginal, queryChanged, opened, goHome, status, act};
            if (HWND spare = std::exchange(t.spare, nullptr); spare && IsWindow(spare)) {
                FexSetHost(spare, &host);
                SetParent(spare, def);
                page->view = spare;
            } else {
                page->view = FexCreate(def, &host);
            }
        }
        if (isPicker(page->tab)) FexSetPicker(page->view, kindsIn(page->tab).c_str(), darkIn(page->tab));
        FexSetDrivesOnly(page->view, t.folder == ThisPC);
        bool place = !pc && t.folder.size() > 2 && t.folder[1] == L':';
        if (bin) {
            FexShowBin(page->view, t.query.c_str());
        } else if (t.own.empty()) {
            FexSetQuery(page->view, t.query.c_str(), place ? t.folder.c_str() : nullptr);
        } else {
            wchar_t query[256], name[64];
            BOOL own = FALSE;
            if (!FexGetState(page->view, query, 256, name, 64, &own) || !own || t.own != query) {
                FexSetQuery(page->view, L"", nullptr);
                FexOpenPage(page->view, t.own.c_str());
            }
        }
        // Explorer's own list lies under the page, and must not draw over it
        // when the window changes size.
        auto clip = [](HWND h, LONG_PTR bit) {
            LONG_PTR style = GetWindowLongPtrW(h, GWL_STYLE);
            if (!(style & bit)) SetWindowLongPtrW(h, GWL_STYLE, style | bit);
        };
        clip(def, WS_CLIPCHILDREN);
        for (HWND c = GetWindow(def, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
            clip(c, WS_CLIPSIBLINGS);
            if (c != page->view && c != page->button) SetWindowSubclass(c, onList, SubclassId, 0);
        }
        layout(def);
        bool fresh = !IsWindowVisible(page->view);
        ShowWindow(page->view, SW_SHOWNA);
        if (fresh) UpdateWindow(page->view), note(L"page drawn on %p", def);
    } else if (page->view) {
        HWND v = std::exchange(page->view, nullptr);
        DestroyWindow(v);
    }
    bool back = pc && old && !results;
    if (back && !page->button) {
        page->button = CreateWindowExW(0, L"BUTTON", L"Filet view", WS_CHILD | WS_CLIPSIBLINGS | BS_OWNERDRAW, 0, 0, 0, 0, def, (HMENU)0xFE7, nullptr, nullptr);
        SetWindowSubclass(page->button, [](HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) -> LRESULT {
            if (m == WM_MOUSEMOVE && !GetPropW(h, L"Hot")) {
                SetPropW(h, L"Hot", (HANDLE)1);
                TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
                TrackMouseEvent(&t);
                InvalidateRect(h, nullptr, FALSE);
            }
            if (m == WM_MOUSELEAVE) RemovePropW(h, L"Hot"), InvalidateRect(h, nullptr, FALSE);
            if (m == WM_NCDESTROY) RemovePropW(h, L"Hot");
            if (m == WM_ERASEBKGND) return 1;
            return DefSubclassProc(h, m, w, l);
        }, 1, 0);
        NONCLIENTMETRICSW m{sizeof m};
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0, GetDpiForWindow(def));
        static HFONT font = CreateFontIndirectW(&m.lfMessageFont);
        SendMessageW(page->button, WM_SETFONT, (WPARAM)font, TRUE);
        if (HWND list = FindWindowExW(def, nullptr, L"DirectUIHWND", nullptr)) SetWindowSubclass(list, onList, SubclassId, 0);
        layout(def);
        ShowWindow(page->button, SW_SHOWNA);
    } else if (!back && page->button) {
        DestroyWindow(std::exchange(page->button, nullptr));
        RECT r;
        GetClientRect(def, &r);
        if (HWND list = FindWindowExW(def, nullptr, L"DirectUIHWND", nullptr)) SetWindowPos(list, nullptr, 0, 0, r.right, r.bottom, SWP_NOACTIVATE | SWP_NOZORDER);
    }
}

// The view's folder is only known once Explorer has made it the active one.
bool ready(HWND def) {
    Page* page = pageOf(def);
    auto* b = page ? browserOf(page->tab) : nullptr;
    if (!b) return false;
    winrt::com_ptr<IShellView> v;
    HWND h = nullptr;
    HRESULT q = b->QueryActiveShellView(v.put());
    if (v) v->GetWindow(&h);
    if (h != def) return note(L"view %p isn't active yet: %08X, active %p, try %d", def, q, h, page->tries), false;
    auto fv = v.try_as<IFolderView>();
    winrt::com_ptr<IPersistFolder2> folder;
    PIDLIST_ABSOLUTE id = nullptr;
    HRESULT got = fv ? fv->GetFolder(IID_PPV_ARGS(folder.put())) : E_NOINTERFACE;
    if (SUCCEEDED(got)) got = folder->GetCurFolder(&id);
    if (FAILED(got) || !id) return note(L"view %p has no folder: %08X", def, got), false;
    PWSTR name = nullptr;
    HRESULT ok = SHGetNameFromIDList(id, SIGDN_DESKTOPABSOLUTEPARSING, &name);
    CoTaskMemFree(id);
    note(L"view %p folder: %08X %s", def, ok, ok == S_OK ? name : L"");
    if (FAILED(ok)) return false;
    std::wstring now = name;
    CoTaskMemFree(name);

    page->ready = true;
    Tab& t = tabState(page->tab);
    if (isSearch(folder.get(), now)) {
        // Typing makes Explorer go to a search page of its own. Ours covers it:
        // the question is in the box, and Back leaves the page as it should.
        if (t.folder.empty()) t.folder = ThisPC;
        t.searching = true;
        std::wstring typed;
        {
            std::lock_guard g(g_lock);
            if (auto it = g_box.find(page->tab); it != g_box.end()) typed = it->second;
        }
        if (typed.empty()) typed = questionIn(now);
        if (!typed.empty()) t.query = typed;
        if (t.query.empty() && settings::get(settings::Search)) t.query = L"*";
    } else if (isPlace(now)) {
        Place what{now.substr(placesRoot().size() + 1), ThisPC, false};
        {
            std::lock_guard g(g_lock);
            if (auto it = g_places.find(now); it != g_places.end()) what = it->second;
            // Made by another window, as when a tab was pulled out of it.
            else if (auto* c = categoryNamed(what.query)) what = {c->query, Home, true};
        }
        t.folder = what.scope;
        t.query = what.own ? L"" : what.query;
        t.own = what.own ? what.query : L"";
        t.place = now;
        t.typedHere = t.searching = false;
        t.leaving = t.next != nullptr;
        if (t.next) PostMessageW(def, msgGo(), 1, (LPARAM)std::exchange(t.next, nullptr));
    } else if (now != t.folder || t.searching || !t.place.empty()) {
        bool asked = !t.query.empty();
        t.folder = now;
        t.query.clear();
        t.own.clear();
        t.place.clear();
        if (asked) write(GetAncestor(def, GA_ROOT), L"");
        t.searching = t.leaving = false;
        if (auto file = std::exchange(t.select, L""); !file.empty()) {
            PITEMID_CHILD item = nullptr;
            if (SUCCEEDED(folder.as<IShellFolder>()->ParseDisplayName(nullptr, nullptr, file.data(), nullptr, (PIDLIST_RELATIVE*)&item, nullptr))) {
                v->SelectItem(item, SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_ENSUREVISIBLE | SVSI_FOCUSED);
                CoTaskMemFree(item);
            }
        }
        wchar_t root[] = {now.size() > 2 ? now[0] : L'C', L':', L'\\', 0};
        if (now.size() > 2 && now[1] == L':' && GetDriveTypeW(root) == DRIVE_REMOTE) view::rememberFolder(now);
    }
    return true;
}

// Asked before Explorer gets to draw, so that its own page is never seen first.
void settle() {
    static thread_local bool busy = false;
    if (busy || t_waiting.empty()) return;
    busy = true;
    for (HWND def : std::vector<HWND>(t_waiting)) {
        bool known = IsWindow(def) && ready(def);
        if (known) show(def);
        if (known || !IsWindow(def)) std::erase(t_waiting, def);
    }
    busy = false;
}

// Shift in Explorer's own folders as in Filet: a range begins at the last item
// touched, not at the first one of all, and is added to what is selected.
// Explorer does with the click what it always does, and what it left out is
// selected after that.
struct ShiftClick {
    HWND list = nullptr;
    int from = -1;            // The item touched before this one.
    std::vector<int> before;  // What was selected.
};
winrt::com_ptr<IFolderView2> folderView(HWND list) {
    if (!isClass(list, L"DirectUIHWND")) return nullptr;
    HWND def = GetParent(list);
    Page* page = isClass(def, L"SHELLDLL_DefView") ? pageOf(def) : nullptr;
    auto* b = page && !page->view ? browserOf(page->tab) : nullptr;
    winrt::com_ptr<IShellView> v;
    if (!b || FAILED(b->QueryActiveShellView(v.put())) || !v) return nullptr;
    return v.try_as<IFolderView2>();
}
std::vector<int> selectedIn(IFolderView2* v) {
    std::vector<int> out;
    // GetSelectedItem passes over some, so every item is asked until all are found.
    int count = 0, chosen = 0;
    if (FAILED(v->ItemCount(SVGIO_ALLVIEW, &count)) || FAILED(v->ItemCount(SVGIO_SELECTION, &chosen))) return out;
    for (int i = 0; i < count && (int)out.size() < chosen; i++) {
        PITEMID_CHILD id = nullptr;
        DWORD state = 0;
        if (FAILED(v->Item(i, &id))) continue;
        if (SUCCEEDED(v->GetSelectionState(id, &state)) && state & SVSI_SELECT) out.push_back(i);
        CoTaskMemFree(id);
    }
    return out;
}
// The desktop's icons are a plain list view. Between two icons it takes the ones
// in the rectangle, which is right for icons; only where that starts, and that
// the others are let go, is put right.
bool onDesktop(HWND list) {
    if (!isClass(list, L"SysListView32") || !isClass(GetParent(list), L"SHELLDLL_DefView")) return false;
    HWND root = GetAncestor(list, GA_ROOT);
    return isClass(root, L"Progman") || isClass(root, L"WorkerW");
}
bool shiftDesktop(const MSG& m, ShiftClick& c) {
    // The list waits for the button inside of this click, so until it is back `c`
    // stays empty, or onMessage would take the release away from it: a hang.
    ShiftClick now = c;
    c = {};
    auto next = [&](int i, UINT what) { return (int)SendMessageW(m.hwnd, LVM_GETNEXTITEM, i, what); };
    if (m.message == WM_LBUTTONDOWN) {
        LVHITTESTINFO hit{{GET_X_LPARAM(m.lParam), GET_Y_LPARAM(m.lParam)}};
        const int from = next(-1, LVNI_FOCUSED);
        if (SendMessageW(m.hwnd, LVM_HITTEST, 0, (LPARAM)&hit) < 0 || from < 0) return false;
        now = {m.hwnd, from};
        for (int i = -1; (i = next(i, LVNI_SELECTED)) >= 0;) now.before.push_back(i);
        SendMessageW(m.hwnd, LVM_SETSELECTIONMARK, 0, from);
    }
    POINT was{}, is{};
    GetCursorPos(&was);
    SendMessageW(m.hwnd, m.message, m.wParam, m.lParam);
    GetCursorPos(&is);
    if (abs(is.x - was.x) > GetSystemMetrics(SM_CXDRAG) || abs(is.y - was.y) > GetSystemMetrics(SM_CYDRAG)) return true;  // It was a drag.
    LVITEMW on{};
    on.state = on.stateMask = LVIS_SELECTED;
    for (int i : now.before) SendMessageW(m.hwnd, LVM_SETITEMSTATE, i, (LPARAM)&on);
    c = std::move(now);
    return true;
}
bool shiftClick(const MSG& m, ShiftClick& c) {
    if (onDesktop(m.hwnd)) return shiftDesktop(m, c);
    auto v = folderView(m.hwnd);
    if (!v) return false;
    if (m.message == WM_LBUTTONDOWN) {
        c = {m.hwnd};
        v->GetFocusedItem(&c.from);
        c.before = selectedIn(v.get());
    }
    const auto began = GetTickCount64();
    SendMessageW(m.hwnd, m.message, m.wParam, m.lParam);
    if (GetTickCount64() - began > 400) return c = {}, true;  // It was a drag.
    int to = -1, count = 0;
    if (FAILED(v->GetFocusedItem(&to)) || to < 0 || FAILED(v->ItemCount(SVGIO_ALLVIEW, &count))) return true;
    auto now = selectedIn(v.get());
    // Beside the items nothing is touched.
    if (!std::binary_search(now.begin(), now.end(), to)) return true;
    std::vector<int> want = c.before;
    const int from = c.from < 0 || c.from >= count ? to : c.from;
    for (int i = std::min(from, to); i <= std::max(from, to); i++) want.push_back(i);
    std::sort(want.begin(), want.end());
    want.erase(std::unique(want.begin(), want.end()), want.end());
    for (int i : want)
        if (i < count && !std::binary_search(now.begin(), now.end(), i)) v->SelectItem(i, SVSI_SELECT);
    v->SelectItem(to, SVSI_SELECT | SVSI_FOCUSED | SVSI_SELECTIONMARK);
    return true;
}

// Keys meant for the results while the search box, or the covered list, has
// the keyboard.
LRESULT CALLBACK onMessage(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION && w == PM_REMOVE && g_on) {
        auto* m = (MSG*)l;
        if (!t_waiting.empty()) {
            static thread_local ULONGLONG last = 0;
            if (m->message == WM_PAINT || GetTickCount64() != last) last = GetTickCount64(), settle();
        }
        static thread_local ShiftClick t_shift;
        if (m->message == WM_LBUTTONDOWN) {
            t_shift = {};
            if ((m->wParam & MK_SHIFT) && !(m->wParam & MK_CONTROL) && settings::get(settings::Shift) && shiftClick(*m, t_shift)) m->message = WM_NULL;
        } else if (m->message == WM_LBUTTONUP && t_shift.list) {
            if (t_shift.list == m->hwnd && shiftClick(*m, t_shift)) m->message = WM_NULL;
            t_shift = {};
        }
        // While a name is typed the keys are for that box, not for Explorer's shortcuts.
        if ((m->message == WM_KEYDOWN || m->message == WM_KEYUP) && isClass(m->hwnd, L"Edit") && isClass(GetParent(m->hwnd), L"FiletExplorerView")) {
            TranslateMessage(m);
            DispatchMessageW(m);
            m->message = WM_NULL;
        }
        if (m->message == WM_KEYDOWN) {
            UINT k = (UINT)m->wParam;
            // The covered list has a selection of its own, and Explorer would act
            // on that, or paste into the folder under the page.
            const bool ctrl = GetKeyState(VK_CONTROL) < 0;
            bool list = k == VK_UP || k == VK_DOWN || k == VK_RETURN,
                 danger = k == VK_DELETE || k == VK_F2 || k == VK_ESCAPE || (ctrl && (k == 'A' || k == 'C' || k == 'X' || k == 'V'));
            if (list || danger) {
                HWND top = GetAncestor(m->hwnd, GA_ROOT), def = nullptr, view = nullptr;
                {
                    std::lock_guard g(g_lock);
                    for (auto& [d, p] : g_pages)
                        if (p.view && IsWindowVisible(p.view) && GetAncestor(d, GA_ROOT) == top) def = d, view = p.view;
                }
                bool inside = def && (m->hwnd == def || IsChild(def, m->hwnd));
                if (def && list && (g_typing == top || inside) && m->hwnd != view && FexKey(view, k)) m->message = WM_NULL;
                else if (inside && danger) {
                    const bool used = FexKey(view, k);
                    if (used || k != VK_ESCAPE) m->message = WM_NULL;
                }
            }
        }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

void take(HWND def);
void startWatch();

LRESULT CALLBACK onView(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    Page* page = pageOf(h);
    if (page && page->menu3 && (m == WM_INITMENUPOPUP || m == WM_DRAWITEM || m == WM_MEASUREITEM || m == WM_MENUCHAR)) {
        LRESULT r = 0;
        if (SUCCEEDED(page->menu3->HandleMenuMsg2(m, w, l, &r))) return m == WM_MENUCHAR ? r : 0;
    } else if (page && page->menu2 && (m == WM_INITMENUPOPUP || m == WM_DRAWITEM || m == WM_MEASUREITEM)) {
        if (SUCCEEDED(page->menu2->HandleMenuMsg(m, w, l))) return 0;
    }
    if (m == WM_TIMER && w == AttachTimer) {
        settle();
        page = pageOf(h);
        if (!page || page->ready) KillTimer(h, AttachTimer), std::erase(t_waiting, h);
        else if (++page->tries == 60) SetTimer(h, AttachTimer, 100, nullptr);  // A slow folder.
        return 0;
    }
    if (m == msgAttach()) {
        if (!w) {
            settle();
            page = pageOf(h);
            if (page && !page->ready) SetTimer(h, AttachTimer, 15, nullptr);
        } else show(h);
        return 0;
    }
    if (m == msgQuery()) {
        std::unique_ptr<std::wstring> text((std::wstring*)l);
        if (page && page->ready && (settings::get(settings::Search) || isPicker(page->tab))) {
            Tab& t = tabState(page->tab);
            if (!t.place.empty() && text->empty()) {
                // Explorer empties the box on arriving, which isn't an answer.
                if (!std::exchange(t.typedHere, false)) return 0;
                std::lock_guard g(g_lock);
                if (auto it = g_places.find(t.place); it != g_places.end()) (it->second.own ? t.own : *text) = it->second.query;
            }
            if (!text->empty()) t.typedHere = true;
            if (t.query != *text) {
                t.query = *text;
                if (!text->empty()) t.own.clear();
                show(h);
            }
        }
        return 0;
    }
    if (m == msgSay() && w == 2) {
        std::unique_ptr<std::wstring> list((std::wstring*)l);
        if (page && page->view) FexGone(page->view, list->c_str());
        return 0;
    }
    if (m == msgSay() && w) {
        if (page && page->view) FexRefresh(page->view);
        return 0;
    }
    if (m == msgSay()) {
        std::unique_ptr<std::wstring> text((std::wstring*)l);
        if (page && page->view) FexSay(page->view, text->c_str());
        return 0;
    }
    if (m == msgStop()) {
        if (page && !tabState(page->tab).leaving) stopSearch(page->tab);
        return 0;
    }
    if (m == msgGo()) {
        if (page && !w) {
            Tab& t = tabState(page->tab);
            t.leaving = true;
            stopSearch(page->tab);
            wchar_t query[1024], name[128];
            BOOL own = FALSE;
            // A picker saves into the folder it is at, so it must never stand in
            // one of ours.
            if (page->view && !isPicker(page->tab) && FexGetState(page->view, query, 1024, name, 128, &own)) {
                Place what{query, own ? Home : t.folder, own != FALSE};
                bool there = false;
                {
                    std::lock_guard g(g_lock);
                    auto it = g_places.find(t.place);
                    there = it != g_places.end() && it->second == what;
                }
                std::wstring path = there ? L"" : placeFor(what, name);
                PIDLIST_ABSOLUTE stop = path.empty() ? nullptr : ILCreateFromPathW(path.c_str());
                auto* b = browserOf(page->tab);
                if (stop && b) {
                    CoTaskMemFree(std::exchange(t.next, (PIDLIST_ABSOLUTE)l));
                    HRESULT ok = b->BrowseObject(stop, SBSP_SAMEBROWSER | SBSP_ABSOLUTE);
                    note(L"place %s: %08X", path.c_str(), ok);
                    CoTaskMemFree(stop);
                    if (SUCCEEDED(ok)) return 0;
                    t.next = nullptr;  // Straight there, then.
                } else CoTaskMemFree(stop);
            }
        }
        auto id = (PIDLIST_ABSOLUTE)l;
        if (!id) {
            if (page) tabState(page->tab).leaving = false;
            return 0;
        }
        if (page)
            if (auto* b = browserOf(page->tab)) {
                HRESULT ok = b->BrowseObject(id, SBSP_SAMEBROWSER | SBSP_ABSOLUTE);
                note(L"open folder: %08X, try %d", ok, (int)w);
                if (FAILED(ok) && w >= 15) tabState(page->tab).leaving = false;
                if (FAILED(ok) && w < 15) {
                    // Busy going somewhere else. End that, and ask again.
                    stopSearch(page->tab);
                    struct Again { HWND h; UINT m; WPARAM w; LPARAM l; };
                    auto* a = new Again{h, m, w + 1, l};
                    if (!SetTimer(h, (UINT_PTR)a, 100, [](HWND, UINT, UINT_PTR id, DWORD) {
                            auto* a = (Again*)id;
                            KillTimer(a->h, id);
                            if (!PostMessageW(a->h, a->m, a->w, a->l)) CoTaskMemFree((void*)a->l);
                            delete a;
                        })) delete a;
                    else return 0;
                }
            }
        CoTaskMemFree(id);
        return 0;
    }
    if (m == WM_DRAWITEM && page && page->button && ((DRAWITEMSTRUCT*)l)->hwndItem == page->button) {
        auto& d = *(DRAWITEMSTRUCT*)l;
        DWORD light = 0, n = sizeof light;
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &n);
        const bool held = d.itemState & ODS_SELECTED, hot = GetPropW(d.hwndItem, L"Hot") != nullptr;
        const int k = GetDpiForWindow(h);
        auto px = [&](int v) { return MulDiv(v, k, 96); };
        const RECT all = d.rcItem;
        HBRUSH ground = CreateSolidBrush(light ? RGB(238, 244, 249) : RGB(32, 38, 43)), line = CreateSolidBrush(light ? RGB(205, 215, 222) : RGB(58, 68, 76));
        HBRUSH blue = CreateSolidBrush(light ? (held ? RGB(0, 74, 143) : hot ? RGB(25, 117, 197) : RGB(0, 95, 184)) : (held ? RGB(61, 155, 204) : hot ? RGB(117, 210, 255) : RGB(76, 194, 255)));
        FillRect(d.hDC, &all, ground);
        RECT under{0, all.bottom - 1, all.right, all.bottom};
        FillRect(d.hDC, &under, line);
        auto f = SelectObject(d.hDC, (HFONT)SendMessageW(d.hwndItem, WM_GETFONT, 0, 0)), b = SelectObject(d.hDC, blue), e = SelectObject(d.hDC, GetStockObject(NULL_PEN));
        SetBkMode(d.hDC, TRANSPARENT);
        const wchar_t does[] = L"Switch to Filet view", *says = L"This is the original Windows view.";
        SIZE wide;
        GetTextExtentPoint32W(d.hDC, does, (int)wcslen(does), &wide);
        RECT button{px(12), px(6), px(12) + wide.cx + px(28), all.bottom - px(7)}, text{button.right + px(14), 0, all.right, all.bottom - 1};
        RoundRect(d.hDC, button.left, button.top, button.right + 1, button.bottom + 1, px(8), px(8));
        SetTextColor(d.hDC, light ? RGB(255, 255, 255) : RGB(0, 20, 30));
        DrawTextW(d.hDC, does, -1, &button, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SetTextColor(d.hDC, light ? RGB(70, 70, 70) : RGB(197, 197, 197));
        DrawTextW(d.hDC, says, -1, &text, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(d.hDC, f), SelectObject(d.hDC, b), SelectObject(d.hDC, e);
        DeleteObject(ground), DeleteObject(line), DeleteObject(blue);
        return TRUE;
    }
    if (m == WM_COMMAND && page && page->button && (HWND)l == page->button) {
        if (tabState(page->tab).folder == Bin) setOriginalBin(h, 0);
        else setOriginal(h, 0);
        return 0;
    }
    if (m == msgDetach() || m == WM_NCDESTROY) {
        if (page) {
            if (page->view && m == msgDetach()) DestroyWindow(page->view);
            if (page->button && m == msgDetach()) DestroyWindow(page->button);
            std::lock_guard g(g_lock);
            g_pages.erase(h);
        }
        for (HWND c = GetWindow(h, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) RemoveWindowSubclass(c, onList, SubclassId);
        RemoveWindowSubclass(h, onView, SubclassId);
        return m == msgDetach() ? 0 : DefSubclassProc(h, m, w, l);
    }
    if (m == WM_DESTROY && page && page->view) {
        // Explorer makes a new view for every folder. The page moves on to the
        // next one instead of being built again.
        Tab& t = tabState(page->tab);
        HWND v = std::exchange(page->view, nullptr);
        if (IsWindow(page->tab) && !t.spare) {
            ShowWindow(v, SW_HIDE);
            FexSetHost(v, nullptr);
            SetParent(v, page->tab);
            t.spare = v;
        }
    }
    if (m == WM_SHOWWINDOW || m == WM_WINDOWPOSCHANGED || m == WM_ERASEBKGND) settle();
    LRESULT r = DefSubclassProc(h, m, w, l);
    if (m == WM_SIZE) layout(h);
    return r;
}

// On the view's own thread.
void take(HWND def) {
    HWND tab = tabOf(def);
    for (HWND p = GetParent(def); p; p = GetParent(p))
        if (isClass(p, MenuClass)) return;
    if (!tab || !g_on || !(isClass(GetAncestor(def, GA_ROOT), L"CabinetWClass") || isPicker(tab))) return;
    {
        std::lock_guard g(g_lock);
        if (g_pages.count(def)) return;
        g_pages[def].tab = tab;
        DWORD id = GetCurrentThreadId();
        if (!g_hooks.count(id)) g_hooks[id] = SetWindowsHookExW(WH_GETMESSAGE, onMessage, nullptr, id);
        std::erase_if(g_box, [](auto& b) { return !IsWindow(b.first); });
        for (auto it = g_tabs.begin(); it != g_tabs.end();) it = IsWindow(it->first) ? std::next(it) : g_tabs.erase(it);
    }
    note(L"view %p made in tab %p", def, tab);
    if (!inExplorer()) startWatch();
    SetWindowSubclass(def, onView, SubclassId, 0);
    t_waiting.push_back(def);
    // A view made on its own right after typing is that search page's. One made
    // after a click, or for a folder we open, is where the person wants to go.
    HWND shown = nullptr;
    {
        std::lock_guard g(g_lock);
        auto& t = g_tabs[tab];
        for (auto& [d, p] : g_pages)
            if (p.tab == tab && p.view && d != def && !t.query.empty() && !t.leaving) shown = d;
    }
    ULONGLONG typed = g_typed, now = GetTickCount64();
    if (shown && typed && now - typed < 4000 && g_clicked < typed) PostMessageW(shown, msgStop(), 0, 0);
    PostMessageW(def, msgAttach(), 0, 0);
}

// Runs take() on another thread, by way of a message that thread handles.
LRESULT CALLBACK onCall(int code, WPARAM w, LPARAM l) {
    static UINT now = RegisterWindowMessageW(L"FiletExplorer.Take");
    auto* c = (CWPSTRUCT*)l;
    if (code == HC_ACTION && c->message == now) take(c->hwnd);
    return CallNextHookEx(nullptr, code, w, l);
}

// Follows the search box of whichever window is in front. Asks nothing while
// no Explorer window of this process is.
void watch() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    {
        winrt::com_ptr<IUIAutomation> ui;
        CoCreateInstance(CLSID_CUIAutomation8, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(ui.put()));
        if (auto two = ui.try_as<IUIAutomation2>()) two->put_ConnectionTimeout(500), two->put_TransactionTimeout(500);
        winrt::com_ptr<IUIAutomationElement> box;
        HWND of = nullptr, lastTab = nullptr;
        std::wstring last;
        while (ui && g_on) {
            HWND top = GetForegroundWindow();
            DWORD pid = 0;
            GetWindowThreadProcessId(top, &pid);
            if (pid != GetCurrentProcessId() || !(isClass(top, L"CabinetWClass") || isPicker(top))) {
                // In an app there is nothing to follow once its picker is closed.
                if (!inExplorer()) {
                    std::lock_guard g(g_lock);
                    std::erase_if(g_pages, [](auto& p) { return !IsWindow(p.first); });
                    if (g_pages.empty()) break;
                }
                g_typing = nullptr;
                // Holding on to a closed window's box keeps the window's process.
                if (box && !IsWindow(of)) box = nullptr, of = nullptr;
                WaitForSingleObject(g_wake, 300);
                continue;
            }
            if (top != of || !box) {
                box = nullptr;
                of = top;
                lastTab = nullptr;
                // Looked for only in the bars, never in the file list.
                winrt::com_ptr<IUIAutomationCondition> named, edit;
                VARIANT v;
                v.vt = VT_BSTR;
                v.bstrVal = SysAllocString(L"FileExplorerSearchBox");
                ui->CreatePropertyCondition(UIA_AutomationIdPropertyId, v, named.put());
                VariantClear(&v);
                v.vt = VT_I4;
                v.lVal = UIA_EditControlTypeId;
                ui->CreatePropertyCondition(UIA_ControlTypePropertyId, v, edit.put());
                for (HWND c = GetWindow(top, GW_CHILD); c && !box; c = GetWindow(c, GW_HWNDNEXT)) {
                    if (isClass(c, L"ShellTabWindowClass")) continue;
                    winrt::com_ptr<IUIAutomationElement> bar, outer;
                    if (FAILED(ui->ElementFromHandle(c, bar.put())) || !bar) continue;
                    if (SUCCEEDED(bar->FindFirst(TreeScope_Descendants, named.get(), outer.put())) && outer)
                        outer->FindFirst(TreeScope_Descendants, edit.get(), box.put());
                }
                if (!box && isPicker(top)) {
                    struct Look { HWND found; } look{};
                    EnumChildWindows(top, [](HWND h, LPARAM l) -> BOOL {
                        if (!isClass(h, L"SearchEditBoxWrapperClass")) return TRUE;
                        ((Look*)l)->found = h;
                        return FALSE;
                    }, (LPARAM)&look);
                    winrt::com_ptr<IUIAutomationElement> outer;
                    if (look.found && SUCCEEDED(ui->ElementFromHandle(look.found, outer.put())) && outer)
                        outer->FindFirst(TreeScope_Subtree, edit.get(), box.put());
                    note(L"picker %p search box %p: %s", top, look.found, box ? L"found" : L"none");
                }
                if (!box) {
                    WaitForSingleObject(g_wake, 500);
                    continue;
                }
            }
            std::vector<std::wstring> put;
            {
                std::lock_guard g(g_lock);
                for (auto it = g_write.begin(); it != g_write.end();) {
                    if (it->first == top) put.push_back(it->second), it = g_write.erase(it);
                    else it = IsWindow(it->first) ? std::next(it) : g_write.erase(it);
                }
            }
            if (!put.empty()) {
                winrt::com_ptr<IUIAutomationValuePattern> value;
                if (SUCCEEDED(box->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(value.put()))) && value) {
                    BSTR b = SysAllocString(put.back().c_str());
                    if (SUCCEEDED(value->SetValue(b))) last = put.back();
                    SysFreeString(b);
                }
            }
            VARIANT v;
            VariantInit(&v);
            if (FAILED(box->GetCurrentPropertyValue(UIA_ValueValuePropertyId, &v)) || v.vt != VT_BSTR) {
                VariantClear(&v);
                box = nullptr;  // The bar was made anew.
                continue;
            }
            std::wstring text = v.bstrVal ? v.bstrVal : L"";
            VariantClear(&v);
            if (GetAsyncKeyState(VK_LBUTTON) || GetAsyncKeyState(VK_XBUTTON1) || GetAsyncKeyState(VK_XBUTTON2)) g_clicked = GetTickCount64();
            BOOL focus = FALSE;
            box->get_CurrentHasKeyboardFocus(&focus);
            g_typing = focus ? top : nullptr;
            HWND tab = FindWindowExW(top, nullptr, L"ShellTabWindowClass", nullptr);
            if (isPicker(top)) {
                tab = top;
                static std::wstring kinds;
                static HWND of_ = nullptr;
                if (auto now = kindsIn(top); now != kinds || of_ != top) {
                    kinds = now, of_ = top;
                    std::lock_guard g(g_lock);
                    for (auto& [d, p] : g_pages)
                        if (p.tab == tab && p.ready) PostMessageW(d, msgAttach(), 1, 0);
                }
            }
            while (tab && !IsWindowVisible(tab)) tab = FindWindowExW(top, tab, L"ShellTabWindowClass", nullptr);
            {
                std::lock_guard g(g_lock);
                g_box[tab] = text;
            }
            if (tab != lastTab) lastTab = tab, last = text;  // A tab keeps its own question.
            else if (text != last) {
                g_typed = GetTickCount64();
                HWND def = nullptr;
                {
                    std::lock_guard g(g_lock);
                    for (auto& [d, p] : g_pages)
                        if (p.tab == tab && p.ready) def = d;
                }
                // While a view is being made anew nobody can take it; ask again.
                note(L"box: %s -> view %p", text.c_str(), def);
                if (def) last = text, post(def, msgQuery(), text);
            }
            WaitForSingleObject(g_wake, focus ? 60 : 200);
        }
        g_typing = nullptr;
    }
    winrt::uninit_apartment();
}

// In an app, only while it has a picker open.
void startWatch() {
    static std::atomic<bool> running{false};
    if (running.exchange(true)) return;
    std::thread([] {
        watch();
        running = false;
    }).detach();
}

// The desktop gets no page, only its Shift.
void hookDesktop(HWND def) {
    HWND list = FindWindowExW(def, nullptr, L"SysListView32", nullptr), root = GetAncestor(def, GA_ROOT);
    if (!(list && onDesktop(list)) && !isClass(root, L"Progman") && !isClass(root, L"WorkerW")) return;
    DWORD pid = 0;
    const DWORD id = GetWindowThreadProcessId(def, &pid);
    if (pid != GetCurrentProcessId()) return;
    std::lock_guard g(g_lock);
    if (g_on && !g_hooks.count(id)) g_hooks[id] = SetWindowsHookExW(WH_GETMESSAGE, onMessage, nullptr, id);
    note(L"desktop %p, Shift hook %p", def, g_hooks[id]);
}

bool offer(HWND h) {
    DWORD_PTR r = 0;
    HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC, onCall, nullptr, GetWindowThreadProcessId(h, nullptr));
    if (!hook) return false;
    const bool heard = SendMessageTimeoutW(h, RegisterWindowMessageW(L"FiletExplorer.Take"), 0, 0, SMTO_ABORTIFHUNG, 1000, &r) != 0;
    UnhookWindowsHookEx(hook);
    return heard;
}

BOOL CALLBACK eachChild(HWND h, LPARAM) {
    // A window that is busy just then is asked again, or it stays without the page.
    if (isClass(h, L"SHELLDLL_DefView") && !offer(h))
        std::thread([h] {
            for (int i = 0; i < 10 && g_on && IsWindow(h); i++) {
                Sleep(1000);
                if (g_on && offer(h)) return;
            }
        }).detach();
    return TRUE;
}

}  // namespace

FEX_API void FexViewCreated(HWND def) {
    if (g_on) take(def), hookDesktop(def);
}

FEX_API void FexAttach() {
    if (g_on.exchange(true)) return;
    // Threads waiting on a dead phone may outlive the mod, so this stays loaded.
    HMODULE self;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&FexAttach, &self);
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    settings::watch([] {
        if (inExplorer()) {
            // This one is Explorer's own.
            DWORD to = settings::get(settings::OpenHome) ? 2 : 1, is = 0, n = sizeof is;
            const wchar_t* key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
            RegGetValueW(HKEY_CURRENT_USER, key, L"LaunchTo", RRF_RT_REG_DWORD, nullptr, &is, &n);
            if (is != to) RegSetKeyValueW(HKEY_CURRENT_USER, key, L"LaunchTo", REG_DWORD, &to, sizeof to);
        }
        std::lock_guard g(g_lock);
        for (auto& [d, p] : g_pages) {
            PostMessageW(d, msgAttach(), 1, 0);
            if (p.view) InvalidateRect(p.view, nullptr, FALSE);
        }
    }, [] { return g_on.load(); });
    if (inExplorer()) {
        g_watch = std::thread(watch);
        std::thread(tidyPlaces).detach();
        crawl::start([] { return g_on.load(); });
    }
    EnumWindows([](HWND h, LPARAM) -> BOOL {
        DWORD pid;
        GetWindowThreadProcessId(h, &pid);
        if (pid == GetCurrentProcessId() && (isClass(h, L"CabinetWClass") || isPicker(h))) EnumChildWindows(h, eachChild, 0);
        else if (HWND def = pid == GetCurrentProcessId() ? FindWindowExW(h, nullptr, L"SHELLDLL_DefView", nullptr) : nullptr) hookDesktop(def);
        return TRUE;
    }, 0);
}

FEX_API void FexDetach() {
    if (!g_on.exchange(false)) return;
    SetEvent(g_wake);
    if (g_watch.joinable()) g_watch.join();
    std::vector<HWND> views;
    std::map<DWORD, HHOOK> hooks;
    {
        std::lock_guard g(g_lock);
        for (auto& [d, p] : g_pages) views.push_back(d);
        for (auto& [w, t] : g_tabs)
            if (t.spare) PostMessageW(t.spare, WM_CLOSE, 0, 0);
        hooks.swap(g_hooks);
    }
    for (HWND h : views) {
        DWORD_PTR r;
        SendMessageTimeoutW(h, msgDetach(), 0, 0, SMTO_ABORTIFHUNG, 2000, &r);
    }
    for (auto& [id, h] : hooks) UnhookWindowsHookEx(h);
    std::lock_guard g(g_lock);
    g_tabs.clear();
    g_write.clear();
}
