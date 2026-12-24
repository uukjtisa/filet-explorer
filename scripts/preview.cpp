// The page in a window of its own, to work on it without touching Explorer.
//   preview [query] [folder] [--shot <png-less raw bmp> <ms>]
//   preview --do <name> "w2000 s t860,28 z-5 s"   off the screen: waits, takes
//   pictures (<name>-0.bmp and on), taps, turns the wheel over the right side, r refreshes,
//   b times a frame (<name>.txt)
#include <windows.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>

#include <cstdio>
#include <algorithm>
#include <string>
#include <vector>

#include "explorer/view/view.h"

static HWND g_view, g_edit;
static std::wstring g_folder;
static FILE* g_log;

static void shot(const wchar_t* file) {
    RECT r;
    GetClientRect(g_view, &r);
    HDC screen = GetDC(g_view), dc = CreateCompatibleDC(screen);
    HBITMAP b = CreateCompatibleBitmap(screen, r.right, r.bottom);
    SelectObject(dc, b);
    RedrawWindow(g_view, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    PrintWindow(g_view, dc, PW_CLIENTONLY | 2 /* PW_RENDERFULLCONTENT */);
    BITMAPINFO i{{sizeof(BITMAPINFOHEADER), r.right, r.bottom, 1, 24, BI_RGB}};
    DWORD row = (r.right * 3 + 3) & ~3, size = row * r.bottom;
    std::vector<char> px(size);
    GetDIBits(dc, b, 0, r.bottom, px.data(), &i, DIB_RGB_COLORS);
    BITMAPFILEHEADER h{0x4D42, 54 + size, 0, 0, 54};
    FILE* f = _wfopen(file, L"wb");
    fwrite(&h, 1, 14, f);
    fwrite(&i.bmiHeader, 1, 40, f);
    fwrite(px.data(), 1, size, f);
    fclose(f);
}

// Times what a drag of the window's edge costs: one new size, drawn at once.
static void bench(HWND w, const wchar_t* name) {
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    std::vector<double> t;
    for (int i = 0; i < 150; i++) {
        QueryPerformanceCounter(&a);
        SetWindowPos(w, nullptr, 0, 0, 700 + (i % 75) * 9, 560 + (i % 50) * 6, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        UpdateWindow(g_view);
        QueryPerformanceCounter(&b);
        t.push_back((b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart);
    }
    std::sort(t.begin(), t.end());
    FILE* o = _wfopen(name, L"wb");
    fprintf(o, "per frame: median %.1f ms, 95%% under %.1f, worst %.1f\n", t[75], t[142], t[149]);
    fclose(o);
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_SIZE && g_view) {
        MoveWindow(g_edit, 8, 6, 400, 24, TRUE);
        MoveWindow(g_view, 0, 36, LOWORD(l), HIWORD(l) - 36, TRUE);
    }
    if (m == WM_COMMAND && HIWORD(w) == EN_CHANGE && g_view) {
        wchar_t t[512];
        GetWindowTextW(g_edit, t, 512);
        FexSetQuery(g_view, t, g_folder.empty() ? nullptr : g_folder.c_str());
    }
    if (m == WM_DESTROY) PostQuitMessage(0);
    return DefWindowProcW(h, m, w, l);
}

static void steps(HWND w, const std::wstring& name, const std::wstring& all) {
    int shots = 0;
    auto idle = [](DWORD ms) {
        for (const auto end = GetTickCount64() + ms; GetTickCount64() < end;) {
            for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) TranslateMessage(&m), DispatchMessageW(&m);
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
        }
    };
    for (size_t at = 0; at < all.size();) {
        const size_t end = std::min(all.find(L' ', at), all.size());
        const std::wstring s = all.substr(at, end - at);
        at = end + 1;
        if (s.empty()) continue;
        RECT r;
        GetClientRect(g_view, &r);
        if (s[0] == L'w') idle(_wtoi(s.c_str() + 1));
        if (s[0] == L'b') {  // What 100 frames cost, in time and in work.
            auto used = [] {
                FILETIME made, ended, kernel, user;
                GetProcessTimes(GetCurrentProcess(), &made, &ended, &kernel, &user);
                return (((uint64_t)kernel.dwHighDateTime << 32) + kernel.dwLowDateTime + ((uint64_t)user.dwHighDateTime << 32) + user.dwLowDateTime) / 1e4;
            };
            const auto from = GetTickCount64();
            const double cpu = used();
            for (int i = 0; i < 100; i++) RedrawWindow(g_view, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
            FILE* o = _wfopen((name + L".txt").c_str(), L"wb");
            fprintf(o, "a frame: %.2f ms, %.2f ms of processor\n", (GetTickCount64() - from) / 100.0, (used() - cpu) / 100);
            fclose(o);
        }
        if (s[0] == L'r') FexRefresh(g_view), idle(1200);
        if (s[0] == L's') idle(150), shot((name + L"-" + std::to_wstring(shots++) + L".bmp").c_str());
        if (s[0] == L't') {
            int x = 0, y = 0;
            swscanf_s(s.c_str() + 1, L"%d,%d", &x, &y);
            const LPARAM p = MAKELPARAM(x < 0 ? r.right + x : x, y < 0 ? r.bottom + y : y);
            UpdateWindow(g_view);
            SendMessageW(g_view, WM_LBUTTONDOWN, MK_LBUTTON, p), SendMessageW(g_view, WM_LBUTTONUP, 0, p);
            idle(100);
        }
        if (s[0] == L'z') {
            POINT p{r.right - 60, 300};
            ClientToScreen(g_view, &p);
            for (int n = abs(_wtoi(s.c_str() + 1)); n--;) SendMessageW(g_view, WM_MOUSEWHEEL, MAKEWPARAM(0, s[1] == L'-' ? -120 : 120), MAKELPARAM(p.x, p.y));
            idle(100);
        }
    }
    DestroyWindow(w);
}

int WINAPI wWinMain(HINSTANCE self, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int n;
    wchar_t** a = CommandLineToArgvW(GetCommandLineW(), &n);
    std::wstring query, file, script;
    int wait = 0, width = 975;
    std::vector<std::wstring> plain;
    for (int i = 1; i < n; i++) {
        if (!wcscmp(a[i], L"--shot") && i + 2 < n) file = a[i + 1], wait = _wtoi(a[i + 2]), i += 2;
        else if (!wcscmp(a[i], L"--do") && i + 2 < n) file = a[i + 1], script = a[i + 2], i += 2;
        else if (!wcscmp(a[i], L"--width") && i + 1 < n) width = _wtoi(a[++i]);
        else plain.push_back(a[i]);
    }
    if (plain.size() > 0) query = plain[0];
    if (plain.size() > 1) g_folder = plain[1];
    WNDCLASSW c{};
    c.lpfnWndProc = proc;
    c.hInstance = self;
    c.lpszClassName = L"FexPreview";
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&c);
    // For a picture the window stays off the screen.
    HWND w = CreateWindowExW(file.empty() ? 0 : WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"FexPreview", L"Filet-Explorer preview",
                             file.empty() ? WS_OVERLAPPEDWINDOW : WS_POPUP, file.empty() ? CW_USEDEFAULT : -5000, 0, width, 631, nullptr, nullptr, self, nullptr);
    g_edit = CreateWindowExW(0, L"EDIT", query.c_str(), WS_CHILD | WS_VISIBLE | WS_BORDER, 8, 6, 400, 24, w, nullptr, self, nullptr);
    FexHost host{nullptr,
                 [](void*, const wchar_t* p) { MessageBoxW(nullptr, p, L"Go to", 0); },
                 [](void*, const wchar_t* p) { MessageBoxW(nullptr, p, L"Open", 0); },
                 nullptr,
                 [](void*, const wchar_t* p) { MessageBoxW(nullptr, p, L"Reveal", 0); },
                 [](void*, const wchar_t* p, FexItem, POINT) { MessageBoxW(nullptr, p, L"Menu", 0); },
                 [](void*) { MessageBoxW(nullptr, L"Original view", L"", 0); },
                 [](void*, const wchar_t* q) { SetWindowTextW(g_edit, q); SendMessageW(g_edit, EM_SETSEL, 9999, 9999); },
                 [](void*) {}, [](void*) {},
                 [](void*, const wchar_t* t) { SetWindowTextW(GetParent(g_edit), t); }};
    g_view = FexCreate(w, &host);
    if (query.rfind(L"page:", 0) == 0) FexOpenPage(g_view, query.c_str() + 5), query.clear();
    else FexSetQuery(g_view, query.c_str(), g_folder.empty() ? nullptr : g_folder.c_str());
    RECT r;
    GetClientRect(w, &r);
    MoveWindow(g_view, 0, 36, r.right, r.bottom - 36, TRUE);
    ShowWindow(g_view, SW_SHOW);
    ShowWindow(w, file.empty() ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (!script.empty()) return steps(w, file, script), 0;
    if (wait) SetTimer(w, 1, wait, nullptr);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        if (m.message == WM_TIMER && m.hwnd == w) {
            if (file.size() > 4 && file.substr(file.size() - 4) == L".txt") bench(w, file.c_str());
            else shot(file.c_str());
            DestroyWindow(w);
            continue;
        }
        if (m.message == WM_KEYDOWN && m.hwnd == g_edit && FexKey(g_view, (UINT)m.wParam)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
