#include "core/store.h"

#include <utility>
#include <new>
#include <windows.h>

#include <algorithm>
#include <cstring>

namespace core {
namespace {

struct Header {
    char magic[8];
    uint32_t version, slots, count, links;
    uint64_t names, journalId;
    int64_t nextUsn;
    uint64_t checksum;
};
constexpr char kMagic[8] = {'F', 'I', 'L', 'E', 'T', 'I', 'D', 'X'};
constexpr uint32_t kVersion = 1;

uint64_t mix(uint64_t h, const void* data, size_t n) {
    const auto* p = (const unsigned char*)data;
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t v;
        memcpy(&v, p, 8);
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 32;
    }
    for (; n; n--) h = (h ^ *p++) * 1099511628211ull;
    return h;
}

bool transfer(HANDLE f, void* data, size_t n, bool write) {
    auto* p = (char*)data;
    while (n) {
        DWORD part = (DWORD)std::min<size_t>(n, 64u << 20), done = 0;
        BOOL ok = write ? WriteFile(f, p, part, &done, nullptr) : ReadFile(f, p, part, &done, nullptr);
        if (!ok || !done) return false;
        p += done;
        n -= done;
    }
    return true;
}

}  // namespace

void Store::reset(uint32_t slots) {
    m_files.assign(slots, File{});
    m_names.clear();
    m_names.reserve((size_t)slots * 28);
    m_links.clear();
    m_count = 0;
    m_wasted = 0;
}

std::string_view Store::at(uint32_t o) const {
    uint16_t n;
    memcpy(&n, &m_names[o], 2);
    return {&m_names[o] + 2, n};
}

uint32_t Store::append(std::string_view name) {
    auto offset = (uint32_t)m_names.size();
    auto n = (uint16_t)name.size();
    // Doubling a 60 MB list for one more name would waste most of it.
    if (m_names.capacity() - m_names.size() < name.size() + 2) m_names.reserve(m_names.size() + m_names.size() / 32 + 65536);
    const char* len = (const char*)&n;
    m_names.insert(m_names.end(), len, len + 2);
    m_names.insert(m_names.end(), name.begin(), name.end());
    return offset;
}

void Store::put(uint32_t slot, const FileInfo& info, std::string_view name) {
    if (slot >= m_files.size()) m_files.resize((size_t)slot + 1 + slot / 64, File{});
    File& f = m_files[slot];
    bool was = f.flags & InUse;
    // The name usually stays the same when a file is only written to.
    uint32_t offset;
    if (was && at(f.name) == name) {
        offset = f.name;
    } else {
        if (was) m_wasted += at(f.name).size() + 2;
        offset = append(name);
    }
    if (!was) m_count++;
    bool ascii = std::none_of(name.begin(), name.end(), [](char c) { return (unsigned char)c >= 0x80; });
    f = File{info.parent, offset, (uint32_t)info.size, info.modified, info.created, info.seq,
             (uint8_t)std::min<uint64_t>(info.size >> 32, 255),
             (uint8_t)((info.flags & ~(Ascii | Linked)) | InUse | (ascii ? Ascii : 0) | (was ? f.flags & Linked : 0))};
}

void Store::addLink(uint32_t slot, uint32_t parent, std::string_view name) {
    if (!has(slot)) return;
    m_links.push_back({slot, parent, append(name)});
    m_files[slot].flags |= Linked;
}

void Store::remove(uint32_t slot) {
    if (!has(slot)) return;
    m_wasted += name(slot).size() + 2;
    bool linked = m_files[slot].flags & Linked;
    m_files[slot] = File{};
    m_count--;
    if (linked) std::erase_if(m_links, [&](const Link& l) { return l.slot == slot; });
}

std::string Store::climb(uint32_t parent, std::string_view name) const {
    std::string_view parts[256];
    int n = 0;
    parts[n++] = name;
    size_t total = name.size() + 1;
    for (uint32_t s = parent; s != Root; s = m_files[s].parent) {
        if (!has(s) || n == 256) return {};
        parts[n] = at(m_files[s].name);
        total += parts[n++].size() + 1;
    }
    std::string out;
    out.reserve(total);
    while (n) {
        out += '\\';
        out += parts[--n];
    }
    return out;
}

