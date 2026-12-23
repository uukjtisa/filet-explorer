#include <windows.h>

#include <map>
#include <set>

#include "explorer/view/crawl.h"
#include "explorer/view/exif.h"
#include "tests/check.h"

using namespace crawl;

static std::map<std::wstring, std::vector<Item>> g_disk{
    {L"X:\\", {{L"DCIM", true}, {L"Android", true}, {L".hidden", true}, {L"a.txt"}, {L"loop", true, true}}},
    {L"X:\\DCIM", {{L"Camera", true}, {L"b.jpg"}}},
    {L"X:\\DCIM\\Camera", {{L"c.jpg"}, {L"d.jpg"}}},
    {L"X:\\Android", {{L"data", true}, {L"obb", true}, {L"media", true}}},
    {L"X:\\Android\\media", {{L"e.jpg"}}}};
static std::set<std::wstring> g_kept;
static std::map<std::wstring, uint32_t> g_bad;

static uint32_t list(const std::wstring& f, std::vector<Item>& out) {
    if (auto b = g_bad.find(f); b != g_bad.end()) return b->second;
    auto i = g_disk.find(f);
    if (i == g_disk.end()) return ERROR_PATH_NOT_FOUND;
    out = i->second;
    return 0;
}
static bool keep(const std::wstring& f) { return g_kept.insert(f).second; }
static Step run(Pass& p, int most = 100) {
    Step s = Step::More;
    while (s == Step::More && most--) s = step(p, list, keep);
    return s;
}

static void reading() {
    Pass p{{L"X:\\"}};
    CHECK(run(p) == Step::Done && p.next.empty());
    // Not what apps keep for themselves, nor hidden ones, nor through links.
    CHECK(g_kept == (std::set<std::wstring>{L"X:\\", L"X:\\DCIM", L"X:\\DCIM\\Camera", L"X:\\Android", L"X:\\Android\\media"}));
    CHECK(p.folders == 5 && p.files == 5);

    // Left in the middle and gone on with: each folder once, and none missed.
    g_kept.clear();
    Pass q{{L"X:\\"}};
    CHECK(run(q, 2) == Step::More && g_kept.size() == 2);
    CHECK(run(q) == Step::Done && g_kept.size() == 5 && q.folders == 5);

    // The phone goes away: nothing is lost, and it carries on when it's back.
    g_kept.clear();
    Pass r{{L"X:\\"}};
    run(r, 1);
    g_bad = {{L"X:\\DCIM", ERROR_NETNAME_DELETED}, {L"X:\\Android", ERROR_NETNAME_DELETED}};
    CHECK(run(r) == Step::Away && r.next.size() == 2);
    g_bad.clear();
    CHECK(run(r) == Step::Done && g_kept.size() == 5);

    // A drive that isn't there at all.
    g_bad = {{L"X:\\", ERROR_NETWORK_UNREACHABLE}};
    Pass s{{L"X:\\"}};
    CHECK(run(s) == Step::Away && s.next.size() == 1);
    // A protected folder is passed by.
    g_bad = {{L"X:\\DCIM", ERROR_ACCESS_DENIED}};
    g_kept.clear();
    Pass t{{L"X:\\"}};
    CHECK(run(t) == Step::Done && g_kept.size() == 3);
    g_bad.clear();
    // Nobody to hand it to: the folder is still to be read.
    Pass u{{L"X:\\"}};
    CHECK(step(u, list, [](auto&) { return false; }) == Step::NoIndex && u.next.size() == 1);
}

static void turns() {
    Drive d{.letter = L'X'};
    CHECK(!due(d, false, false, 3600, 100000));  // Off, as it is at first.
    CHECK(due(d, false, true, 3600, 100000) && !due(d, true, true, 3600, 100000));
    d.done = 99000;
    CHECK(!due(d, false, true, 3600, 100000) && due(d, false, true, 3600, 102600));
    d.want = true;
    CHECK(due(d, false, false, 3600, 100000) && !due(d, true, false, 3600, 100000));
    d.want = false, d.done = 0, d.held = 99000;  // Stopped by hand: not at once again.
    CHECK(!due(d, false, true, 3600, 100000));
    d.never = true;
    CHECK(!due(d, false, true, 3600, 999999));
}

static void photos() {
    // SOI, APP1 with two directories: the turn in one, the small picture in the other.
    std::vector<uint8_t> t{'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0, 0x12, 1, 3, 0, 1, 0, 0, 0, 6, 0, 0, 0, 26, 0, 0, 0,
                           2, 0, 1, 2, 4, 0, 1, 0, 0, 0, 56, 0, 0, 0, 2, 2, 4, 0, 1, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0,
                           0xFF, 0xD8, 1, 2, 0xFF, 0xD9};
    std::vector<uint8_t> d{0xFF, 0xD8, 0xFF, 0xE1, 0, (uint8_t)(t.size() + 8), 'E', 'x', 'i', 'f', 0, 0};
    d.insert(d.end(), t.begin(), t.end());
    d.insert(d.end(), {0xFF, 0xDA, 0, 2});
    auto x = view::exifOf(d.data(), d.size());
    CHECK(x.turn == 6 && x.size == 6 && x.at == 12 + 56 && d[x.at] == 0xFF);
    CHECK(!view::exifOf(d.data(), 40).size && !view::exifOf(d.data(), 0).size);
    // Nothing damaged may point outside what was read.
    unsigned seed = 7, bad = 0;
    for (int round = 0; round < 300000; round++) {
        auto b = d;
        for (int k = 0; k < 4; k++) seed = seed * 1103515245 + 12345, b[(seed >> 8) % b.size()] = (uint8_t)(seed >> 20);
        auto y = view::exifOf(b.data(), b.size());
        bad += y.size && y.at + y.size > b.size() || y.turn < 1 || y.turn > 8;
    }
    CHECK(!bad);
}

int main() {
    reading();
    turns();
    photos();
    return report();
}
