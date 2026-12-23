// Asks the running index, as the Explorer mod does.
//   ask status | ask set <setting> <value> | ask counts | ask search <query> [folder] | ask new
#include <chrono>
#include <cstdio>
#include <ctime>
#include <string>

#include "protocol/client.h"

static std::string utf8(const wchar_t* w) {
    char b[4096];
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, b, sizeof b, nullptr, nullptr);
    return n ? std::string(b, n - 1) : std::string{};
}

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    protocol::Client c(10000);
    std::wstring what = argc > 1 ? argv[1] : L"status";
    auto t = std::chrono::steady_clock::now();
    auto ms = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); };
    if (what == L"status") {
        std::vector<protocol::Drive> d;
        if (!c.status(d)) return puts("no answer"), 1;
        for (auto& v : d) printf("%c: state %d, %d%%, %u files\n", v.letter, (int)v.state, v.percent, v.files);
    } else if (what == L"set" && argc == 4) {
        puts(c.set(utf8(argv[2]).c_str(), _wtoi(argv[3])) ? "set" : "refused");
    } else if (what == L"remember" && argc > 2) {  // As if a folder held these files, each with "name|days old".
        protocol::Listing l;
        l.folder = utf8(argv[2]);
        for (int i = 3; i < argc; i++) {
            std::string n = utf8(argv[i]);
            const size_t cut = n.find('|');
            l.entries.push_back({n.substr(0, cut), 1000, (uint32_t)(time(nullptr) - (cut == std::string::npos ? 0 : atoi(n.c_str() + cut + 1) * 86400)), 0});
        }
        puts(c.remember(l) ? "kept" : "refused");
    } else if (what == L"counts") {
        uint32_t n[9];
        if (!c.counts(n)) return puts("no answer"), 1;
        printf("images %u, videos %u, audio %u, documents %u, archives %u, apps %u, code %u\n", n[1], n[2], n[3], n[4], n[5], n[6], n[7]);
    } else {
        protocol::Question q;
        q.limit = 15;
        q.phones = true;
        if (what == L"new") {
            q.query = "new:7d";
            q.order = protocol::Order::NewestCreated;
            q.skipNoise = true;
        } else {
            if (argc < 3) return 2;
            q.query = utf8(argv[2]);
            if (argc > 3) q.under = utf8(argv[3]);
        }
        protocol::Answer a;
        if (!c.search(q, a)) return puts("no answer"), 1;
        for (auto& h : a.hits) printf("  [%d] %s\n", h.rank, h.path.c_str());
        printf("%u matches%s\n", a.total, a.partial ? " (a drive isn't ready)" : "");
    }
    printf("%.1f ms\n", ms());
}