std::string Store::path(uint32_t s) const {
    if (s == Root) return "\\";
    return has(s) ? climb(m_files[s].parent, name(s)) : std::string{};
}
std::string Store::linkPath(const Link& l) const { return climb(l.parent, at(l.name)); }

size_t Store::bytes() const {
    return m_files.capacity() * sizeof(File) + m_names.capacity() + m_links.capacity() * sizeof(Link);
}

void Store::compact() {
    // The room first: if there is none, nothing has changed yet.
    std::vector<char> fresh;
    fresh.reserve(m_names.size() - std::min(m_wasted, m_names.size()) + 4096);
    std::vector<char> old = std::exchange(m_names, std::move(fresh));
    auto move = [&](uint32_t& offset) {
        uint16_t n;
        memcpy(&n, &old[offset], 2);
        offset = append({&old[offset] + 2, n});
    };
    for (File& f : m_files)
        if (f.flags & InUse) move(f.name);
    for (Link& l : m_links) move(l.name);
    m_wasted = 0;
    old = {};
    try {
        m_files.shrink_to_fit();
        m_links.shrink_to_fit();
        m_names.shrink_to_fit();
    } catch (const std::bad_alloc&) {
        // Only larger than it could be.
    }
}

bool Store::save(const std::wstring& file, uint64_t journalId, int64_t nextUsn) const {
    Header h{};
    memcpy(h.magic, kMagic, 8);
    h.version = kVersion;
    h.slots = slots();
    h.count = m_count;
    h.links = (uint32_t)m_links.size();
    h.names = m_names.size();
    h.journalId = journalId;
    h.nextUsn = nextUsn;
    uint64_t sum = mix(1469598103934665603ull, m_files.data(), m_files.size() * sizeof(File));
    sum = mix(sum, m_names.data(), m_names.size());
    h.checksum = mix(sum, m_links.data(), m_links.size() * sizeof(Link));

    // Written beside the old one and swapped in, so a power cut leaves one
    // whole file and never half of one.
    std::wstring temp = file + L".new";
    HANDLE f = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = transfer(f, &h, sizeof h, true) &&
              transfer(f, (void*)m_files.data(), m_files.size() * sizeof(File), true) &&
              transfer(f, (void*)m_names.data(), m_names.size(), true) &&
              transfer(f, (void*)m_links.data(), m_links.size() * sizeof(Link), true) && FlushFileBuffers(f);
    CloseHandle(f);
    if (ok) ok = MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(temp.c_str());
    return ok;
}

bool Store::load(const std::wstring& file, uint64_t& journalId, int64_t& nextUsn) {
    HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    Header h{};
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(f, &size) && transfer(f, &h, sizeof h, false) && !memcmp(h.magic, kMagic, 8) &&
              h.version == kVersion &&
              (uint64_t)size.QuadPart ==
                  sizeof h + (uint64_t)h.slots * sizeof(File) + h.names + (uint64_t)h.links * sizeof(Link);
    if (ok) {
        m_files.resize(h.slots);
        m_names.resize(h.names);
        m_links.resize(h.links);
        ok = transfer(f, m_files.data(), m_files.size() * sizeof(File), false) &&
             transfer(f, m_names.data(), m_names.size(), false) &&
             transfer(f, m_links.data(), m_links.size() * sizeof(Link), false);
        uint64_t sum = mix(1469598103934665603ull, m_files.data(), m_files.size() * sizeof(File));
        sum = mix(sum, m_names.data(), m_names.size());
        ok = ok && mix(sum, m_links.data(), m_links.size() * sizeof(Link)) == h.checksum;
    }
    CloseHandle(f);
    if (!ok) {
        reset(0);
        return false;
    }
    m_count = h.count;
    m_wasted = 0;
    for (const Link& l : m_links)
        if (has(l.slot)) m_files[l.slot].flags |= Linked;
    journalId = h.journalId;
    nextUsn = h.nextUsn;
    return true;
}

}  // namespace core
