#include "service/index.h"

#include <algorithm>
#include <ctime>
#include <iterator>

namespace service {
namespace {

constexpr DWORD Poll = 250;                      // How far behind a change the index can be.
constexpr ULONGLONG SaveEvery = 30 * 60 * 1000;  // The journal covers what a crash loses.
constexpr ULONGLONG CountEvery = 10 * 1000;

bool sameFolder(std::string_view a, std::string_view b) {
    return core::fold(a) == core::fold(b);
}

// The slot of "\\Users\\me", or 0. Compares each name level by level.
uint32_t locate(const core::Store& s, std::string_view path) {
    std::vector<std::string_view> parts;
    while (!path.empty()) {
        size_t cut = path.find('\\');
        if (auto p = path.substr(0, cut); !p.empty()) parts.push_back(p);
        if (cut == std::string_view::npos) break;
        path.remove_prefix(cut + 1);
    }
    if (parts.empty()) return core::Store::Root;
    for (uint32_t i = 24; i < s.slots(); i++) {
        if (!s.has(i) || !(s.flags(i) & core::Dir)) continue;
        uint32_t at = i;
        size_t n = parts.size();
        while (n && at != core::Store::Root && s.has(at) && s.name(at).size() == parts[n - 1].size() &&
               sameFolder(s.name(at), parts[n - 1])) {
            at = s.parent(at);
            n--;
        }
        if (!n && at == core::Store::Root) return i;
    }
    return 0;
}

}  // namespace

Index::Index(std::wstring folder, std::wstring letters) : m_folder(std::move(folder)), m_remembered(m_folder + L"\\remembered.dat") {
    m_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_off = GetFileAttributesW((m_folder + L"\\off").c_str()) != INVALID_FILE_ATTRIBUTES;
    if (m_off) m_remembered.keep(false);
    DWORD all = GetLogicalDrives();
    for (wchar_t c = L'A'; c <= L'Z'; c++) {
        wchar_t root[] = {c, L':', L'\\', 0}, system[32] = {};
        if (!(all >> (c - L'A') & 1) || (!letters.empty() && letters.find(c) == std::wstring::npos)) continue;
        // Only drives that are part of this PC. Phones and shares aren't read here.
        if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
        if (!GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, nullptr, system, 32) || _wcsicmp(system, L"NTFS")) continue;
        auto d = std::make_unique<Disk>();
        d->letter = c;
        m_disks.push_back(std::move(d));
    }
    for (auto& d : m_disks) d->thread = std::thread([this, p = d.get()] {
            // Out of memory for a moment is no reason to end: what was read stays,
            // and the drive's journal is followed again from the same place.
            for (;;) {
                try {
                    return run(*p);
                } catch (const std::exception&) {
                    if (!rest(5000)) return;
                }
            }
        });
}

Index::~Index() {
    SetEvent(m_stop);
    for (auto& d : m_disks)
        if (d->thread.joinable()) d->thread.join();
    CloseHandle(m_stop);
}

bool Index::rest(DWORD t) { return WaitForSingleObject(m_stop, t) == WAIT_TIMEOUT; }
std::wstring Index::file(const Disk& d) const { return m_folder + L"\\" + d.letter + L".idx"; }

bool Index::build(Disk& d) {
    d.state = protocol::State::Building;
    core::Store fresh;
    ntfs::Journal at;
    if (!d.volume.scan(fresh, at, [this] { return m_off || WaitForSingleObject(m_stop, 0) != WAIT_TIMEOUT; })) return false;
    // Searches keep using the old index until the new one is caught up.
    if (d.volume.follow(fresh, at) == ntfs::Follow::Failed) return false;
    std::unique_lock lock(d.lock);
    d.store = std::move(fresh);
    d.at = at;
    return true;
}

