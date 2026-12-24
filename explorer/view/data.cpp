#include "explorer/view/data.h"

#include <atomic>
#include <map>
#include <set>
#include <functional>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <sddl.h>
#include <shellapi.h>
#include <winrt/base.h>

#include <algorithm>
#include <unordered_map>

#include "core/search.h"
#include "explorer/view/settings.h"
#include "explorer/view/sources.h"
#include "protocol/client.h"

namespace view {

uint32_t unixTime(FILETIME f) {
    uint64_t t = (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime;
    return t < 116444736000000000ull ? 0 : (uint32_t)((t - 116444736000000000ull) / 10000000);
}

Row rowOf(std::wstring path, bool dir, uint64_t size, uint32_t when) {
    Row r;
    size_t cut = path.rfind(L'\\');
    r.name = cut == std::wstring::npos || cut + 1 == path.size() ? path : path.substr(cut + 1);
    r.folder = cut == std::wstring::npos ? L"" : path.substr(0, cut);
    if (r.folder.size() == 2) r.folder += L'\\';
    r.dir = dir;
    r.size = size;
    r.when = when;
    r.kind = (int)core::kindOf(narrow(r.name), dir);
    r.path = std::move(path);
    return r;
}

namespace {
std::wstring userSid() {
    HANDLE token = nullptr;
    BYTE room[256];
    DWORD n = 0;
    PWSTR text = nullptr;
    std::wstring out;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return out;
    if (GetTokenInformation(token, TokenUser, room, sizeof room, &n) && ConvertSidToStringSidW(((TOKEN_USER*)room)->User.Sid, &text)) out = text;
    LocalFree(text);
    CloseHandle(token);
    return out;
}
std::vector<std::wstring> bins() {
    std::vector<std::wstring> out;
#ifdef FEX_TEST  // A made-up bin.
    wchar_t made[MAX_PATH];
    if (GetEnvironmentVariableW(L"FEX_BIN", made, MAX_PATH)) return {made};
#endif
    static const std::wstring sid = userSid();
    for (wchar_t c = L'A'; c <= L'Z'; c++) {
        const wchar_t root[] = {c, L':', L'\\', 0};
        if (UINT t = GetDriveTypeW(root); t == DRIVE_FIXED || t == DRIVE_REMOVABLE) out.push_back(std::wstring(root) + L"$Recycle.Bin\\" + sid);
    }
    return out;
}
uint64_t changedAt(const std::vector<std::wstring>& folders) {
    uint64_t sum = 0;
    for (auto& f : folders) {
        WIN32_FILE_ATTRIBUTE_DATA a{};
        GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &a);
        sum = sum * 31 + ((uint64_t(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime);
    }
    return sum;
}
// Beside each deleted file, $R and some letters, lies one named $I that says
// what it was called, how big it was and when it was deleted. False when it can't
// be read.
bool readInfo(const std::wstring& info, std::wstring& was, uint64_t& size, uint32_t& when) {
    HANDLE i = CreateFileW(info.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (i == INVALID_HANDLE_VALUE) return false;
    char near_[2048];
    std::vector<char> far_;
    char* b = near_;
    DWORD n = 0, more = 0;
    ReadFile(i, near_, sizeof near_, &n, nullptr);
    if (n == sizeof near_) {  // A very long path.
        far_.assign(near_, near_ + n);
        far_.resize(28 + 65536);
        ReadFile(i, far_.data() + n, (DWORD)far_.size() - n, &more, nullptr);
        b = far_.data(), n += more;
    }
    CloseHandle(i);
    if (n < 28) return false;
    uint64_t version = 0, at = 0;
    memcpy(&version, b, 8), memcpy(&size, b + 8, 8), memcpy(&at, b + 16, 8);
    const size_t from = version == 2 ? 28 : 24;
    was.assign((n - from) / 2, 0);
    memcpy(was.data(), b + from, was.size() * 2);
    was.resize(wcslen(was.c_str()));
    when = (uint32_t)(at / 10000000ull - 11644473600ull);
    return !was.empty();
}

// What is in the bin, for every page of this process. What a file was called
// never changes, so each is read once.
struct Bin {
    std::mutex lock;
    std::unordered_map<std::wstring, std::pair<uint64_t, Row>> known;  // By the $I file, and when that was written.
    std::shared_ptr<const std::vector<Row>> rows;                      // The last full list.
    uint64_t stamp = 0;                                                // changedAt() then.
};
Bin& theBin() {
    static Bin* bin = new Bin;  // Explorer may end while a thread still reads.
    return *bin;
}
// `first` gets the newest ones when reading them all takes longer.
std::shared_ptr<const std::vector<Row>> inBins(const std::vector<std::wstring>& folders, const std::function<void(const std::vector<Row>&)>& first = {}) {
    Bin& bin = theBin();
    std::lock_guard g(bin.lock);
    const uint64_t stamp = changedAt(folders);
    if (bin.rows && stamp == bin.stamp) return bin.rows;
    struct Entry {
        std::wstring info, path;
        uint64_t written;
        bool dir, fine;
        Row row;
    };
    std::vector<Entry> all;
    for (auto& folder : folders) {
        // One pass over the folder tells which $I still has its $R. Windows leaves
        // many behind that have none.
        std::unordered_map<std::wstring, bool> kept;
        const size_t before = all.size();
        WIN32_FIND_DATAW f;
        HANDLE h = FindFirstFileExW((folder + L"\\$*").c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            const std::wstring tail = f.cFileName[0] && f.cFileName[1] ? f.cFileName + 2 : L"";
            if (tail.empty()) continue;
            if (towupper(f.cFileName[1]) == L'R') kept[tail] = (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (towupper(f.cFileName[1]) == L'I')
                all.push_back({folder + L"\\" + f.cFileName, tail, (uint64_t(f.ftLastWriteTime.dwHighDateTime) << 32) | f.ftLastWriteTime.dwLowDateTime, false, false, {}});
        } while (FindNextFileW(h, &f));
        FindClose(h);
        for (size_t i = before; i < all.size(); i++) {
            auto it = kept.find(all[i].path);
            all[i].fine = it != kept.end();
            if (all[i].fine) all[i].dir = it->second, all[i].path = folder + L"\\$R" + all[i].path;
        }
        std::erase_if(all, [](const Entry& e) { return !e.fine; });
    }
    std::sort(all.begin(), all.end(), [](const Entry& a, const Entry& b) { return a.written > b.written; });
    std::vector<Entry*> unread;
    for (auto& e : all) {
        auto it = bin.known.find(e.info);
        if (it != bin.known.end() && it->second.first == e.written) e.row = it->second.second;
        else e.fine = false, unread.push_back(&e);
    }
    auto read = [&](size_t from, size_t to) {
        std::atomic<size_t> next = from;
        auto work = [&] {
            for (size_t i; (i = next++) < to;) {
                Entry& e = *unread[i];
                std::wstring was;
                uint64_t size = 0;
                uint32_t when = 0;
                if (!readInfo(e.info, was, size, when)) continue;
                e.row = rowOf(std::move(was), e.dir, size, when);
                e.row.path = e.path;
                e.fine = true;
            }
        };
        std::vector<std::thread> others;
        for (size_t i = 1; i < std::min<size_t>(6, (to - from) / 24 + 1); i++) others.emplace_back(work);
        work();
        for (auto& t : others) t.join();
    };
    auto list = [&] {
        std::vector<Row> out;
        out.reserve(all.size());
        for (auto& e : all)
            if (e.fine) out.push_back(e.row);
        return out;
    };
    constexpr size_t Soon = 200;
    const size_t begin = first && unread.size() > 2 * Soon ? Soon : 0;
    if (begin) read(0, begin), first(list());
    read(begin, unread.size());
    bin.known.clear();
    for (auto& e : all)
        if (e.fine) bin.known[e.info] = {e.written, e.row};
    bin.rows = std::make_shared<const std::vector<Row>>(list());
    bin.stamp = stamp;
    return bin.rows;
}
// The last list, when there is one, without waiting for anything.
std::shared_ptr<const std::vector<Row>> lastBin() {
    Bin& bin = theBin();
    std::unique_lock g(bin.lock, std::try_to_lock);
    return g ? bin.rows : nullptr;
}
std::wstring lower(std::wstring s) {
    CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}
}  // namespace

// The part of the bin that was asked for, in its order.
static Found fromBin(const Ask& ask, const std::vector<Row>& all) {
    const std::wstring text = lower(ask.query.substr(4));
    Found f;
    f.query = ask.query;
    f.key = ask.key;
    f.answered = f.checked = true;
    for (auto& r : all) {
        if (ask.drives && !(ask.drives >> (towupper(r.path[0]) - L'A') & 1)) continue;
        const int kind = r.dir ? 8 : r.kind >= 1 && r.kind <= 5 ? r.kind : 9;
        if (ask.kind && ask.kind != kind) continue;
        if (!text.empty() && lower(r.folder + L"\\" + r.name).find(text) == std::wstring::npos) continue;
        f.rows.push_back(r);
        f.bytes += r.size;
    }
    std::stable_sort(f.rows.begin(), f.rows.end(), [&](const Row& a, const Row& b) {
        if (ask.order == protocol::Order::Name) return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0;
        return ask.order == protocol::Order::Largest ? a.size > b.size : a.when > b.when;
    });
    f.total = (uint32_t)f.rows.size();
    return f;
}

namespace {

// What was opened, from the shortcuts Windows keeps. Reads only the shortcuts,
// never the files, so one on a phone that's away costs nothing.
// Reading one takes milliseconds, so each is read once and kept until Windows
// writes it again.
struct Opened {
    uint32_t when = 0;
    bool usable = false;
    std::wstring path;
    DWORD attributes = 0;
    uint64_t size = 0;
};
Opened readLink(const std::wstring& file, uint32_t when) {
    static std::mutex& lock = *new std::mutex;
    static auto& known = *new std::map<std::wstring, Opened>;
    {
        std::lock_guard g(lock);
        if (auto it = known.find(file); it != known.end() && it->second.when == when) return it->second;
    }
    Opened o{when};
    winrt::com_ptr<IShellLinkW> link;
    wchar_t path[1024];
    WIN32_FIND_DATAW about{};
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.put())))) return o;
    if (SUCCEEDED(link.as<IPersistFile>()->Load(file.c_str(), STGM_READ)) && link->GetPath(path, 1024, &about, SLGP_RAWPATH) == S_OK && path[0] && !PathIsRootW(path))
        o.usable = true, o.path = path, o.attributes = about.dwFileAttributes, o.size = (uint64_t(about.nFileSizeHigh) << 32) | about.nFileSizeLow;
    std::lock_guard g(lock);
    return known[file] = o;
}
// `sofar` is shown the list while it grows, and ends the reading with false.
std::vector<Row> recent(size_t limit, const std::wstring& only, const std::function<bool(const std::vector<Row>&)>& sofar = {}) {
    auto told = GetTickCount64();
    std::vector<Row> out;
    PWSTR folder = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Recent, 0, nullptr, &folder))) return out;
    std::wstring dir = folder;
    CoTaskMemFree(folder);
    std::vector<std::pair<uint32_t, std::wstring>> links;
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((dir + L"\\*.lnk").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) return out;
    do links.emplace_back(unixTime(f.ftLastWriteTime), dir + L"\\" + f.cFileName);
    while (FindNextFileW(h, &f));
    FindClose(h);
    std::sort(links.rbegin(), links.rend());
    for (auto& [when, file] : links) {
        if (out.size() >= limit) break;
        if (sofar && (out.size() == 12 || GetTickCount64() - told > 60)) {
            if (!sofar(out)) break;
            told = GetTickCount64();
        }
        const Opened o = readLink(file, when);
        if (!o.usable) continue;
        const wchar_t* path = o.path.c_str();
        if (std::any_of(out.begin(), out.end(), [&](auto& r) { return !_wcsicmp(r.path.c_str(), path); })) continue;
        if (!only.empty()) {
            std::wstring_view p = path;
            bool isDir = o.attributes & FILE_ATTRIBUTE_DIRECTORY;
            auto name = narrow(p.substr(p.rfind(L'\\') + 1));
            if (core::test(core::parse("* only:" + narrow(only), 0), {name, isDir}) == core::Rank::None || (isDir && only != L"folders")) continue;
        }
        // Gone is only believed for this PC's own drives.
        wchar_t root[] = {path[0], L':', L'\\', 0};
        if (path[1] == L':' && GetDriveTypeW(root) == DRIVE_FIXED && GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES &&
            (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND))
            continue;
        out.push_back(rowOf(path, o.attributes & FILE_ATTRIBUTE_DIRECTORY, o.size, when));
    }
    return out;
}

}  // namespace

