// Opens a real file picker to try the page in, and prints how it is built.
//   pick look [open|save|folder|old]
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <servprov.h>
#include <winrt/base.h>
#include <cstdio>
#include <string>
#include <thread>

static BOOL CALLBACK each(HWND h, LPARAM depthRoot) {
    wchar_t c[64], t[64];
    GetClassNameW(h, c, 64);
    GetWindowTextW(h, t, 64);
    int depth = 0;
    for (HWND p = GetParent(h); p && p != (HWND)depthRoot; p = GetParent(p)) depth++;
    RECT r;
    GetWindowRect(h, &r);
    wprintf(L"%*s%s id=%d '%s' %dx%d%s\n", depth * 2 + 2, L"", c, GetDlgCtrlID(h), t, r.right - r.left, r.bottom - r.top, IsWindowVisible(h) ? L"" : L" hidden");
    return TRUE;
}
static LRESULT CALLBACK onCall(int code, WPARAM w, LPARAM l) {
    auto* c = (CWPSTRUCT*)l;
    if (code == HC_ACTION && c->message == WM_APP + 77) {
        HWND dialog = c->hwnd;
        EnumChildWindows(dialog, each, (LPARAM)dialog);
        auto ask = [&](HWND h, const wchar_t* what) {
            auto* b = (IShellBrowser*)SendMessageW(h, WM_USER + 7, 0, 0);
            wprintf(L"browser from %s: %p", what, b);
            if (b) {
                winrt::com_ptr<IShellView> v;
                HWND own = nullptr;
                HRESULT a = b->QueryActiveShellView(v.put());
                if (v) v->GetWindow(&own);
                winrt::com_ptr<IFileDialog> d;
                winrt::com_ptr<IServiceProvider> sp;
                HRESULT s = b->QueryInterface(IID_PPV_ARGS(sp.put()));
                HRESULT q = sp ? sp->QueryService(SID_SExplorerBrowserFrame, IID_PPV_ARGS(d.put())) : E_FAIL;
                winrt::com_ptr<ICommDlgBrowser> cdb;
                HRESULT k = b->QueryInterface(IID_PPV_ARGS(cdb.put()));
                wprintf(L" view %08lx window %p; services %08lx dialog %08lx, commdlg %08lx", a, own, s, q, k);
            }
            wprintf(L"\n");
        };
        ask(dialog, L"dialog");
        for (HWND h = nullptr; (h = FindWindowExW(dialog, h, L"DUIViewWndClassName", nullptr));) ask(h, L"DUIView");
        fflush(stdout);
    }
    return CallNextHookEx(nullptr, code, w, l);
}
static HWND g_dialog;
static void shot(HWND w, const wchar_t* file) {
    RECT r;
    GetWindowRect(w, &r);
    int cx = r.right - r.left, cy = r.bottom - r.top;
    HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    HBITMAP b = CreateCompatibleBitmap(screen, cx, cy);
    SelectObject(dc, b);
    PrintWindow(w, dc, 2);
    BITMAPINFO i{{sizeof(BITMAPINFOHEADER), cx, cy, 1, 24, BI_RGB}};
    DWORD size = ((cx * 3 + 3) & ~3) * cy;
    std::string px(size, 0);
    GetDIBits(dc, b, 0, cy, px.data(), &i, DIB_RGB_COLORS);
    BITMAPFILEHEADER h{0x4D42, 54 + size, 0, 0, 54};
    FILE* f = _wfopen(file, L"wb");
    fwrite(&h, 1, 14, f);
    fwrite(&i.bmiHeader, 1, 40, f);
    fwrite(px.data(), 1, size, f);
    fclose(f);
}
int wmain(int argc, wchar_t** argv) {
    OleInitialize(nullptr);
    // pick try <kind>: with the page, as the mod would load it.
    // pick click <kind> <x> <y> [double]: also clicks there on the page.
    const bool with = argc > 1 && wcscmp(argv[1], L"look");
    // With PICK_MOD set, the installed mod has to do it.
    if (with && !GetEnvironmentVariableW(L"PICK_MOD", nullptr, 0)) {
        HMODULE dll = LoadLibraryW(L"FiletExplorerView.dll");
        auto attach = (void (*)())GetProcAddress(dll, "FexAttach");
        std::thread([=] {
            Sleep(1200);
            attach();
        }).detach();
    }
    std::wstring kind = argc > 2 ? argv[2] : L"open";
    DWORD ui = GetCurrentThreadId();
    HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC, onCall, nullptr, ui);
    std::thread look([&] {
        Sleep(2500);
        if (with) {
            Sleep(3000);
            EnumThreadWindows(ui, [](HWND h, LPARAM) -> BOOL {
                wchar_t c[64];
                GetClassNameW(h, c, 64);
                if (IsWindowVisible(h) && !wcscmp(c, L"#32770")) g_dialog = h;
                return TRUE;
            }, 0);
            SetWindowPos(g_dialog, nullptr, 0, 0, 1150, 1000, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            Sleep(1200);
            HWND page = nullptr;
            EnumChildWindows(g_dialog, [](HWND h, LPARAM l) -> BOOL {
                wchar_t c[64];
                GetClassNameW(h, c, 64);
                if (wcscmp(c, L"FiletExplorerView")) return TRUE;
                *(HWND*)l = h;
                return FALSE;
            }, (LPARAM)&page);
            wprintf(L"page in the picker: %s\n", page && IsWindowVisible(page) ? L"shown" : L"none");
            if (argc > 4 && page) {
                LPARAM at = MAKELPARAM(_wtoi(argv[3]), _wtoi(argv[4]));
                for (UINT m : {WM_MOUSEMOVE, WM_LBUTTONDOWN, WM_LBUTTONUP}) PostMessageW(page, m, 0, at);
                if (argc > 5) for (UINT m : {WM_LBUTTONDBLCLK, WM_LBUTTONUP}) PostMessageW(page, m, 0, at);
                Sleep(1500);
            }
            if (IsWindow(g_dialog)) shot(g_dialog, (L"D:\\CPP_programs\\Filet-Explorer\\build\\p-" + kind + L".bmp").c_str());
            PostMessageW(g_dialog, WM_COMMAND, IDCANCEL, 0);
            return;
        }
        EnumThreadWindows(ui, [](HWND h, LPARAM) -> BOOL {
            wchar_t c[64];
            GetClassNameW(h, c, 64);
            if (IsWindowVisible(h) && !wcscmp(c, L"#32770")) {
                SendMessageW(h, WM_APP + 77, 0, 0);
                PostMessageW(h, WM_COMMAND, IDCANCEL, 0);
            }
            return TRUE;
        }, 0);
    });
    if (kind == L"old") {
        wchar_t file[MAX_PATH] = L"";
        OPENFILENAMEW o{sizeof o};
        o.lpstrFile = file;
        o.nMaxFile = MAX_PATH;
        o.lpstrInitialDir = L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
        o.lpstrFilter = L"Subtitles\0*.srt;*.vtt\0";
        o.Flags = OFN_EXPLORER;
        GetOpenFileNameW(&o);
    } else {
        winrt::com_ptr<IFileDialog> d;
        CoCreateInstance(kind == L"save" ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(d.put()));
        if (kind == L"folder") d->SetOptions(FOS_PICKFOLDERS);
        else {
            COMDLG_FILTERSPEC f[] = {{L"Custom files", GetEnvironmentVariableW(L"PICK_ANY", nullptr, 0) ? L"*.html;*.cpp" : L"*.srt;*.vtt"}};
            d->SetFileTypes(1, f);
        }
        winrt::com_ptr<IShellItem> pc;
        SHGetKnownFolderItem(FOLDERID_ComputerFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(pc.put()));
        d->SetFolder(pc.get());
        HRESULT shown = d->Show(nullptr);
        winrt::com_ptr<IShellItem> got;
        PWSTR name = nullptr;
        if (SUCCEEDED(shown) && SUCCEEDED(d->GetResult(got.put())) && SUCCEEDED(got->GetDisplayName(SIGDN_FILESYSPATH, &name))) wprintf(L"the app was given: %s\n", name);
        else wprintf(L"the app was given nothing (%08lx)\n", shown);
    }
    look.join();
    UnhookWindowsHookEx(hook);
}
