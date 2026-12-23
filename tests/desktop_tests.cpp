// Shift on the desktop, tried on a stand-in for it: the same classes and the
// same list, in a program of its own, so that no real icon can be dragged.
#include <windows.h>
#include <commctrl.h>

#include <cstdio>
#include <string>

#include "explorer/view/view.h"

static HWND g_list;
static int g_checks, g_failed;

static void pump(int ms) {
    for (ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end; Sleep(5))
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) TranslateMessage(&m), DispatchMessageW(&m);
}
static void hit(int item, WPARAM keys, const char* want, const char* what) {
    BYTE state[256]{};
    if (keys & MK_SHIFT) state[VK_SHIFT] = 0x80;
    if (keys & MK_CONTROL) state[VK_CONTROL] = 0x80;
    SetKeyboardState(state);
    LPARAM at = MAKELPARAM(600, 380);  // Beside the icons.
    if (item >= 0) {
        RECT r{LVIR_ICON};
        SendMessageW(g_list, LVM_GETITEMRECT, item, (LPARAM)&r);
        at = MAKELPARAM((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    }
    PostMessageW(g_list, WM_LBUTTONDOWN, keys | MK_LBUTTON, at);
    PostMessageW(g_list, WM_LBUTTONUP, keys, at);
    pump(150);
    std::string got;
    for (int i = -1; (i = (int)SendMessageW(g_list, LVM_GETNEXTITEM, i, LVNI_SELECTED)) >= 0;) got += (got.empty() ? "" : " ") + std::to_string(i);
    const bool ok = got == want;
    g_checks++, g_failed += !ok;
    printf("%s %s: got [%s] want [%s]\n", ok ? "ok  " : "FAIL", what, got.c_str(), want);
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    INITCOMMONCONTROLSEX ic{sizeof ic, ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&ic);
    for (auto* name : {L"Progman", L"SHELLDLL_DefView"}) {
        WNDCLASSW c{};
        c.lpfnWndProc = DefWindowProcW, c.hInstance = GetModuleHandleW(nullptr), c.lpszClassName = name;
        RegisterClassW(&c);
    }
    HWND top = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"Progman", L"", WS_POPUP, -3000, -3000, 700, 450, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND def = CreateWindowExW(0, L"SHELLDLL_DefView", L"", WS_CHILD | WS_VISIBLE, 0, 0, 700, 450, top, nullptr, GetModuleHandleW(nullptr), nullptr);
    g_list = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_ICON | LVS_SHOWSELALWAYS, 0, 0, 700, 450, def, nullptr, GetModuleHandleW(nullptr), nullptr);
    HIMAGELIST images = ImageList_Create(32, 32, ILC_COLOR32, 1, 1);
    ImageList_AddIcon(images, LoadIconW(nullptr, IDI_APPLICATION));
    SendMessageW(g_list, LVM_SETIMAGELIST, LVSIL_NORMAL, (LPARAM)images);
    // Three across, four down: 0 1 2 / 3 4 5 / 6 7 8 / 9 10 11.
    for (int i = 0; i < 12; i++) {
        wchar_t name[4];
        swprintf(name, 4, L"%d", i);
        LVITEMW it{LVIF_TEXT | LVIF_IMAGE, i};
        it.pszText = name;
        SendMessageW(g_list, LVM_INSERTITEMW, 0, (LPARAM)&it);
        POINT p{20 + i % 3 * 100, 10 + i / 3 * 90};
        SendMessageW(g_list, LVM_SETITEMPOSITION32, i, (LPARAM)&p);
    }
    ShowWindow(top, SW_SHOWNOACTIVATE);
    pump(100);

    // As Windows has it, so the test is known to press Shift for real.
    hit(0, 0, "0", "Windows: click 0");
    hit(3, MK_SHIFT, "0 3", "Windows: shift 3");
    hit(9, MK_SHIFT, "0 3 6 9", "Windows: shift 9");
    hit(3, MK_SHIFT, "0 3", "Windows: shift 3 lets the others go");

    FexAttach();
    hit(3, 0, "3", "click 3");
    hit(6, MK_SHIFT, "3 6", "shift 6");
    hit(9, MK_SHIFT, "3 6 9", "shift 9");
    hit(6, MK_SHIFT, "3 6 9", "shift 6 keeps 9");
    hit(8, MK_SHIFT, "3 6 7 8 9", "shift 8 starts at 6, keeps the others");
    hit(1, MK_CONTROL, "1 3 6 7 8 9", "ctrl 1");
    hit(2, MK_SHIFT, "1 2 3 6 7 8 9", "shift 2 starts at 1");
    hit(4, 0, "4", "click 4");
    hit(0, MK_SHIFT, "0 1 3 4", "shift 0, a rectangle");
    hit(5, 0, "5", "click 5 lets the rest go");
    hit(-1, 0, "", "click beside the icons");
    FexDetach();
    DestroyWindow(top);
    printf("%d checks, %d failed\n", g_checks, g_failed);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), g_failed != 0);
}