// The list of drives, shared with the threads that fill it in. A phone that
// doesn't answer may hold its thread long after the page is gone.
struct Data::Shared {
    std::mutex lock;
    Data* owner;
    uint64_t round = 0;
    std::vector<Place> list;
    std::vector<HBITMAP> icons;
    ~Shared() {
        for (HBITMAP b : icons) DeleteObject(b);
    }
    void publish() {  // With the lock held.
        if (!owner) return;
        {
            std::lock_guard g(owner->m_lock);
            owner->m_places = std::make_shared<const std::vector<Place>>(list);
        }
        {
            std::lock_guard g(last().lock);
            last().places = owner->m_places;
            last().shared = owner->m_shared;
        }
        owner->m_changed();
    }
};

std::wstring wide(std::string_view s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
std::string narrow(std::wstring_view s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string o(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n, nullptr, nullptr);
    return o;
}

// The home page's lists as they last were, for a new window to begin with. They
// are put right a moment later. Each window is a program of its own, so this
// has to be a file.
std::wstring homeFile() {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) s = std::wstring(p) + L"\\Filet-Explorer";
    CoTaskMemFree(p);
    if (s.empty()) return s;
    CreateDirectoryW(s.c_str(), nullptr);
    return s + L"\\home.txt";
}
void keepHome(const Home& h) {
    static std::mutex& lock = *new std::mutex;
    static std::string& was = *new std::string;
    static ULONGLONG at = 0;
    std::string t = "home 1\n";
    for (auto* list : {&h.fresh, &h.opened})
        for (auto& r : *list)
            t += std::string(list == &h.fresh ? "n" : "o") + "\t" + std::to_string(r.size) + "\t" + std::to_string(r.when) + "\t" + (r.dir ? "1" : "0") + "\t" + narrow(r.path) + "\n";
    std::lock_guard g(lock);
    if (t == was || (at && GetTickCount64() - at < 5000)) return;
    const std::wstring name = homeFile(), aside = name + std::to_wstring(GetCurrentProcessId());
    if (name.empty()) return;
    HANDLE f = CreateFileW(aside.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NOT_CONTENT_INDEXED, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD n = 0;
    bool ok = WriteFile(f, t.data(), (DWORD)t.size(), &n, nullptr) && n == t.size();
    CloseHandle(f);
    if (ok && MoveFileExW(aside.c_str(), name.c_str(), MOVEFILE_REPLACE_EXISTING)) was = t, at = GetTickCount64();
    else DeleteFileW(aside.c_str());
}
std::shared_ptr<const Home> keptHome() {
    HANDLE f = CreateFileW(homeFile().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return nullptr;
    std::string t(std::min<DWORD>(GetFileSize(f, nullptr), 1 << 16), 0);
    DWORD n = 0;
    ReadFile(f, t.data(), (DWORD)t.size(), &n, nullptr);
    CloseHandle(f);
    t.resize(n);
    if (!t.starts_with("home 1\n")) return nullptr;
    auto h = std::make_shared<Home>();
    for (size_t at = 7; at < t.size();) {
        size_t end = t.find('\n', at);
        if (end == std::string::npos) break;
        std::string l = t.substr(at, end - at);
        at = end + 1;
        char list = 0;
        unsigned long long size = 0;
        unsigned when = 0;
        int dir = 0, used = 0;
        if (sscanf_s(l.c_str(), "%c\t%llu\t%u\t%d\t%n", &list, 1, &size, &when, &dir, &used) < 4 || !used || used >= (int)l.size()) continue;
        (list == 'n' ? h->fresh : h->opened).push_back(rowOf(wide(l.substr(used)), dir != 0, size, when));
    }
    return h->fresh.empty() && h->opened.empty() ? nullptr : h;
}

// Never destroyed, since threads may still use it while Explorer exits.
Data::Last& Data::last() {
    static Last& l = *new Last;
    return l;
}

Data::Data(std::function<void()> changed, std::function<bool()> watched) : m_changed(std::move(changed)), m_watched(std::move(watched)), m_shared(std::make_shared<Shared>()) {
    m_shared->owner = this;
    {
        std::lock_guard g(last().lock);
        m_borrowed = last().shared;
        m_places = last().places;
        m_home = last().home;
        m_status = last().status;
    }
    if (!m_home) m_home = keptHome();
    m_homeThread = std::thread([this] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        loadPlaces();
        DWORD drives = GetLogicalDrives();
        bool asked = false;
        for (int turn = 0;; turn++) {
            if (!turn || std::exchange(asked, false) || m_watched()) {
                loadHome();
                if (!turn) loadSoon();
                if (!turn) recent(200, {}, [&](auto&) { std::lock_guard g(m_lock); return !m_stop; });  // For "See all".
                if (DWORD now = GetLogicalDrives(); now != drives) drives = now, loadPlaces();  // Plugged in or taken out.
                else if (turn % 3 == 2) loadSizes();
            }
            std::unique_lock g(m_lock);
            m_wake.wait_for(g, std::chrono::seconds(1), [&] { return m_stop || m_again; });
            if (m_stop) break;
            if (std::exchange(m_again, false)) {
                g.unlock();
                asked = true;
                loadPlaces();
            }
        }
        winrt::uninit_apartment();
    });
    m_searchThread = std::thread([this] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        searching();
        winrt::uninit_apartment();
    });
}

