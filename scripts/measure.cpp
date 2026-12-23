// Measures the indexer on real drives and checks it against Windows' own
// answers. Reads only, apart from a few test files it makes and removes in the
// folder given. Usage: measure <log> <scratch folder> <letters>
#include <windows.h>
#include <psapi.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <map>
#include <random>
#include <unordered_map>
#include <unordered_set>

#include "core/search.h"
#include "service/volume.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
static double ms(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
static FILE* g_log;
#define SAY(...) (fprintf(g_log, __VA_ARGS__), fputc('\n', g_log), fflush(g_log))

static std::wstring wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
static std::wstring full(wchar_t d, const std::string& p) { return std::wstring(L"\\\\?\\") + d + L":" + wide(p); }

static void accuracy(wchar_t d, const core::Store& s) {
    std::mt19937 rng(7);
    int seen = 0, missing = 0, size = 0, denied = 0, shown = 0;
    auto t = Clock::now();
    while (seen < 20000 && ms(t) < 6000) {
        uint32_t i = rng() % s.slots();
        if (i < 24 || !s.has(i)) continue;
        auto p = s.path(i);
        if (p.empty() || p.find("\\$Extend") == 0) continue;
        seen++;
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (!GetFileAttributesExW(full(d, p).c_str(), GetFileExInfoStandard, &a)) {
            DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
                missing++;
                if (shown++ < 5) SAY("    not there: %s", p.c_str());
            } else denied++;
        } else if (!(a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                   ((uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow) != s.size(i)) {
            size++;
            if (shown++ < 5) SAY("    size differs: %s", p.c_str());
        }
    }
    SAY("  index -> disk: %d random files, %d gone, %d wrong size, %d refused", seen, missing, size, denied);
}

static void coverage(wchar_t d, const core::Store& s) {
    std::mt19937 rng(11);
    int folders = 0, files = 0, absent = 0, shown = 0;
    auto t = Clock::now();
    std::unordered_map<uint32_t, std::vector<uint32_t>> kids;
    for (uint32_t i = 24; i < s.slots(); i++) if (s.has(i)) kids[s.parent(i)].push_back(i);
    std::unordered_map<uint32_t, std::vector<uint32_t>> links;
    for (auto& l : s.links()) links[l.parent].push_back(l.name);
    while (folders < 3000 && ms(t) < 6000) {
        uint32_t i = rng() % s.slots();
        if (!s.has(i) || !(s.flags(i) & core::Dir)) continue;
        auto p = s.path(i);
        if (p.empty()) continue;
        WIN32_FIND_DATAW f;
        HANDLE h = FindFirstFileW((full(d, p) + L"\\*").c_str(), &f);
        if (h == INVALID_HANDLE_VALUE) continue;
        if (GetFileAttributesW(full(d, p).c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) { FindClose(h); continue; }
        folders++;
        std::unordered_set<std::wstring> known;
        for (uint32_t k : kids[i]) known.insert(wide(std::string(s.name(k))));
        for (uint32_t n : links[i]) known.insert(wide(std::string(s.nameAt(n))));
        do {
            std::wstring n = f.cFileName;
            if (n == L"." || n == L"..") continue;
            files++;
            if (!known.count(n)) {
                absent++;
                if (shown++ < 5) SAY("    not indexed: %s\\%ls", p.c_str(), n.c_str());
            }
        } while (FindNextFileW(h, &f));
        FindClose(h);
    }
    SAY("  disk -> index: %d random folders, %d files, %d not in the index", folders, files, absent);
}

static void live(wchar_t d, const fs::path& dir, ntfs::Volume& v, core::Store& s, ntfs::Journal& at) {
    if (towupper(dir.wstring()[0]) != d) return;
    core::Options o;
    o.hidden = true;
    auto find = [&](const char* w) { return core::search(s, core::parse(w, 0), o); };
    auto wait = [&](const char* what, auto ok) {
        auto t = Clock::now();
        double read = 0;
        while (ms(t) < 5000) {
            auto r = Clock::now();
            v.follow(s, at);
            read = ms(r);
            if (ok()) { SAY("  live %-7s seen after %.1f ms (journal read %.1f ms)", what, ms(t), read); return; }
            Sleep(5);
        }
        SAY("  live %-7s FAILED, not seen in 5 s", what);
    };
    fs::create_directories(dir);
    auto a = dir / L"zqxfex-alpha.txt", b = dir / L"zqxfex-beta.txt";
    { FILE* f = _wfopen(a.c_str(), L"wb"); fputs("hi", f); fclose(f); }
    wait("create", [&] { return find("zqxfex-alpha").total == 1; });
    { FILE* f = _wfopen(a.c_str(), L"ab"); for (int i = 0; i < 3000; i++) fputs("0123456789", f); fclose(f); }
    wait("write", [&] { auto r = find("zqxfex-alpha"); return r.total == 1 && s.size(r.hits[0].slot) == 30002; });
    fs::rename(a, b);
    wait("rename", [&] { return find("zqxfex-beta").total == 1 && find("zqxfex-alpha.txt").hits.size() <= 1 &&
                               s.name(find("zqxfex-beta").hits[0].slot) == "zqxfex-beta.txt"; });
    fs::remove(b);
    wait("delete", [&] { return find("zqxfex-beta.txt").total == 0; });
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 4) return 2;
    g_log = _wfopen(argv[1], L"wb");
    if (!g_log) return 3;
    fs::path scratch = argv[2];
    fs::create_directories(scratch);
    size_t total = 0;
    for (const wchar_t* d = argv[3]; *d; d++) {
        wchar_t c = towupper(*d);
        SAY("%lc:", c);
        ntfs::Volume v;
        if (!v.open(c)) { SAY("  can't open, error %lu", v.error()); continue; }
        core::Store s;
        ntfs::Journal at;
        // A saved index from an earlier run is resumed, as the service will do.
        auto file = scratch / (std::wstring(1, c) + L".idx");
        auto t = Clock::now();
        uint64_t savedId = 0;
        int64_t savedUsn = 0;
        bool resumed = s.load(file.wstring(), savedId, savedUsn);
        if (resumed) {
            at = {savedId, 0, savedUsn};
            SAY("  resumed from the saved index");
        } else if (!v.scan(s, at)) { SAY("  scan failed, error %lu", v.error()); continue; }
        double scan = ms(t);
        t = Clock::now();
        auto state = v.follow(s, at);
        SAY("  ready after %.0f ms, then journal catch-up %.0f ms (state %d, error %lu)", scan, ms(t), (int)state, state == ntfs::Follow::Failed ? v.error() : 0);
        total += s.bytes();
        SAY("  %u files and folders, %zu extra hard links, %.1f MB held", s.count(), s.links().size(), s.bytes() / 1048576.0);

        t = Clock::now();
        bool ok = s.save(file.wstring(), at.id, at.next);
        double save = ms(t);
        core::Store again;
        uint64_t id;
        int64_t usn;
        t = Clock::now();
        ok = ok && again.load(file.wstring(), id, usn) && again.count() == s.count();
        SAY("  save %.0f ms, load %.0f ms, %s", save, ms(t), ok ? "matches" : "FAILED");
        again.reset(0);

        // Two drives can be measured at once; only one may time searches.
        HANDLE turn = CreateMutexW(nullptr, FALSE, L"Local\\FiletExplorerMeasure");
        WaitForSingleObject(turn, INFINITE);
        for (const char* q : {"a", "mock", "filet", "minecarft", "qzxwvk", "*.pdf", "type:image", "screenshot type:image", "size:>1gb"}) {
            double best = 1e9, sum = 0;
            uint32_t n = 0;
            for (int i = 0; i < 5; i++) {
                t = Clock::now();
                n = core::search(s, core::parse(q, (uint32_t)time(nullptr)), {}).total;
                double x = ms(t);
                best = std::min(best, x);
                sum += x;
            }
            SAY("  search %-24s %7u hits  best %5.1f ms  mean %5.1f ms", q, n, best, sum / 5);
        }
        core::Options o;
        o.order = core::Order::NewestCreated;
        o.skipNoise = true;
        o.limit = 50;
        t = Clock::now();
        auto r = core::search(s, core::parse("new:7d", (uint32_t)time(nullptr)), o);
        SAY("  new files, 7 days: %u hits in %.1f ms", r.total, ms(t));
        t = Clock::now();
        auto k = core::countKinds(s);
        SAY("  categories in %.1f ms: images %u, videos %u, audio %u, documents %u, archives %u, apps %u", ms(t), k.of[1], k.of[2], k.of[3], k.of[4], k.of[5], k.of[6]);
        ReleaseMutex(turn);
        CloseHandle(turn);
        std::map<std::string, int> from;
        o.limit = 300000;
        for (auto& h : core::search(s, core::parse("new:7d", (uint32_t)time(nullptr)), o).hits) {
            auto p = s.path(h.slot);
            size_t cut = 0;
            for (int n = 0; n < 4 && cut != std::string::npos; n++) cut = p.find('\\', cut + 1);
            from[p.substr(0, cut)]++;
        }
        std::vector<std::pair<int, std::string>> most;
        for (auto& [folder, n] : from) most.push_back({n, folder});
        std::sort(most.rbegin(), most.rend());
        for (size_t i = 0; i < most.size() && i < 12; i++) SAY("    new this week: %6d in %s", most[i].first, most[i].second.c_str());
        v.follow(s, at);
        accuracy(c, s);
        v.follow(s, at);
        coverage(c, s);
        live(c, scratch / L"live", v, s, at);
        PROCESS_MEMORY_COUNTERS_EX m{};
        GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&m, sizeof m);
        SAY("  peak memory so far %.0f MB", m.PeakWorkingSetSize / 1048576.0);
    }
    SAY("all drives together: %.1f MB held", total / 1048576.0);
    SAY("DONE");
    fclose(g_log);
}
