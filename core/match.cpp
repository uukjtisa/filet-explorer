#include "core/match.h"

#include <emmintrin.h>
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace core {
namespace {

constexpr char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }
constexpr bool upper(char c) { return c >= 'A' && c <= 'Z'; }
constexpr bool alnum(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || upper(c) || (unsigned char)c >= 0x80;
}

bool wordStart(std::string_view s, size_t i) {
    if (i == 0) return true;
    if (!alnum(s[i])) return false;
    return !alnum(s[i - 1]) || (upper(s[i]) && !upper(s[i - 1]));
}

// What each byte is, looked up instead of worked out: this runs on every name
// on the drive for every short word typed.
struct Table {
    enum : uint8_t { Alnum = 1, Upper = 2 };
    uint8_t kind[256]{};
    char low[256]{};
    uint32_t letter[256]{};
    constexpr Table() {
        for (int i = 0; i < 256; i++) {
            char c = (char)i;
            kind[i] = (uint8_t)((alnum(c) ? Alnum : 0) | (upper(c) ? Upper : 0));
            low[i] = lower(c);
            if (low[i] >= 'a' && low[i] <= 'z') letter[i] = 1u << (low[i] - 'a');
        }
    }
};
constexpr Table T;

bool acronym(std::string_view word, std::string_view name) {
    // Nobody types the first letters of seven words.
    if (word.size() < 2 || word.size() > 6) return false;
    size_t w = 0;
    uint8_t before = 0;
    for (char c : name) {
        uint8_t now = T.kind[(unsigned char)c];
        // A word starts after a gap, or at a capital after a small letter.
        bool starts = (now & Table::Alnum) && (!(before & Table::Alnum) || ((now & ~before) & Table::Upper));
        before = now;
        if (!starts) continue;
        if (T.low[(unsigned char)c] == word[w]) {
            if (++w == word.size()) return true;
        } else if (w) {
            return false;  // Word starts must be consecutive.
        }
    }
    return false;
}

// Damerau-Levenshtein distance, given up on once it passes `limit`.
int distance(std::string_view a, std::string_view b, int limit) {
    if (std::abs((int)a.size() - (int)b.size()) > limit) return limit + 1;
    if (a.size() > 63 || b.size() > 63) return limit + 1;
    int rows[3][64];
    int *prev2 = rows[0], *prev = rows[1], *cur = rows[2];
    for (size_t j = 0; j <= b.size(); j++) prev[j] = (int)j;
    for (size_t i = 1; i <= a.size(); i++) {
        cur[0] = (int)i;
        int best = cur[0];
        for (size_t j = 1; j <= b.size(); j++) {
            int cost = a[i - 1] == lower(b[j - 1]) ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
            if (i > 1 && j > 1 && a[i - 1] == lower(b[j - 2]) && a[i - 2] == lower(b[j - 1]))
                cur[j] = std::min(cur[j], prev2[j - 2] + 1);
            best = std::min(best, cur[j]);
        }
        if (best > limit) return limit + 1;
        int* t = prev2;
        prev2 = prev;
        prev = cur;
        cur = t;
    }
    return prev[b.size()];
}

// Measured against the name's own words, never against the whole name.
bool typo(std::string_view word, std::string_view name) {
    if (word.size() < 4) return false;
    int limit = word.size() <= 6 ? 1 : 2;
    // Each letter of the word that the name lacks costs at least one edit.
    auto letters = [](std::string_view s) {
        uint32_t m = 0;
        for (char c : s) m |= T.letter[(unsigned char)c];
        return m;
    };
    if ((int)__popcnt(letters(word) & ~letters(name)) > limit) return false;
    size_t i = 0;
    while (i < name.size()) {
        while (i < name.size() && !alnum(name[i])) i++;
        size_t start = i;
        while (i < name.size() && alnum(name[i]) && (i == start || !wordStart(name, i))) i++;
        if (i > start && distance(word, name.substr(start, i - start), limit) <= limit) return true;
    }
    return false;
}

}  // namespace