Data::~Data() {
    {
        std::lock_guard s(m_shared->lock);
        m_shared->owner = nullptr;
    }
    {
        std::lock_guard g(m_lock);
        m_stop = true;
    }
    m_wake.notify_all();
    m_homeThread.join();
    m_searchThread.join();
}

void Data::refresh() {
    std::lock_guard g(m_lock);
    m_again = true;
    m_wake.notify_all();
}

void Data::only(const std::wstring& what) {
    {
        std::lock_guard g(m_lock);
        if (m_only == what) return;
        m_only = what;
        m_home = nullptr;
        m_openedAt = 0;
    }
    refresh();
}

void Data::loadPlaces() {
    winrt::com_ptr<IShellItem> pc;
    winrt::com_ptr<IEnumShellItems> each;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_ComputerFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(pc.put()))) ||
        FAILED(pc->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(each.put()))))
        return;
    std::vector<Place> list;
    std::vector<HBITMAP> icons;
    winrt::com_ptr<IShellItem> item;
    while (each->Next(1, item.put(), nullptr) == S_OK) {
        auto one = std::exchange(item, nullptr);
        Place p;
        PWSTR text = nullptr;
        if (FAILED(one->GetDisplayName(SIGDN_NORMALDISPLAY, &text))) continue;
        p.name = text;
        CoTaskMemFree(text);
        if (FAILED(one->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &text))) continue;
        p.path = text;
        CoTaskMemFree(text);
        bool drive = p.path.size() == 3 && p.path[1] == L':';
        // Windows lists Documents, Music and so on here too, but hides them.
        if (!drive) {
            SFGAOF a = 0;
            one->GetAttributes(SFGAO_FILESYSTEM, &a);
            if (a & SFGAO_FILESYSTEM) continue;
        }
        p.network = drive && GetDriveTypeW(p.path.c_str()) == DRIVE_REMOTE;
        p.asking = drive;
        if (auto image = one.try_as<IShellItemImageFactory>())
            image->GetImage({48, 48}, SIIGBF_ICONONLY, &p.icon);
        if (p.icon) icons.push_back(p.icon);
        list.push_back(std::move(p));
    }
    uint64_t round;
    {
        std::lock_guard g(m_shared->lock);
        round = ++m_shared->round;
        for (auto& p : list)  // Keep the last known size while asking again.
            for (auto& old : m_shared->list)
                if (old.path == p.path && old.sized) p.sized = true, p.total = old.total, p.free = old.free, p.system = old.system;
        m_shared->icons.insert(m_shared->icons.end(), icons.begin(), icons.end());
        m_shared->list = list;
        m_shared->publish();
    }
    // Each drive on a thread of its own, so a phone that's away holds up nothing.
    for (auto& p : list) {
        if (!p.asking) continue;
        std::thread([shared = m_shared, path = p.path, round] {
            ULARGE_INTEGER free{}, total{};
            wchar_t system[32] = {};
            DWORD old;
            SetThreadErrorMode(SEM_FAILCRITICALERRORS, &old);
            bool ok = GetDiskFreeSpaceExW(path.c_str(), &free, &total, nullptr);
            if (ok) GetVolumeInformationW(path.c_str(), nullptr, 0, nullptr, nullptr, nullptr, system, 32);
            std::lock_guard g(shared->lock);
            if (shared->round != round) return;
            for (auto& q : shared->list) {
                if (q.path != path) continue;
                q.asking = false;
                q.away = !ok;
                if (ok) q.sized = true, q.total = total.QuadPart, q.free = free.QuadPart, q.system = system;
            }
            shared->publish();
        }).detach();
    }
}

