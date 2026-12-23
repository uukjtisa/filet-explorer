#include <windows.h>

#include <string>

#include "core/search.h"
#include "tests/check.h"
using namespace core;

static Rank j(const char* w, const char* n, bool typos = true) {
    std::string s = n;
    bool ascii = true;
    for (char c : s) ascii &= (unsigned char)c < 0x80;
    return judge(fold(w), s, ascii, typos);
}

static void gate() {
    CHECK(j("minecraft", "7_6M_views_51K_reactions_EPIC_spinning_backfire.jpg") == Rank::None);
    CHECK(j("craft", "Minecraft_world.zip") == Rank::Contains);
    CHECK(j("minecarft", "Minecraft_world.zip") == Rank::Typo);
    CHECK(j("minecarft", "Minecraft_world.zip", false) == Rank::None);
    CHECK(j("mc", "Mine Craft") == Rank::Acronym);
    CHECK(j("mc", "MineCraft") == Rank::Acronym);
    CHECK(j("mc", "mine-craft") == Rank::Acronym);
    CHECK(j("report", "report.pdf") == Rank::Exact);
    CHECK(j("filet", "filet") == Rank::Exact);
    CHECK(j("filet", "filet-desktop") == Rank::Prefix);
    CHECK(j("desk", "filet-desktop") == Rank::WordStart);
    CHECK(j("resume", "R\xC3\xA9sum\xC3\xA9.docx") == Rank::Exact);
    CHECK(j("resume", "Re\xCC\x81sume\xCC\x81.docx") == Rank::Exact);
    CHECK(j("cat", "dog.txt") == Rank::None);
    CHECK(j("screnshot", "screenshot_01.png") == Rank::Typo);
}

// The fast search must agree with a plain one at every length and offset.
static void finding() {
    unsigned seed = 3;
    auto next = [&](unsigned n) { seed = seed * 1103515245 + 12345; return (seed >> 16) % n; };
    int bad = 0;
    for (int round = 0; round < 200000; round++) {
        std::string name(next(60), 0), word(1 + next(5), 0);
        for (char& c : name) c = "abAB._"[next(6)];
        for (char& c : word) c = "ab._"[next(4)];
        size_t from = next(4), plain = fold(name).find(word, from);
        if (findNoCase(name, word, from) != plain) bad++;
    }
    CHECK(bad == 0);
}

static void globs() {
    CHECK(glob("*.md", "readme.md"));
    CHECK(!glob("*.md", "readme.mdx"));
    CHECK(glob("report-??.pdf", "report-07.pdf"));
    CHECK(!glob("report-??.pdf", "report-7.pdf"));
    CHECK(glob("?.txt", "\xC3\xA9.txt"));
    CHECK(glob("*", ""));
}

