#include "service/remembered.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>

namespace service {
namespace {
constexpr size_t Most = 1000000;
constexpr uint32_t Magic = 0x31524546;  // "FER1"

std::string keyOf(std::string_view folder) {
    std::string k = core::fold(folder);
    if (k.empty() || k.back() != '\\') k += '\\';
    return k;
}
// What apps keep for themselves, which isn't about a person's own files.
bool noisy(const std::string& key) {
    return key.find("\\.", 2) != std::string::npos || key.find("\\android\\data\\") != std::string::npos || key.find("\\android\\obb\\") != std::string::npos ||
           key.find("cache\\") != std::string::npos || key.find("\\$recycle.bin\\") != std::string::npos;
}
}  // namespace

Remembered::Remembered(std::wstring file) : m_file(std::move(file)) { load(); }
Remembered::~Remembered() { save(); }

bool Remembered::put(protocol::Listing l) {
    auto& f = l.folder;
    bool letter = f.size() >= 3 && ((f[0] | 32) >= 'a' && (f[0] | 32) <= 'z') && f[1] == ':' && f[2] == '\\';
    if (!letter || f.find("\\..") != std::string::npos || l.entries.size() > Most / 2) return false;
    std::string key = keyOf(f);
    std::lock_guard g(m_lock);
    if (m_off) return false;
    // Folders that left this one take what was known below them along.
    std::vector<std::string> kept;
    for (auto& e : l.entries)
        if (e.flags & protocol::Folder) kept.push_back(core::fold(e.name));
    std::sort(kept.begin(), kept.end());
    for (auto it = m_folders.upper_bound(key); it != m_folders.end() && it->first.starts_with(key);) {
        auto child = it->first.substr(key.size(), it->first.find('\\', key.size()) - key.size());
        if (std::binary_search(kept.begin(), kept.end(), child)) {
            ++it;
            continue;
        }
        m_entries -= it->second.listing.entries.size();
        it = m_folders.erase(it);
    }
    auto& slot = m_folders[key];
    m_entries += l.entries.size();
    m_entries -= slot.listing.entries.size();
    slot = {std::move(l), ++m_clock};
    m_dirty = m_uncounted = true;
    trim();
    // The more there is, the longer it takes to write, so the less often.
    if (GetTickCount64() - m_saved > 60000 + m_entries / 2) save();
    return true;
}

void Remembered::trim() {
    while (m_entries > Most && m_folders.size() > 1) {
        auto old = std::min_element(m_folders.begin(), m_folders.end(), [](auto& a, auto& b) { return a.second.used < b.second.used; });
        m_entries -= old->second.listing.entries.size();
        m_folders.erase(old);
    }
}

uint32_t Remembered::search(const core::Query& q, std::string_view under, uint32_t limit,
                            std::vector<std::pair<uint64_t, protocol::Hit>>& out, uint32_t drives, core::Order order, bool skipNoise) const {
    std::string below = under.empty() ? "" : keyOf(under);
    struct Found {
        uint64_t score;
        const protocol::Listing* in;
        const protocol::Entry* file;
        core::Rank rank;
    };
    std::vector<Found> all;
    std::lock_guard g(m_lock);
    for (auto it = below.empty() ? m_folders.begin() : m_folders.lower_bound(below); it != m_folders.end(); ++it) {
        if (!below.empty() && !it->first.starts_with(below)) break;
        if (drives && !(drives >> (it->first[0] - 'a') & 1)) continue;
        if (skipNoise && noisy(it->first)) continue;
        for (auto& e : it->second.listing.entries) {
            bool dir = e.flags & protocol::Folder;
            // When a file came isn't known there, so it is as old as what's in it.
            auto r = core::test(q, {e.name, dir, e.size, e.modified, e.modified});
            if (r == core::Rank::None || e.name[0] == '.' || (dir && order == core::Order::NewestCreated)) continue;
            uint64_t score = (uint64_t)r << 24 | 1u << 23;
            if (order == core::Order::Largest) score = ~e.size;
            else if (order != core::Order::Relevance && order != core::Order::Name) score = (uint32_t)~e.modified;
            all.push_back({score, &it->second.listing, &e, r});
        }
    }
    // The best ones, as the drives of this PC give theirs.
    if (all.size() > limit) {
        std::nth_element(all.begin(), all.begin() + limit, all.end(), [&](auto& a, auto& b) {
            return order == core::Order::Name ? core::nameBefore(a.file->name, b.file->name) : a.score < b.score;
        });
    }
    const auto total = (uint32_t)all.size();
    if (all.size() > limit) all.resize(limit);
    for (auto& f : all) {
        protocol::Hit h;
        h.path = f.in->folder + (f.in->folder.back() == '\\' ? "" : "\\") + f.file->name;
        h.size = f.file->size;
        h.modified = f.file->modified;
        h.flags = (uint8_t)(f.file->flags | protocol::Remembered);
        h.rank = (uint8_t)f.rank;
        out.emplace_back(f.score, std::move(h));
    }
    return total;
}

void Remembered::counts(uint32_t drives, uint32_t (&add)[9]) const {
    std::lock_guard g(m_lock);
    // Not again for every folder while a drive is being read.
    if (m_uncounted && (!m_countedAt || GetTickCount64() - m_countedAt > 5000)) {
        m_kinds.clear();
        for (auto& [key, folder] : m_folders) {
            if (noisy(key)) continue;
            auto& k = m_kinds[key[0]];
            for (auto& e : folder.listing.entries)
                if (e.name[0] != '.') k.of[(int)core::kindOf(e.name, e.flags & protocol::Folder)]++;
        }
        m_countedAt = GetTickCount64();
        m_uncounted = false;
    }
    for (auto& [letter, k] : m_kinds)
        if (drives >> (letter - 'a') & 1)
            for (int i = 1; i < 8; i++) add[i] += k.of[i];
}

void Remembered::save() {  // With the lock held, or from the destructor.
    if (!m_dirty) return;
    m_saved = GetTickCount64();
    std::wstring temp = m_file + L".new";
    FILE* f = _wfopen(temp.c_str(), L"wb");
    if (!f) return;
    bool ok = fwrite(&Magic, 4, 1, f) == 1;
    for (auto& [key, v] : m_folders) {
        protocol::Writer w;
        write(w, v.listing);
        auto& d = w.finish();
        ok = ok && fwrite(d.data(), 1, d.size(), f) == d.size();
    }
    ok = !fclose(f) && ok;
    if (ok && MoveFileExW(temp.c_str(), m_file.c_str(), MOVEFILE_REPLACE_EXISTING)) m_dirty = false;
    else DeleteFileW(temp.c_str());
}

void Remembered::keep(bool on) {
    std::lock_guard g(m_lock);
    m_off = !on;
    if (on) return;
    m_folders.clear();
    m_kinds.clear();
    m_entries = 0;
    m_dirty = false;
    m_uncounted = true;
    m_countedAt = 0;
    DeleteFileW(m_file.c_str());
}

void Remembered::load() {
    FILE* f = _wfopen(m_file.c_str(), L"rb");
    if (!f) return;
    uint32_t n = 0;
    std::vector<char> d;
    if (fread(&n, 4, 1, f) == 1 && n == Magic) {
        while (fread(&n, 4, 1, f) == 1 && n && n <= protocol::kMaxQuestion) {
            d.resize(n);
            if (fread(d.data(), 1, n, f) != n) break;
            protocol::Reader r(d.data(), n);
            protocol::Listing l;
            if (!read(r, l) || l.folder.empty()) break;
            m_entries += l.entries.size();
            auto key = keyOf(l.folder);
            m_folders[key] = {std::move(l), ++m_clock};
        }
    }
    fclose(f);
}

}  // namespace service