// The free space of this PC's own drives. Phones aren't asked again and again.
void Data::loadSizes() {
    std::vector<std::wstring> paths;
    {
        std::lock_guard g(m_shared->lock);
        for (auto& p : m_shared->list)
            if (p.sized && !p.network) paths.push_back(p.path);
    }
    bool changed = false;
    for (auto& path : paths) {
        ULARGE_INTEGER free{}, total{};
        if (!GetDiskFreeSpaceExW(path.c_str(), &free, &total, nullptr)) continue;
        std::lock_guard g(m_shared->lock);
        for (auto& p : m_shared->list)
            if (p.path == path && (p.free != free.QuadPart || p.total != total.QuadPart)) p.free = free.QuadPart, p.total = total.QuadPart, changed = true;
    }
    if (!changed) return;
    std::lock_guard g(m_shared->lock);
    m_shared->publish();
}

void Data::loadSoon() {
    protocol::Client client;
    auto rows = std::make_shared<std::vector<Row>>();
    for (auto* kind : {"type:image", "type:video"}) {
        protocol::Question q;
        q.query = kind;
        q.order = protocol::Order::NewestCreated;
        q.skipNoise = true;
        q.limit = 30;
        protocol::Answer a;
        if (!client.search(q, a)) return;
        for (auto& hit : a.hits) rows->push_back(rowOf(wide(hit.path), false, hit.size, hit.created));
    }
    {
        std::lock_guard g(m_lock);
        m_soon = std::move(rows);
    }
    m_changed();
}