bool Index::keep(bool on) {
    const std::wstring mark = m_folder + L"\\off";
    if (on) {
        if (!DeleteFileW(mark.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) return false;
    } else {
        HANDLE f = CreateFileW(mark.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        CloseHandle(f);
    }
    m_off = !on;
    m_remembered.keep(on);
    return true;
}

void Index::run(Disk& d) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    do {
        if (!m_off) {
            follow(d);
            continue;
        }
        if (d.state != protocol::State::Off) {
            {
                std::unique_lock lock(d.lock);
                d.store = core::Store();
            }
            {
                std::lock_guard once(d.countLock);
                d.counts = {};
                d.countedAt = 0;
            }
            d.at = {};
            d.state = protocol::State::Off;
        }
        // Every time, in case it was in use a moment ago.
        DeleteFileW(file(d).c_str());
    } while (rest(300));
}

void Index::follow(Disk& d) {
    if (d.state == protocol::State::Off) d.state = protocol::State::Building;
    while (!d.volume.open(d.letter)) {
        d.state = protocol::State::Unavailable;
        if (!rest(10000) || m_off) return;
    }
    {
        // Only at the start: after a stumble the index in memory is newer.
        core::Store saved;
        uint64_t id = 0;
        int64_t usn = 0;
        if (d.state != protocol::State::Ready && saved.load(file(d), id, usn)) {
            ntfs::Journal at{id, 0, usn};
            auto f = d.volume.follow(saved, at);
            if (f == ntfs::Follow::Current || f == ntfs::Follow::Changed) {
                std::unique_lock lock(d.lock);
                d.store = std::move(saved);
                d.at = at;
                d.state = protocol::State::Ready;
            }
        }
    }
    bool dirty = false;
    ULONGLONG saved = GetTickCount64();
    auto save = [&] {
        // This thread is the only writer, so reading needs no lock.
        if (d.store.save(file(d), d.at.id, d.at.next)) dirty = false;
        saved = GetTickCount64();
    };
    std::vector<ntfs::Change> changes;
    int failures = 0;
    do {
        if (d.state != protocol::State::Ready) {
            if (!build(d)) {
                if (m_off) return;
                d.state = protocol::State::Unavailable;
                if (!rest(30000) || m_off) return;
                continue;
            }
            if (m_off) return;
            d.state = protocol::State::Ready;
            save();
        }
        ntfs::Journal next = d.at;
        auto f = d.volume.changes(next, changes);
        if (f == ntfs::Follow::Lost) {
            d.state = protocol::State::Building;  // Rescan. The old index still answers meanwhile.
            continue;
        }
        if (f == ntfs::Follow::Failed) {
            if (++failures >= 20) {
                d.state = protocol::State::Building;
                failures = 0;
            }
            continue;
        }
        failures = 0;
        if (f == ntfs::Follow::Changed) {
            {
                std::unique_lock lock(d.lock);
                ntfs::Volume::apply(d.store, changes);
                if (d.store.wantsCompact()) d.store.compact();
                d.at = next;
            }
            dirty = true;
            // More may be waiting: go on at once, but let searches in between.
            if (WaitForSingleObject(m_stop, 0) == WAIT_TIMEOUT) {
                ntfs::Journal end;
                if (d.volume.journal(end) && end.next - d.at.next > 65536) continue;
            }
        }
        if (dirty && GetTickCount64() - saved > SaveEvery) save();
    } while (rest(Poll) && !m_off);
    if (dirty && !m_off && d.state == protocol::State::Ready) save();
}

std::vector<protocol::Drive> Index::status() const {
    std::vector<protocol::Drive> out;
    for (auto& d : m_disks) {
        std::shared_lock lock(d->lock);
        protocol::Drive v;
        v.letter = (char)d->letter;
        v.state = d->state;
        v.files = d->store.count();
        v.percent = (uint8_t)(v.state == protocol::State::Ready ? 100 : std::min(d->volume.progress(), 99));
        out.push_back(v);
    }
    return out;
}

protocol::Answer Index::search(const protocol::Question& q, const std::atomic<bool>& cancel) const {
    protocol::Answer out;
    const auto now = (uint32_t)time(nullptr);
    auto query = core::parse(q.query, now);
    core::Options o;
    o.now = now;
    o.order = (core::Order)q.order;
    const uint32_t count = std::clamp(q.limit, 1u, protocol::kMaxHits), skip = std::min(q.skip, 500000u);
    o.limit = skip + count;
    o.hidden = q.hidden;
    o.skipNoise = q.skipNoise;
    o.cancel = &cancel;
    char only = 0;
    std::string_view below;
    if (q.under.size() >= 2 && q.under[1] == ':') {
        only = (char)(q.under[0] & ~0x20);
        below = std::string_view(q.under).substr(2);
    } else if (!q.under.empty()) {
        return out;
    }
    using Found = std::vector<std::pair<uint64_t, protocol::Hit>>;
    std::mutex merge;
    Found all;
    auto one = [&](const Disk* d, core::Options o) {
        Found mine;
        std::shared_lock lock(d->lock);
        bool partial = d->state != protocol::State::Ready;
        uint32_t total = 0;
        const core::Store& s = d->store;
        o.under = only ? locate(s, below) : 0;
        if (s.count() && (!only || o.under)) {
            auto r = core::search(s, query, o);
            total = r.total;
            partial |= r.cancelled;
            for (auto& h : r.hits) {
                protocol::Hit v;
                v.path = std::string(1, (char)d->letter) + ":" + (h.link < 0 ? s.path(h.slot) : s.linkPath(s.links()[h.link]));
                v.size = s.size(h.slot);
                v.modified = s.modified(h.slot);
                v.created = s.created(h.slot);
                v.flags = (s.flags(h.slot) & core::Dir ? protocol::Folder : 0) | (s.flags(h.slot) & core::Hidden ? protocol::HiddenFile : 0);
                v.rank = (uint8_t)h.rank;
                mine.emplace_back(h.score, std::move(v));
            }
        }
        lock.unlock();
        std::lock_guard guard(merge);
        out.total += total;
        out.partial |= partial;
        std::move(mine.begin(), mine.end(), std::back_inserter(all));
    };
    std::vector<std::thread> threads;
    threads.reserve(m_disks.size());
    for (auto& d : m_disks) {
        if (only && only != (char)d->letter) continue;
        if (!only && q.drives && !(q.drives >> (d->letter - L'A') & 1)) continue;
        threads.emplace_back([&, p = d.get()] {
            try {
                one(p, o);
            } catch (const std::exception&) {
                std::lock_guard guard(merge);
                out.partial = true;
            }
        });
    }
    for (auto& t : threads) t.join();
    if (q.phones && query.words.size() + query.globs.size() + query.exts.size() + query.kinds.size() + query.createdAfter.has_value())
        out.total += m_remembered.search(query, q.under, o.limit, all, q.drives, o.order, o.skipNoise);
    auto nameOf = [](const protocol::Hit& h) { return std::string_view(h.path).substr(h.path.rfind('\\') + 1); };
    std::stable_sort(all.begin(), all.end(), [&](auto& a, auto& b) {
        return o.order == core::Order::Name ? core::nameBefore(nameOf(a.second), nameOf(b.second)) : a.first < b.first;
    });
    for (size_t i = skip; i < all.size() && i < o.limit; i++) out.hits.push_back(std::move(all[i].second));
    return out;
}

void Index::counts(uint32_t (&out)[9]) const {
    std::fill(std::begin(out), std::end(out), 0u);
    for (auto& d : m_disks) {
        std::lock_guard once(d->countLock);
        if (!d->countedAt || GetTickCount64() - d->countedAt > CountEvery) {
            std::shared_lock lock(d->lock);
            d->counts = core::countKinds(d->store);
            d->countedAt = d->state == protocol::State::Ready ? GetTickCount64() : 0;
        }
        for (int i = 0; i < 9; i++) out[i] += d->counts.of[i];
    }
}

}  // namespace service
