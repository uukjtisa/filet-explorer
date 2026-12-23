#include "service/volume.h"


#include <algorithm>
#include <memory>
#include <unordered_map>

namespace ntfs {
namespace {

core::FileInfo infoOf(const Record& r, uint32_t parent) {
    core::FileInfo f;
    f.parent = parent;
    f.seq = r.seq;
    f.flags = r.flags | (r.dir ? core::Dir : 0);
    f.size = r.dir ? 0 : r.size.value_or(0);
    f.modified = r.modified;
    f.created = r.created;
    return f;
}

struct Release {
    void operator()(uint8_t* p) const { VirtualFree(p, 0, MEM_RELEASE); }
};

}  // namespace

Volume::~Volume() {
    if (m_volume != INVALID_HANDLE_VALUE) CloseHandle(m_volume);
}

bool Volume::open(wchar_t letter) {
    m_letter = letter;
    wchar_t path[] = L"\\\\.\\X:";
    path[4] = letter;
    m_volume = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    DWORD n;
    if (m_volume == INVALID_HANDLE_VALUE || !DeviceIoControl(m_volume, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0,
                                                             &m_info, sizeof m_info, &n, nullptr)) {
        m_error = GetLastError();
        return false;
    }
    m_record.resize(sizeof(NTFS_FILE_RECORD_OUTPUT_BUFFER) + m_info.BytesPerFileRecordSegment);
    return true;
}

bool Volume::journal(Journal& out) {
    USN_JOURNAL_DATA_V0 j;
    DWORD n;
    if (!DeviceIoControl(m_volume, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &j, sizeof j, &n, nullptr)) {
        m_error = GetLastError();
        return false;
    }
    out = {j.UsnJournalID, j.FirstUsn, j.NextUsn};
    return true;
}

bool Volume::extents(std::vector<std::pair<int64_t, int64_t>>& out) {
    wchar_t path[] = L"\\\\.\\X:\\$MFT";
    path[4] = m_letter;
    HANDLE f = CreateFileW(path, FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        m_error = GetLastError();
        return false;
    }
    STARTING_VCN_INPUT_BUFFER from{};
    alignas(8) uint8_t buffer[16384];
    bool ok = false;
    for (;;) {
        DWORD n = 0;
        BOOL done = DeviceIoControl(f, FSCTL_GET_RETRIEVAL_POINTERS, &from, sizeof from, buffer, sizeof buffer, &n, nullptr);
        DWORD error = done ? 0 : GetLastError();
        if (error && error != ERROR_MORE_DATA) {
            m_error = error;
            break;
        }
        auto* p = (RETRIEVAL_POINTERS_BUFFER*)buffer;
        int64_t vcn = p->StartingVcn.QuadPart;
        for (DWORD i = 0; i < p->ExtentCount; i++) {
            out.push_back({p->Extents[i].Lcn.QuadPart, p->Extents[i].NextVcn.QuadPart - vcn});
            vcn = p->Extents[i].NextVcn.QuadPart;
        }
        if (!error) {
            ok = true;
            break;
        }
        from.StartingVcn.QuadPart = vcn;
    }
    CloseHandle(f);
    return ok;
}

bool Volume::scan(core::Store& store, Journal& resume, const std::function<bool()>& enough) {
    // The journal's position is taken before the scan, and a little earlier:
    // the disk can be some seconds behind what NTFS holds in memory, and
    // following the journal from there corrects what the scan read too soon.
    Journal j;
    if (!journal(j)) return false;
    constexpr int64_t Lookback = 16 << 20;
    // The journal can only be read from the start of a record, and every 4 KB
    // page of it begins with one.
    resume = {j.id, j.first, std::max(j.first, (j.next - Lookback) & ~int64_t(4095))};

    std::vector<std::pair<int64_t, int64_t>> runs;
    if (!extents(runs)) return false;
    const size_t each = m_info.BytesPerFileRecordSegment, cluster = m_info.BytesPerCluster;
    const uint64_t valid = (uint64_t)m_info.MftValidDataLength.QuadPart / each;
    store.reset((uint32_t)std::min<uint64_t>(valid + valid / 32 + 1024, UINT32_MAX));

    constexpr size_t Chunk = 4 << 20;
    std::unique_ptr<uint8_t, Release> buffer((uint8_t*)VirtualAlloc(nullptr, Chunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!buffer) return false;

    std::unordered_map<uint32_t, Record> nameless;  // Files whose name is in another record.
    std::vector<std::pair<uint32_t, Record>> parts;
    uint64_t slot = 0;
    for (auto [lcn, clusters] : runs) {
        uint64_t left = (uint64_t)clusters * cluster, offset = (uint64_t)lcn * cluster;
        while (left && slot < valid) {
            if (enough && enough()) return false;
            DWORD want = (DWORD)std::min<uint64_t>(left, Chunk), got = 0;
            LARGE_INTEGER where;
            where.QuadPart = (LONGLONG)offset;
            if (!SetFilePointerEx(m_volume, where, nullptr, FILE_BEGIN) ||
                !ReadFile(m_volume, buffer.get(), want, &got, nullptr) || got != want) {
                m_error = GetLastError();
                return false;
            }
            for (size_t at = 0; at + each <= got && slot < valid; at += each, slot++) {
                auto r = parseRecord(buffer.get() + at, each, 512, true);
                if (!r) continue;
                auto s = (uint32_t)slot;
                if (r->base) {
                    if (!r->names.empty() || r->size) parts.push_back({r->base, std::move(*r)});
                } else if (r->names.empty()) {
                    nameless.emplace(s, std::move(*r));
                } else {
                    store.put(s, infoOf(*r, r->names[0].parent), r->names[0].text);
                    for (size_t i = 1; i < r->names.size(); i++) store.addLink(s, r->names[i].parent, r->names[i].text);
                }
            }
            left -= want;
            offset += want;
            m_progress = (int)(slot * 100 / std::max<uint64_t>(valid, 1));
        }
    }
    for (auto& [base, part] : parts) {
        size_t i = 0;
        if (auto it = nameless.find(base); it != nameless.end()) {
            if (part.size) it->second.size = part.size;
            if (part.names.empty()) continue;
            store.put(base, infoOf(it->second, part.names[0].parent), part.names[0].text);
            nameless.erase(it);
            i = 1;
        } else if (!store.has(base)) {
            continue;
        } else if (part.size && !(store.flags(base) & core::Dir)) {
            core::FileInfo f{store.parent(base), store.seq(base), store.flags(base), *part.size,
                             store.modified(base), store.created(base)};
            store.put(base, f, std::string(store.name(base)));
        }
        for (; i < part.names.size(); i++) store.addLink(base, part.names[i].parent, part.names[i].text);
    }
    store.compact();
    return true;
}

Volume::Read Volume::readRecord(uint32_t slot, Record& out) {
    NTFS_FILE_RECORD_INPUT_BUFFER in{};
    in.FileReferenceNumber.QuadPart = slot;
    auto* o = (NTFS_FILE_RECORD_OUTPUT_BUFFER*)m_record.data();
    DWORD n;
    if (!DeviceIoControl(m_volume, FSCTL_GET_NTFS_FILE_RECORD, &in, sizeof in, o, (DWORD)m_record.size(), &n, nullptr)) {
        m_error = GetLastError();
        return Read::Failed;
    }
    // For a free slot NTFS answers with the nearest used one below it.
    if (slotOf((uint64_t)o->FileReferenceNumber.QuadPart) != slot) return Read::Gone;
    auto r = parseRecord(o->FileRecordBuffer, o->FileRecordLength, 512, false);
    if (!r) return Read::Gone;
    out = std::move(*r);
    return Read::Ok;
}

Follow Volume::changes(Journal& at, std::vector<Change>& out) {
    out.clear();
    Journal now;
    if (!journal(now)) return m_error == ERROR_JOURNAL_NOT_ACTIVE ? Follow::Lost : Follow::Failed;
    if (now.id != at.id || at.next < now.first || at.next > now.next) return Follow::Lost;
    if (at.next == now.next) return Follow::Current;

    m_journal.resize(256 << 10);
    READ_USN_JOURNAL_DATA_V0 in{};
    in.StartUsn = at.next;
    in.ReasonMask = 0xFFFFFFFF;
    in.UsnJournalID = at.id;
    DWORD n = 0;
    if (!DeviceIoControl(m_volume, FSCTL_READ_USN_JOURNAL, &in, sizeof in, m_journal.data(), (DWORD)m_journal.size(), &n, nullptr)) {
        m_error = GetLastError();
        return m_error == ERROR_JOURNAL_ENTRY_DELETED ? Follow::Lost : Follow::Failed;
    }
    if (n < sizeof(USN)) return Follow::Failed;
    std::vector<uint32_t> slots;
    for (DWORD i = sizeof(USN); i + sizeof(USN_RECORD_V2) <= n;) {
        auto* r = (const USN_RECORD_V2*)(m_journal.data() + i);
        if (!r->RecordLength) break;
        if (r->MajorVersion == 2 && slotOf(r->FileReferenceNumber) >= 24) slots.push_back(slotOf(r->FileReferenceNumber));
        i += r->RecordLength;
    }
    std::sort(slots.begin(), slots.end());
    slots.erase(std::unique(slots.begin(), slots.end()), slots.end());

    for (uint32_t slot : slots) {
        Change c{slot, std::nullopt};
        Record r;
        Read got = readRecord(slot, r);
        if (got == Read::Failed) return Follow::Failed;  // Not knowing is not the same as gone.
        if (got == Read::Ok && !r.base) {
            for (uint32_t other : r.others) {
                Record part;
                if (other == slot || readRecord(other, part) != Read::Ok || part.base != slot) continue;
                for (auto& name : part.names) r.names.push_back(std::move(name));
                if (part.size) r.size = part.size;
            }
            c.record = std::move(r);
        }
        out.push_back(std::move(c));
    }
    USN next = *(const USN*)m_journal.data();
    if (next <= at.next) return Follow::Failed;
    at.next = next;
    at.first = now.first;
    return Follow::Changed;
}

void Volume::apply(core::Store& store, const std::vector<Change>& changes) {
    for (auto& [slot, record] : changes) {
        if (!record) {
            store.remove(slot);
            continue;
        }
        const Record& r = *record;
        if (r.names.empty()) {
            // Its names are somewhere this doesn't read. Keep the one we know.
            if (!store.has(slot)) continue;
            core::FileInfo f = infoOf(r, store.parent(slot));
            if (!r.size) f.size = store.size(slot);
            store.put(slot, f, std::string(store.name(slot)));
            continue;
        }
        if (store.has(slot) && store.flags(slot) & core::Linked) store.remove(slot);
        store.put(slot, infoOf(r, r.names[0].parent), r.names[0].text);
        for (size_t i = 1; i < r.names.size(); i++) store.addLink(slot, r.names[i].parent, r.names[i].text);
    }
}

Follow Volume::follow(core::Store& store, Journal& at) {
    std::vector<Change> list;
    Follow result = Follow::Current;
    for (;;) {
        Follow f = changes(at, list);
        if (f != Follow::Changed) return f == Follow::Current ? result : f;
        apply(store, list);
        if (store.wantsCompact()) store.compact();
        result = Follow::Changed;
    }
}

}  // namespace ntfs