// A phone doesn't say when a file came, only when it was last changed.
static uint32_t born(const protocol::Hit& h) { return h.created ? h.created : h.modified; }

// The letters of phones and other network drives, bit 0 being A:.
static uint32_t networkDrives() {
    uint32_t out = 0;
    for (DWORD all = GetLogicalDrives(), i = 0; i < 26; i++) {
        const wchar_t root[] = {wchar_t(L'A' + i), L':', L'\\', 0};
        if ((all >> i & 1 && GetDriveTypeW(root) == DRIVE_REMOTE) || crawl::offline(root[0])) out |= 1u << i;
    }
    return out;
}

void Data::loadHome() {
    auto h = std::make_shared<Home>();
    std::wstring only;
    {
        std::lock_guard g(m_lock);
        only = m_only;
    }
    const std::string limit = only.empty() ? "" : " only:" + narrow(only);
    protocol::Client client;
    Status s;
    s.known = true;
    s.networkAt = GetTickCount64();
    s.network = crawl::drives();
    s.paused = crawl::paused();
    // Looked for now and then, since that means going through all programs.
    if (!m_toolAt || GetTickCount64() - m_toolAt > 4000) m_tool = crawl::tool(), m_toolAt = GetTickCount64();
    s.tool = m_tool;
    std::vector<protocol::Drive> drives;
    if (client.status(drives)) {
        s.running = true;
        s.ready = !drives.empty();
        s.off = std::any_of(drives.begin(), drives.end(), [](auto& d) { return d.state == protocol::State::Off; });
        s.percent = 100;
        for (auto& d : drives) {
            s.files += d.files;
            if (d.state != protocol::State::Ready) s.ready = false;
            s.percent = std::min<int>(s.percent, d.percent);
        }
        protocol::Question q;
        q.query = "new:7d" + limit;
        q.phones = settings::get(settings::InNew) != 0;
        if (q.phones) q.drives = GetLogicalDrives() | networkDrives();
        q.order = protocol::Order::NewestCreated;
        q.skipNoise = true;
        q.limit = 8;
        protocol::Answer a;
        if (client.search(q, a))
            for (auto& hit : a.hits) h->fresh.push_back(rowOf(wide(hit.path), false, hit.size, born(hit)));
        uint32_t kinds = 0;
        for (int i = 0; i < 6; i++) kinds |= (uint32_t)settings::get((settings::Id)(settings::InPhotos + i)) << (i + 1);
        h->counted = !s.off && client.counts(h->counts, networkDrives(), kinds);
    }
    // Read again only when Windows has added a shortcut.
    PWSTR folder = nullptr;
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Recent, 0, nullptr, &folder))) GetFileAttributesExW(folder, GetFileExInfoStandard, &a);
    CoTaskMemFree(folder);
    uint64_t stamp = (uint64_t(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
    if (!stamp || stamp != m_openedAt) m_opened = recent(8, only), m_openedAt = stamp;
    h->opened = m_opened;
    // Opened from the Recycle Bin: those have no name to go by here.
    for (auto* list : {&h->opened, &h->fresh}) std::erase_if(*list, [](const Row& r) { return StrStrIW(r.path.c_str(), L"\\$Recycle.Bin\\") != nullptr; });
    // Also so that the bin's page is there at once.
    const auto bin = inBins(bins());
    h->binned = bin->size();
    for (auto& row : *bin) h->binSize += row.size;
    const std::shared_ptr<const Home> kept = h;
    {
        std::lock_guard g(m_lock);
        if (only != m_only) return;
        // Something new: a list that is open and near its start shows it too.
        auto top = [](auto& home) { return home && !home->fresh.empty() ? home->fresh[0].path + std::to_wstring(home->fresh[0].when) : std::wstring(); };
        if (m_home && m_ask.own && m_ask.want <= 1000 && top(h) != top(m_home)) m_asked = m_afresh = true, m_wake.notify_all();
        m_home = kept;
        if (!m_gone.empty()) {
            auto now = std::make_shared<Home>(*kept);
            leaveOut(now->fresh), leaveOut(now->opened);
            m_home = now;
        }
        m_status = s;
    }
    {
        std::lock_guard g(last().lock);
        if (only.empty()) last().home = kept;
        last().status = s;
    }
    if (only.empty() && s.running) keepHome(*kept);
    m_changed();
}

void Data::leaveOut(std::vector<Row>& rows) const {
    if (!m_gone.empty()) std::erase_if(rows, [&](auto& r) { return m_gone.count(r.path) != 0; });
}
void Data::leaveOut(Found& f) const {
    if (m_gone.empty()) return;
    size_t at = 0;
    for (auto& g : f.groups) {
        int left = g.rows;
        for (int i = 0; i < g.rows && at < f.rows.size(); i++, at++) left -= m_gone.count(f.rows[at].path) != 0;
        g.rows = left;
    }
    const size_t had = f.rows.size();
    leaveOut(f.rows);
    f.total -= (uint32_t)std::min<size_t>(f.total, had - f.rows.size());
}
void Data::gone(const std::vector<std::wstring>& paths) {
    {
        std::lock_guard g(m_lock);
        for (auto& p : paths) m_gone[p] = GetTickCount64();
        if (m_found) {
            auto f = std::make_shared<Found>(*m_found);
            leaveOut(*f);
            m_found = f;
        }
        if (m_home) {
            auto h = std::make_shared<Home>(*m_home);
            leaveOut(h->fresh), leaveOut(h->opened);
            m_home = h;
        }
    }
    m_changed();
    // The index hears of it by itself only on this PC's drives.
    std::set<std::wstring> folders;
    const uint32_t network = networkDrives();
    for (auto& p : paths)
        if (p.size() > 3 && p[1] == L':' && (p[0] | 32) >= L'a' && (p[0] | 32) <= L'z' && network >> ((p[0] | 32) - L'a') & 1) folders.insert(p.substr(0, std::max<size_t>(p.rfind(L'\\'), 3)));
    for (auto& f : folders) rememberFolder(f);
}
void Data::again() {
    std::lock_guard g(m_lock);
    // One that was put back is shown again.
    std::erase_if(m_gone, [](auto& p) { return GetTickCount64() - p.second > 8000; });
    m_asked = m_afresh = true;
    m_wake.notify_all();
}

void Data::search(const Ask& ask) {
    // The bin was read before, as a rule: shown now, and looked at again after.
    std::shared_ptr<Found> now;
    if (ask.query.rfind(L"bin:", 0) == 0)
        if (auto bin = lastBin()) now = std::make_shared<Found>(fromBin(ask, *bin));
    std::lock_guard g(m_lock);
    if (now) leaveOut(*now), m_found = now;
    m_ask = ask;
    m_asked = true;
    m_wake.notify_all();
}

void Data::publish(const Found& f) {
    {
        std::lock_guard g(m_lock);
        if (m_asked) return;  // Typed on meanwhile; this answer is already old.
        auto kept = std::make_shared<Found>(f);
        leaveOut(*kept);
        m_found = kept;
    }
    m_changed();
}

// Stays with the bin until something else is asked for, and sees it change.
void Data::binned(const Ask& ask) {
    const auto folders = bins();
    for (std::shared_ptr<const std::vector<Row>> had; !stale();) {
        auto now = inBins(folders, [&](const std::vector<Row>& some) {
            if (had) return;  // A longer list is shown already.
            Found f = fromBin(ask, some);
            f.busy = true;
            publish(f);
        });
        if (now != had) had = now, publish(fromBin(ask, *now));
        std::unique_lock g(m_lock);
        m_wake.wait_for(g, std::chrono::milliseconds(1500), [&] { return m_stop || m_asked; });
    }
}

void Data::searching() {
    protocol::Client client(4000);
    Found held;  // The page's list so far, which is read on as it's scrolled.
    for (;;) {
        Ask ask;
        std::wstring only;
        bool afresh = false;
        {
            std::unique_lock g(m_lock);
            m_wake.wait(g, [&] { return m_stop || m_asked; });
            if (m_stop) return;
            m_asked = false;  // Only the latest question matters.
            ask = m_ask;
            only = m_only;
            afresh = std::exchange(m_afresh, false);
        }
        if (ask.query.rfind(L"bin:", 0) == 0) {
            binned(ask);
            continue;
        }
        const std::string limit = only.empty() ? "" : " only:" + narrow(only);
        Found f;
        f.query = ask.query;
        f.key = ask.key;
        if (ask.own && !ask.recent) {
            if (held.key != ask.key || afresh) held = f;
            bool fine = true, shown = false;
            while (fine && held.rows.size() < ask.want && !stale()) {
                protocol::Question q;
                q.query = narrow(ask.query) + limit;
                q.drives = ask.drives;
                q.order = ask.order;
                q.skipNoise = true;
                // What is on phones belongs with the rest, when it has been read.
                q.phones = settings::showsPhones(ask.query);
                if (q.phones && !q.drives) q.drives = GetLogicalDrives() | networkDrives();
                q.limit = protocol::kMaxHits;
                q.skip = (uint32_t)held.rows.size();
                protocol::Answer a;
                fine = client.search(q, a);
                if (!fine) break;
                held.total = a.total;
                held.partial = a.partial;
                held.answered = true;
                bool created = ask.order == protocol::Order::NewestCreated;
                for (auto& hit : a.hits) held.rows.push_back(rowOf(wide(hit.path), hit.flags & protocol::Folder, hit.size, created ? born(hit) : hit.modified));
                publish(held);
                shown = true;
                if (a.hits.empty()) {
                    held.total = (uint32_t)held.rows.size();
                    break;
                }
            }
            if (fine) {
                if (!shown) publish(held);
                continue;
            }
            held = {};  // No index: look the slow way, below.
        }
        if (ask.recent) {
            // What the home page has already is there at once.
            {
                std::lock_guard g(m_lock);
                if (m_home) f.rows = m_home->opened;
            }
            const size_t first = f.rows.size();
            auto tell = [&](const std::vector<Row>& rows) {
                if (rows.size() <= first) return !stale();
                f.rows = rows;
                f.total = (uint32_t)rows.size();
                f.answered = true;
                publish(f);
                return !stale();
            };
            if (first) f.total = (uint32_t)first, f.answered = true, publish(f);
            f.rows = recent(200, only, tell);
            if (stale()) continue;
            f.total = (uint32_t)f.rows.size();
            f.answered = f.checked = true;
            publish(f);
            continue;
        }
        protocol::Question q;
        q.query = narrow(ask.query) + limit;
        q.under = narrow(ask.under);
        q.drives = ask.drives;
        q.limit = 300;
        wchar_t root[] = {ask.under.empty() ? L'C' : ask.under[0], L':', L'\\', 0};
        const bool onPhone = !ask.under.empty() && GetDriveTypeW(root) == DRIVE_REMOTE;
        q.phones = onPhone;
        bool arrivals = ask.query.find(L"new:") != std::wstring::npos;
        if (arrivals) q.order = protocol::Order::NewestCreated;
        // A list by date or by kind alone is about a person's own files.
        std::wstring one = ask.query.substr(0, ask.query.find_last_not_of(L' ') + 1);
        q.skipNoise = arrivals || (one.rfind(L"type:", 0) == 0 && one.find(L' ') == std::wstring::npos);
        if (q.skipNoise && !arrivals) q.order = protocol::Order::NewestModified;
        protocol::Answer a;
        std::vector<Row> local, remembered;
        bool answered = client.search(q, a);
        if (answered) {
            f.total = a.total;
            f.partial = a.partial;
            for (auto& hit : a.hits) {
                bool phone = hit.flags & protocol::Remembered;
                Row r = rowOf(wide(hit.path), hit.flags & protocol::Folder, hit.size, arrivals ? hit.created : hit.modified);
                r.remembered = phone;
                (phone ? remembered : local).push_back(std::move(r));
            }
        }
        f.answered = answered;
        if (answered && ask.phones && (q.drives = networkDrives())) {
            protocol::Answer more;
            q.phones = true;
            q.limit = protocol::kMaxHits;
            if (client.search(q, more))
                for (auto& hit : more.hits) {
                    remembered.push_back(rowOf(wide(hit.path), hit.flags & protocol::Folder, hit.size, hit.modified));
                    remembered.back().remembered = true;
                }
        }

        // Whatever the index can't answer for is looked for the slow way.
        auto w = std::make_shared<Walk>();
        auto places = this->places();
        std::vector<std::wstring> names;
        if (!answered || a.partial) {
            w->parts.push_back({.root = L"", .native = true});
            names.push_back(L"");
            f.helped = true;
            // Windows leaves many folders out, so look for yourself as well.
            if (ask.under.empty())
                for (wchar_t c = L'A'; c <= L'Z'; c++) {
                    wchar_t drive[] = {c, L':', L'\\', 0};
                    if ((ask.drives && !(ask.drives >> (c - L'A') & 1)) || GetDriveTypeW(drive) != DRIVE_FIXED) continue;
                    w->parts.push_back({.root = drive});
                    names.push_back(L"");
                }
        }
        if (onPhone) {
            w->parts.push_back({.root = ask.under});
            names.push_back(L"");
        } else if (f.helped && !ask.under.empty()) {
            w->parts.push_back({.root = ask.under});
            names.push_back(L"");
        }
        const auto read = ask.phones ? crawl::drives() : std::vector<crawl::Drive>();
        const auto now = (uint64_t)time(nullptr), fresh = (uint64_t)settings::EverySeconds[settings::get(settings::Every)] * 2;
        if (ask.phones && places)
            for (auto& p : *places)
                if (p.network) {
                    // One that is kept in the index needn't be asked again.
                    const bool saved = answered && settings::get(settings::Keep) &&
                                       std::any_of(read.begin(), read.end(), [&](auto& d) { return d.letter == p.path[0] && !d.never && d.done && now < d.done + fresh; });
                    w->parts.push_back({.saved = saved, .root = p.path, .done = saved});
                    names.push_back(p.name);
                }
        for (auto& d : read)
            if (d.offline && answered) {
                w->parts.push_back({.saved = true, .root = {d.letter, L':', L'\\'}, .done = true});
                names.push_back(d.name + L", offline");
            }
        for (size_t i = 0; i < w->parts.size(); i++) {
            if (w->parts[i].saved) continue;
            if (w->parts[i].native) native(w, i, ask.query, ask.under);
            else walk(w, i, q.query, onPhone || !names[i].empty());
        }

        auto compose = [&](std::vector<Walk::Part> parts, std::vector<Row> extra) {
            f.rows.clear();
            f.groups.clear();
            f.busy = false;
            std::unordered_map<std::wstring, bool> seen;
            auto lower = [](std::wstring s) { CharLowerBuffW(s.data(), (DWORD)s.size()); return s; };
            auto take = [&](const Row& r) {
                if (seen.emplace(lower(r.path), true).second) f.rows.push_back(r);
            };
            auto under = [](const Row& r, const std::wstring& root) { return !_wcsnicmp(r.path.c_str(), root.c_str(), 2); };
            for (auto& p : parts) f.busy |= !p.done;
            auto isPhone = [&](const Row& r) {
                for (size_t i = 0; i < parts.size(); i++)
                    if (!names[i].empty() && under(r, parts[i].root)) return true;
                return false;
            };
            for (auto& r : local) take(r);
            const auto allowed = core::parse("*" + limit, 0);
            for (auto& r : extra)
                if (!isPhone(r) && (only.empty() || core::test(allowed, {narrow(r.name), r.dir}) != core::Rank::None)) take(r);
            if (onPhone)
                for (auto& r : remembered) take(r);
            if (ask.phones) {
                f.groups.push_back({L"This PC", std::to_wstring(f.rows.size()), (int)f.rows.size()});
                for (size_t i = 0; i < parts.size(); i++) {
                    if (names[i].empty()) continue;
                    size_t before = f.rows.size();
                    for (auto& r : extra) if (under(r, parts[i].root)) take(r);
                    // After a whole walk, what wasn't met is no longer there.
                    if (!parts[i].done || parts[i].failed || parts[i].saved)
                        for (auto& r : remembered) if (under(r, parts[i].root)) take(r);
                    int n = (int)(f.rows.size() - before);
                    std::wstring note = parts[i].failed ? L"not reachable, showing what was remembered"
                                        : parts[i].done ? std::to_wstring(n)
                                                        : L"searching, " + std::to_wstring(parts[i].folders) + L" folders";
                    f.groups.push_back({names[i], note, n, parts[i].failed});
                }
            }
            if (ask.own) std::stable_sort(f.rows.begin(), f.rows.end(), [](auto& x, auto& y) { return x.when > y.when; });
            f.total = std::max<uint32_t>(answered && !q.phones ? a.total : 0, (uint32_t)f.rows.size());
        };
        compose(w->parts, {});
        std::erase_if(f.rows, [](const Row& r) { return StrStrIW(r.path.c_str(), L"\\$Recycle.Bin\\") != nullptr; });
        publish(f);

        // The index says where to look; the disk says what's there. Rows that
        // are gone leave the list, starting with the ones on screen.
        size_t checked = 0;
        auto check = [&](size_t most) {
            bool dropped = false;
            for (size_t n = 0; n < most && checked < local.size() && !stale(); n++) {
                DWORD e = GetFileAttributesW((L"\\\\?\\" + local[checked].path).c_str()) == INVALID_FILE_ATTRIBUTES ? GetLastError() : 0;
                if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
                    local.erase(local.begin() + checked);
                    if (a.total) a.total--;
                    dropped = true;
                } else checked++;
            }
            return dropped;
        };
        for (;;) {
            if (stale()) break;
            bool changed = check(40), finished = checked >= local.size();
            std::vector<Walk::Part> parts;
            std::vector<Row> extra;
            {
                std::lock_guard g(w->lock);
                changed |= std::exchange(w->changed, false);
                if (changed || finished) extra = w->rows;
                parts = w->parts;
            }
            bool walking = std::any_of(parts.begin(), parts.end(), [](auto& p) { return !p.done; });
            if (changed || (finished && !f.checked)) {
                f.checked = finished;
                compose(parts, std::move(extra));
                publish(f);
            }
            if (finished && !walking) break;
            // Shown by the clock, never row by row.
            std::unique_lock g(m_lock);
            if (finished) m_wake.wait_for(g, std::chrono::milliseconds(120), [&] { return m_stop || m_asked; });
        }
        w->cancel = true;
    }
}

}  // namespace view