std::string fold(std::string_view utf8) {
    if (std::none_of(utf8.begin(), utf8.end(), [](char c) { return (unsigned char)c >= 0x80; })) {
        std::string out(utf8);
        for (char& c : out) c = lower(c);
        return out;
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), nullptr, 0);
    std::wstring wide(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), wide.data(), n);
    std::wstring parts((size_t)n * 4 + 8, 0);
    int m = FoldStringW(MAP_COMPOSITE, wide.data(), n, parts.data(), (int)parts.size());
    if (m <= 0) {
        parts = wide;
        m = n;
    }
    std::wstring kept;
    std::vector<WORD> types(m);
    GetStringTypeW(CT_CTYPE3, parts.data(), m, types.data());
    for (int i = 0; i < m; i++)
        if (!(types[i] & C3_NONSPACING)) kept.push_back(parts[i]);
    if (!kept.empty()) CharLowerBuffW(kept.data(), (DWORD)kept.size());
    int k = WideCharToMultiByte(CP_UTF8, 0, kept.data(), (int)kept.size(), nullptr, 0, nullptr, nullptr);
    std::string out(k, 0);
    WideCharToMultiByte(CP_UTF8, 0, kept.data(), (int)kept.size(), out.data(), k, nullptr, nullptr);
    return out;
}

size_t findNoCase(std::string_view name, std::string_view word, size_t from) {
    if (word.empty()) return from <= name.size() ? from : std::string_view::npos;
    if (word.size() > name.size()) return std::string_view::npos;
    const char first = word[0];
    const size_t last = name.size() - word.size();
    size_t i = from;
    // Sixteen places at a time: the word's first and last letters, in either
    // case, before looking at what lies between them.
    const size_t span = word.size() - 1;
    auto both = [](char c) { return c >= 'a' && c <= 'z' ? char(c - 32) : c; };
    const __m128i a = _mm_set1_epi8(first), A = _mm_set1_epi8(both(first));
    const __m128i z = _mm_set1_epi8(word[span]), Z = _mm_set1_epi8(both(word[span]));
    for (; i + span + 16 <= name.size(); i += 16) {
        __m128i head = _mm_loadu_si128((const __m128i*)(name.data() + i));
        __m128i tail = _mm_loadu_si128((const __m128i*)(name.data() + i + span));
        unsigned bits = (unsigned)_mm_movemask_epi8(
            _mm_and_si128(_mm_or_si128(_mm_cmpeq_epi8(head, a), _mm_cmpeq_epi8(head, A)),
                          _mm_or_si128(_mm_cmpeq_epi8(tail, z), _mm_cmpeq_epi8(tail, Z))));
        while (bits) {
            unsigned long at;
            _BitScanForward(&at, bits);
            bits &= bits - 1;
            size_t k = 1;
            while (k < span && lower(name[i + at + k]) == word[k]) k++;
            if (k >= span) return i + at;
        }
    }
    for (; i <= last; i++) {
        if (lower(name[i]) != first) continue;
        size_t k = 1;
        while (k < word.size() && lower(name[i + k]) == word[k]) k++;
        if (k == word.size()) return i;
    }
    return std::string_view::npos;
}

Rank judge(std::string_view word, std::string_view name, bool ascii, bool typos) {
    std::string folded;
    std::string_view text = name;
    if (!ascii) {
        folded = fold(name);
        text = folded;
    }
    size_t at = findNoCase(text, word);
    if (at != std::string_view::npos) {
        if (at == 0) {
            if (text.size() == word.size()) return Rank::Exact;
            // "report" is the whole of "report.pdf" to a person.
            size_t dot = text.rfind('.');
            if (dot == word.size()) return Rank::Exact;
            return Rank::Prefix;
        }
        for (size_t i = at; i != std::string_view::npos; i = findNoCase(text, word, i + 1))
            if (wordStart(text, i)) return Rank::WordStart;
        return Rank::Contains;
    }
    if (acronym(word, ascii ? name : text)) return Rank::Acronym;
    if (typos && typo(word, text)) return Rank::Typo;
    return Rank::None;
}

bool glob(std::string_view p, std::string_view s) {
    size_t i = 0, j = 0, star = std::string_view::npos, mark = 0;
    while (j < s.size()) {
        if (i < p.size() && p[i] == '*') {
            star = i++;
            mark = j;
        } else if (i < p.size() && (p[i] == '?' || p[i] == s[j])) {
            i++;
            j++;
            // `?` takes one whole character, not one byte of it.
            if (p[i - 1] == '?')
                while (j < s.size() && ((unsigned char)s[j] & 0xC0) == 0x80) j++;
        } else if (star != std::string_view::npos) {
            i = star + 1;
            j = ++mark;
        } else {
            return false;
        }
    }
    while (i < p.size() && p[i] == '*') i++;
    return i == p.size();
}

}  // namespace core
