#include "service/record.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

#include "core/store.h"

namespace ntfs {
namespace {

template <class T>
T get(const uint8_t* p) {
    T v;
    memcpy(&v, p, sizeof v);
    return v;
}

uint32_t unixTime(uint64_t filetime) {
    constexpr uint64_t Epoch = 116444736000000000ull;
    if (filetime <= Epoch) return 0;
    return (uint32_t)std::min<uint64_t>((filetime - Epoch) / 10000000, UINT32_MAX);
}

std::string utf8(const uint8_t* p, size_t units) {
    std::string out(units, 0);
    size_t i = 0;
    for (; i < units; i++) {
        uint16_t c = get<uint16_t>(p + i * 2);
        if (c >= 0x80) break;
        out[i] = (char)c;
    }
    if (i == units) return out;
    wchar_t wide[256];
    memcpy(wide, p, units * 2);
    char buffer[1024];
    int n = WideCharToMultiByte(CP_UTF8, 0, wide, (int)units, buffer, sizeof buffer, nullptr, nullptr);
    return {buffer, (size_t)std::max(n, 0)};
}

bool repair(uint8_t* d, size_t size, size_t sector) {
    size_t at = get<uint16_t>(d + 4), count = get<uint16_t>(d + 6);
    if (count < 2 || at + count * 2 > size || (count - 1) * sector > size) return false;
    for (size_t i = 1; i < count; i++) {
        uint8_t* end = d + i * sector - 2;
        if (memcmp(end, d + at, 2)) return false;  // Caught halfway through a write.
        memcpy(end, d + at + i * 2, 2);
    }
    return true;
}

}  // namespace

std::optional<Record> parseRecord(uint8_t* d, size_t size, size_t sector, bool raw) {
    if (size < 48 || memcmp(d, "FILE", 4)) return std::nullopt;
    uint16_t state = get<uint16_t>(d + 22);
    if (!(state & 1)) return std::nullopt;
    if (raw && !repair(d, size, sector)) return std::nullopt;

    Record r;
    r.seq = get<uint16_t>(d + 16);
    r.dir = state & 2;
    r.base = slotOf(get<uint64_t>(d + 32));
    size_t used = std::min<size_t>(get<uint32_t>(d + 24), size);

    for (size_t at = get<uint16_t>(d + 20); at + 24 <= used;) {
        const uint8_t* a = d + at;
        uint32_t type = get<uint32_t>(a), length = get<uint32_t>(a + 4);
        if (type == 0xFFFFFFFF) break;
        if (length < 24 || length > used - at) return std::nullopt;
        bool outside = a[8];
        const uint8_t* v = nullptr;
        size_t n = 0;
        if (!outside) {
            n = get<uint32_t>(a + 16);
            size_t offset = get<uint16_t>(a + 20);
            if (offset > length || n > length - offset) return std::nullopt;
            v = a + offset;
        }
        switch (type) {
            case 0x10:  // Dates and attributes.
                if (v && n >= 36) {
                    r.created = unixTime(get<uint64_t>(v));
                    r.modified = unixTime(get<uint64_t>(v + 8));
                    uint32_t f = get<uint32_t>(v + 32);
                    r.flags = (f & FILE_ATTRIBUTE_HIDDEN ? core::Hidden : 0) |
                              (f & FILE_ATTRIBUTE_SYSTEM ? core::System : 0);
                    r.hasTimes = true;
                }
                break;
            case 0x20:  // Where the parts that didn't fit here are.
                if (outside) {
                    r.othersElsewhere = true;
                } else {
                    for (size_t i = 0; i + 26 <= n;) {
                        size_t step = get<uint16_t>(v + i + 4);
                        if (step < 26) break;
                        r.others.push_back(slotOf(get<uint64_t>(v + i + 16)));
                        i += step;
                    }
                    std::sort(r.others.begin(), r.others.end());
                    r.others.erase(std::unique(r.others.begin(), r.others.end()), r.others.end());
                }
                break;
            case 0x30:  // A name.
                if (v && n >= 66) {
                    size_t units = v[64];
                    if (v[65] != 2 && units && 66 + units * 2 <= n)
                        r.names.push_back({slotOf(get<uint64_t>(v)), utf8(v + 66, units)});
                }
                break;
            case 0x80:  // The contents. A named one is a side stream.
                if (a[9]) break;
                if (!outside) r.size = n;
                else if (length >= 56 && get<uint64_t>(a + 16) == 0) r.size = get<uint64_t>(a + 48);
                break;
        }
        at += length;
    }
    return r;
}

}  // namespace ntfs
