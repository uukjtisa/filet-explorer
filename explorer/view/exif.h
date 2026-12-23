// The small picture that cameras and phones keep at the start of a photo, and
// which way up it goes. Reads only what it is given, whatever that is.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace view {

struct Exif {
    size_t at = 0, size = 0;  // Where the small one is. Size 0 when there is none.
    int turn = 1;             // As in the standard, 1 to 8.
};

inline Exif exifOf(const uint8_t* d, size_t n) {
    Exif out;
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return out;
    for (size_t at = 2; at + 4 <= n && d[at] == 0xFF;) {
        const int mark = d[at + 1];
        const size_t len = (size_t)d[at + 2] << 8 | d[at + 3];
        if (mark == 0xDA || len < 2) break;
        const size_t from = at + 4 + 6, end = at + 2 + len;
        at = end;
        if (mark != 0xE1 || end > n || from + 8 > end || memcmp(d + from - 6, "Exif\0", 6)) continue;
        const uint8_t* t = d + from;
        const size_t all = end - from;
        const bool little = t[0] == 'I';
        auto u16 = [&](size_t i) -> uint32_t { return i + 2 > all ? 0 : little ? t[i] | t[i + 1] << 8 : t[i] << 8 | t[i + 1]; };
        auto u32 = [&](size_t i) -> uint32_t { return i + 4 > all ? 0 : little ? u16(i) | u16(i + 2) << 16 : u16(i) << 16 | u16(i + 2); };
        uint32_t dir = u32(4), tiny = 0, size = 0;
        for (int which = 0; which < 2 && dir && dir < all; which++) {
            const uint32_t count = u16(dir);
            for (uint32_t i = 0; i < count && dir + 2 + (size_t)i * 12 + 12 <= all; i++) {
                const size_t e = dir + 2 + (size_t)i * 12;
                const uint32_t tag = u16(e);
                if (!which && tag == 0x112 && u16(e + 8) >= 1 && u16(e + 8) <= 8) out.turn = (int)u16(e + 8);
                if (which && tag == 0x201) tiny = u32(e + 8);
                if (which && tag == 0x202) size = u32(e + 8);
            }
            dir = u32((size_t)dir + 2 + (size_t)count * 12);
        }
        if (tiny && size > 4 && tiny < all && size <= all - tiny && t[tiny] == 0xFF && t[tiny + 1] == 0xD8) out.at = from + tiny, out.size = size;
        return out;
    }
    return out;
}

}  // namespace view
