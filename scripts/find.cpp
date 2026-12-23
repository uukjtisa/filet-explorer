// Runs the page's own search without a window and prints how the answer grows.
//   find <query> <seconds> [all | folder]
#include <windows.h>

#include <chrono>
#include <cstdio>

#include "explorer/view/data.h"

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) return 2;
    SetConsoleOutputCP(CP_UTF8);
    auto start = std::chrono::steady_clock::now();
    view::Data data([] {}, [] { return false; });
    view::Ask ask;
    ask.query = argv[1];
    if (argc > 3) (!wcscmp(argv[3], L"all") ? (void)(ask.phones = true) : (void)(ask.under = argv[3]));
    if (ask.phones) Sleep(2500);  // The drives have to be known first.
    data.search(ask);
    std::shared_ptr<const view::Found> last;
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(_wtoi(argv[2]))) {
        auto f = data.found();
        if (f && f != last) {
            bool news = !last || last->rows.size() != f->rows.size() || last->busy != f->busy || last->checked != f->checked;
            last = f;
            if (news) {
                printf("%5lld ms: %zu rows, answered %d partial %d busy %d checked %d helped %d", (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count(),
                       f->rows.size(), f->answered, f->partial, f->busy, f->checked, f->helped);
                for (auto& g : f->groups) printf(" [%s: %s]", view::narrow(g.label).c_str(), view::narrow(g.note).c_str());
                puts("");
            }
        }
        Sleep(20);
    }
    if (last) for (size_t i = 0; i < last->rows.size() && i < 6; i++) printf("   %s\n", view::narrow(last->rows[i].path).c_str());
}
