#include <windows.h>

#include <cstring>
#include <vector>

#include "core/store.h"
#include "service/record.h"
#include "service/remembered.h"
#include "tests/check.h"

static std::vector<uint8_t> make() {
    std::vector<uint8_t> d(1024);
    auto w16 = [&](size_t at, uint16_t v) { memcpy(&d[at], &v, 2); };
    auto w32 = [&](size_t at, uint32_t v) { memcpy(&d[at], &v, 4); };
    auto w64 = [&](size_t at, uint64_t v) { memcpy(&d[at], &v, 8); };
    memcpy(&d[0], "FILE", 4);
    w16(4, 48); w16(6, 3); w16(16, 7); w16(20, 56); w16(22, 1);
    size_t a = 56;
    w32(a, 0x10); w32(a + 4, 72); w32(a + 16, 48); w16(a + 20, 24);
    w64(a + 24, 116444736000000000ull + 10000000ull * 1000);
    w64(a + 32, 116444736000000000ull + 10000000ull * 2000);
    w32(a + 24 + 32, FILE_ATTRIBUTE_HIDDEN);
    a += 72;
    for (int ns : {2, 1}) {
        const wchar_t* text = ns == 2 ? L"NOTES~1.TXT" : L"notes \x00e9.txt";
        size_t n = wcslen(text), len = (24 + 66 + n * 2 + 7) & ~7ull;
        w32(a, 0x30); w32(a + 4, (uint32_t)len); w32(a + 16, (uint32_t)(66 + n * 2)); w16(a + 20, 24);
        w64(a + 24, 0x0003000000000123ull);
        d[a + 24 + 64] = (uint8_t)n; d[a + 24 + 65] = (uint8_t)ns;
        memcpy(&d[a + 24 + 66], text, n * 2);
        a += len;
    }
    w32(a, 0x80); w32(a + 4, 72); d[a + 8] = 1; w64(a + 48, 6'000'000'000ull);
    a += 72;
    w32(a, 0xFFFFFFFF);
    w32(24, (uint32_t)a + 8);
    // What NTFS does on the way to the disk.
    w16(48, 0xBEEF);
    for (int i = 1; i <= 2; i++) {
        memcpy(&d[48 + i * 2], &d[i * 512 - 2], 2);
        w16(i * 512 - 2, 0xBEEF);
    }
    return d;
}

static void remembering() {
    wchar_t temp[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    GetTempFileNameW(temp, L"fex", 0, path);
    DeleteFileW(path);
    auto count = [](service::Remembered& r, const char* q, const char* under = "") {
        std::vector<std::pair<uint64_t, protocol::Hit>> out;
        return r.search(core::parse(q, 0), under, 100, out);
    };
    {
        service::Remembered r(path);
        CHECK(r.put({"X:\\DCIM", {{"Camera", 0, 5, protocol::Folder}, {"holiday.jpg", 10, 6, 0}}}));
        CHECK(r.put({"X:\\DCIM\\Camera", {{"holiday 2.jpg", 10, 6, 0}}}));
        CHECK(!r.put({"nonsense", {}}) && !r.put({"X:\\..\\up", {}}));
        CHECK(count(r, "holiday") == 2 && count(r, "holiday", "X:\\DCIM\\Camera") == 1 && count(r, "holiday", "Y:\\") == 0);
        CHECK(count(r, "type:image") == 2);
    }
    {
        service::Remembered r(path);
        CHECK(count(r, "holiday") == 2);  // Kept over a restart.
        // The folder is gone from its parent, and so is what it held.
        CHECK(r.put({"X:\\DCIM", {{"holiday.jpg", 10, 6, 0}}}));
        CHECK(count(r, "holiday") == 1);
    }
    DeleteFileW(path);
}

int main() {
    remembering();
    auto d = make();
    auto r = ntfs::parseRecord(d.data(), d.size(), 512, true);
    CHECK(r.has_value());
    if (r) {
        CHECK(r->seq == 7 && !r->dir && r->base == 0);
        CHECK(r->created == 1000 && r->modified == 2000 && r->flags == core::Hidden);
        CHECK(r->names.size() == 1 && r->names[0].text == "notes \xC3\xA9.txt" && r->names[0].parent == 0x123);
        CHECK(r->size == 6'000'000'000ull);
    }
    d = make();
    d[1023] ^= 1;  // The second half is from another write.
    CHECK(!ntfs::parseRecord(d.data(), d.size(), 512, true));
    d = make();
    d[22] = 0;
    CHECK(!ntfs::parseRecord(d.data(), d.size(), 512, true));
    // No damaged record may read outside its buffer or hang.
    unsigned seed = 1;
    for (int round = 0; round < 200000; round++) {
        d = make();
        for (int k = 0; k < 4; k++) {
            seed = seed * 1103515245 + 12345;
            d[(seed >> 8) % 480] = (uint8_t)(seed >> 20);
        }
        ntfs::parseRecord(d.data(), d.size(), 512, false);
    }
    CHECK(true);
    return report();
}
