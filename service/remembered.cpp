#include "service/remembered.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>

namespace service {
namespace {
constexpr size_t Most = 300000;
constexpr uint32_t Magic = 0x31524546;  // "FER1"

std::string keyOf(std::string_view folder) {
    std::string k = core::fold(folder);
    if (k.empty() || k.back() != '\\') k += '\\';
    return k;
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
    m_dirty = true;
    trim();
    if (GetTickCount64() - m_saved > 60000) save();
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
                            std::vector<std::pair<uint64_t, protocol::Hit>>& out) const {
    std::string below = under.empty() ? "" : keyOf(under);
    uint32_t total = 0;
    std::lock_guard g(m_lock);
    for (auto it = below.empty() ? m_folders.begin() : m_folders.lower_bound(below); it != m_folders.end(); ++it) {
        if (!below.empty() && !it->first.starts_with(below)) break;
        auto& l = it->second.listing;
        for (auto& e : l.entries) {
            bool dir = e.flags & protocol::Folder;
            auto r = core::test(q, {e.name, dir, e.size, e.modified, 0});
            if (r == core::Rank::None || e.name[0] == '.') continue;
            if (++total > limit) continue;
            protocol::Hit h;
            h.path = l.folder + (l.folder.back() == '\\' ? "" : "\\") + e.name;
            h.size = e.size;
            h.modified = e.modified;
            h.flags = (uint8_t)(e.flags | protocol::Remembered);
            h.rank = (uint8_t)r;
            out.emplace_back((uint32_t)r << 24 | 1u << 23, std::move(h));
        }
    }
    return total;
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