static void queries() {
    Query q = parse("type:image,video holiday size:>10mb modified:<7d", 1'000'000'000);
    CHECK(q.kinds.size() == 2 && q.words.size() == 1 && q.words[0] == "holiday");
    CHECK(q.minSize == 10485760ull);
    CHECK(q.modifiedAfter == 1'000'000'000u - 7 * 86400);
    CHECK(parse("ext: pdf", 0).exts.at(0) == "pdf");
    CHECK(parse("ext:.PDF,docx", 0).exts.size() == 2);
    CHECK(parse("type:", 0).empty());
    CHECK(parse("c:thing", 0).words.at(0) == "c:thing");
    CHECK(parse("size:>huge", 0).words.size() == 1);
    CHECK(parse("\"two words\"", 0).words.at(0) == "two words");
    CHECK(parse("*.md notes", 0).globs.size() == 1);
    CHECK(kindOf("IMG.JPG", false) == Kind::Image);
    CHECK(kindOf("x.jpg", true) == Kind::Folder);
    CHECK(kindOf(".gitignore", false) == Kind::Other);
}

static FileInfo file(uint32_t parent, uint8_t flags = 0, uint64_t size = 0, uint32_t t = 0) {
    FileInfo f;
    f.parent = parent; f.flags = flags; f.size = size; f.modified = f.created = t;
    return f;
}

static void stores() {
    Store s;
    s.reset(64);
    s.put(5, file(5, Dir), ".");
    s.put(30, file(5, Dir), "Users");
    s.put(31, file(30, Dir), "me");
    s.put(32, file(31, 0, 5'000'000'000ull, 100), "Report.pdf");
    s.put(33, file(30, Dir | Hidden), "AppData");
    s.put(34, file(33, 0, 9, 200), "report-cache.txt");
    s.put(35, file(99), "report-orphan.txt");
    CHECK(s.path(32) == "\\Users\\me\\Report.pdf");
    CHECK(s.path(35).empty());
    CHECK(s.size(32) == 5'000'000'000ull);

    Options o;
    auto r = search(s, parse("report", 0), o);
    CHECK(r.total == 1 && r.hits.at(0).slot == 32);
    o.hidden = true;
    r = search(s, parse("report", 0), o);
    CHECK(r.total == 2 && r.hits.at(0).slot == 32);
    o.under = 33;
    r = search(s, parse("report", 0), o);
    CHECK(r.total == 1 && r.hits.at(0).slot == 34);
    o = {};
    CHECK(search(s, parse("size:>4gb", 0), o).total == 1);
    CHECK(search(s, parse("reprot", 0), o).total == 1);

    // Same name: the one changed last comes first, but never above a better match.
    s.put(36, file(31, 0, 1, 7200 * 10), "notes.txt");
    s.put(37, file(30, 0, 1, 7200 * 90), "notes.txt");
    s.put(38, file(30, 0, 1, 7200 * 99), "my notes.txt");
    Options aged;
    aged.now = 7200 * 100;
    r = search(s, parse("notes", 0), aged);
    CHECK(r.hits.size() == 3 && r.hits[0].slot == 37 && r.hits[1].slot == 36 && r.hits[2].slot == 38);
    Options named;
    named.order = Order::Name;
    r = search(s, parse("ext:txt", 0), named);
    CHECK(r.hits.size() == 3 && r.hits[0].slot == 38);
    named.order = Order::Largest;
    s.put(39, file(30, 0, 6'000'000'000ull, 1), "big.txt");
    CHECK(search(s, parse("ext:txt", 0), named).hits.at(0).slot == 39);
    s.remove(39);
    CHECK(search(s, parse("report only:pdf", 0), Options{}).total == 1);
    CHECK(search(s, parse("report only:srt,vtt", 0), Options{}).total == 0);
    CHECK(search(s, parse("users only:folders", 0), Options{}).total == 1);
    CHECK(parse("only:srt", 0).empty());
    // New files leaves out folders.
    aged.order = Order::NewestCreated;
    aged.skipNoise = true;
    CHECK(search(s, parse("type:folder", 0), aged).total == 0);

    // Moving a folder moves what's inside it.
    s.put(31, file(5, Dir), "moved");
    CHECK(s.path(32) == "\\moved\\Report.pdf");
    s.addLink(32, 30, "Second.pdf");
    CHECK(search(s, parse("second", 0), o).total == 1);
    s.compact();
    CHECK(s.path(32) == "\\moved\\Report.pdf" && s.linkPath(s.links().at(0)) == "\\Users\\Second.pdf");

    wchar_t temp[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    GetTempFileNameW(temp, L"fex", 0, path);
    CHECK(s.save(path, 77, 88));
    Store t;
    uint64_t id = 0;
    int64_t usn = 0;
    CHECK(t.load(path, id, usn) && id == 77 && usn == 88 && t.path(32) == s.path(32) && t.count() == s.count());
    // One changed byte must be refused, not half believed.
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    SetFilePointer(f, 900, nullptr, FILE_BEGIN);
    DWORD n;
    WriteFile(f, "X", 1, &n, nullptr);
    CloseHandle(f);
    CHECK(!t.load(path, id, usn) && t.count() == 0);
    DeleteFileW(path);

    s.remove(32);
    CHECK(!s.has(32) && s.links().empty() && s.path(32).empty());
    s.put(40, file(41, Dir), "a");
    s.put(41, file(40, Dir), "b");
    CHECK(s.path(40).empty());  // A loop ends instead of hanging.
}

int main() {
    gate();
    finding();
    globs();
    queries();
    stores();
    return report();
}
