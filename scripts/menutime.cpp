// Times each step of making Windows' right-click menu. menutime <path>...
#include <windows.h>
#include <shlobj.h>
#include <winrt/base.h>
#include <chrono>
#include <cstdio>
int wmain(int argc, wchar_t** argv) {
    OleInitialize(nullptr);
    for (int round = 0; round < 2; round++)
        for (int i = 1; i < argc; i++) {
            auto t = std::chrono::steady_clock::now();
            auto lap = [&] { auto n = std::chrono::steady_clock::now(); double d = std::chrono::duration<double, std::milli>(n - t).count(); t = n; return d; };
            PIDLIST_ABSOLUTE id = nullptr;
            HRESULT a = SHParseDisplayName(argv[i], nullptr, &id, 0, nullptr);
            double parse = lap();
            if (FAILED(a)) { printf("%ls can't be named %08lx\n", argv[i], a); continue; }
            winrt::com_ptr<IShellFolder> f;
            PCUITEMID_CHILD c;
            winrt::com_ptr<IContextMenu> m;
            SHBindToParent(id, IID_PPV_ARGS(f.put()), &c);
            f->GetUIObjectOf(nullptr, 1, &c, IID_IContextMenu, nullptr, m.put_void());
            double object = lap();
            HMENU h = CreatePopupMenu();
            if (m) m->QueryContextMenu(h, 0, 1, 0x7FFF, CMF_NORMAL | CMF_EXPLORE);
            double query = lap();
            printf("%s %-60ls name %6.1f  object %6.1f  fill %7.1f ms, %d entries\n", round ? "again" : "first", argv[i], parse, object, query, GetMenuItemCount(h));
            fflush(stdout);
            DestroyMenu(h);
        }
}
