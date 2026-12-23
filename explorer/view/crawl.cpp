#include "explorer/view/crawl.h"

#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <winnetwk.h>

#include <algorithm>
#include <atomic>
#include <ctime>
#include <map>
#include <memory>
#include <thread>

#include "explorer/view/settings.h"
#include "explorer/view/sources.h"
#include "protocol/client.h"

namespace crawl {
namespace {

constexpr wchar_t Key[] = L"Software\\Filet-Explorer\\Network";
constexpr uint64_t RetryAway = 300, RetryIndex = 60, Silent = 90;

std::wstring keyOf(wchar_t letter) { return std::wstring(Key) + L"\\" + letter; }
uint64_t get(const std::wstring& key, const wchar_t* name) {
    uint64_t v = 0;
    DWORD n = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_QWORD, nullptr, &v, &n) ? 0 : v;
}
void put(const std::wstring& key, const wchar_t* name, uint64_t v) { RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_QWORD, &v, sizeof v); }

std::wstring shareOf(wchar_t letter) {
    const wchar_t local[] = {letter, L':', 0};
    wchar_t remote[1024];
    DWORD n = 1024;
    return WNetGetConnectionW(local, remote, &n) ? L"?" : remote;
}

std::vector<wchar_t> letters() {
    std::vector<wchar_t> out;
    for (DWORD all = GetLogicalDrives(), i = 0; i < 26; i++) {
        const wchar_t root[] = {wchar_t(L'A' + i), L':', L'\\', 0};
        if (all >> i & 1 && GetDriveTypeW(root) == DRIVE_REMOTE && ours(root[0])) out.push_back(root[0]);
    }
    return out;
}
Drive read(wchar_t letter) {
    const auto k = keyOf(letter);
    Drive d;
    d.letter = letter;
    d.state = (State)get(k, L"State");
    // Explorer may have ended in the middle of it.
    if (d.state == Reading && (uint64_t)time(nullptr) > get(k, L"Beat") + Silent) d.state = Unread;
    d.folders = (uint32_t)get(k, L"Folders"), d.files = (uint32_t)get(k, L"Files"), d.took = (uint32_t)get(k, L"Took"), d.had = (uint32_t)get(k, L"Had");
    d.done = get(k, L"Done"), d.held = get(k, L"Held");
    d.never = get(k, L"Never") != 0, d.want = get(k, L"Want") != 0, d.part = get(k, L"Part") != 0;
    return d;
}

// The folders still to read, kept so that a restart needn't begin again. The
// first line is what the letter stood for.
std::wstring fileOf(wchar_t letter) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) s = std::wstring(p) + L"\\Filet-Explorer";
    CoTaskMemFree(p);
    if (s.empty()) return s;
    CreateDirectoryW(s.c_str(), nullptr);
    return s + L"\\unread-" + letter + L".txt";
}
void save(wchar_t letter, const std::wstring& share, const Pass& p) {
    const auto name = fileOf(letter), aside = name + L".new";
    FILE* f = name.empty() ? nullptr : _wfopen(aside.c_str(), L"wb");
    if (!f) return;
    std::string all = view::narrow(share) + "\n";
    for (auto& d : p.next) all += view::narrow(d) + "\n";
    const bool ok = fwrite(all.data(), 1, all.size(), f) == all.size();
    if (fclose(f) || !ok || !MoveFileExW(aside.c_str(), name.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(aside.c_str());
    put(keyOf(letter), L"Part", 1);
}
bool load(wchar_t letter, const std::wstring& share, Pass& p) {
    FILE* f = _wfopen(fileOf(letter).c_str(), L"rb");
    if (!f) return false;
    std::string all;
    char b[65536];
    for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) all.append(b, n);
    fclose(f);
    bool first = true;
    for (size_t at = 0, end; (end = all.find('\n', at)) != std::string::npos; at = end + 1) {
        auto line = view::wide(all.substr(at, end - at));
        if (std::exchange(first, false)) {
            if (line != share) return false;
        } else if (line.size() >= 3 && line[0] == letter && line[1] == L':') {
            p.next.push_back(std::move(line));
        }
    }
    return !p.next.empty();
}

void pass(wchar_t letter, const std::function<bool()>& wanted) {
    DWORD old;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS, &old);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const auto k = keyOf(letter);
    const auto share = shareOf(letter);
    const auto began = (uint64_t)time(nullptr);
    Pass p;
    uint64_t spent = 0;
    if (load(letter, share, p)) p.folders = (uint32_t)get(k, L"Folders"), p.files = (uint32_t)get(k, L"Files"), spent = get(k, L"Spent");
    else p.next = {std::wstring{letter, L':', L'\\'}};
    auto beat = [&] {
        const auto now = (uint64_t)time(nullptr);
        put(k, L"Folders", p.folders), put(k, L"Files", p.files), put(k, L"Spent", spent + now - began), put(k, L"Beat", now);
    };
    beat();
    put(k, L"State", Reading);
    // What it was read from, as letters come to stand for other things. The
    // drives of a Filet phone have a file system of that name.
    wchar_t system[32] = {};
    GetVolumeInformationW(std::wstring{letter, L':', L'\\'}.c_str(), nullptr, 0, nullptr, nullptr, nullptr, system, 32);
    RegSetKeyValueW(HKEY_CURRENT_USER, k.c_str(), L"Share", REG_SZ, share.c_str(), (DWORD)(share.size() + 1) * 2);
    if (*system) RegSetKeyValueW(HKEY_CURRENT_USER, k.c_str(), L"System", REG_SZ, system, (DWORD)(wcslen(system) + 1) * 2);
    protocol::Client client;
    std::vector<WIN32_FIND_DATAW> files;
    auto list = [&](const std::wstring& folder, std::vector<Item>& out) -> uint32_t {
        if (!view::listFolder(folder, files)) {
            const DWORD e = GetLastError();
            return e ? e : ERROR_GEN_FAILURE;
        }
        for (auto& f : files) out.push_back({f.cFileName, (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, (f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0});
        return 0;
    };
    auto keep = [&](const std::wstring& folder) {
        if (!wanted()) return false;
        if (view::sendFolder(client, folder, files)) return true;
        // One folder may be too much for it; then it still answers.
        std::vector<protocol::Drive> any;
        return client.status(any) && std::none_of(any.begin(), any.end(), [](auto& d) { return d.state == protocol::State::Off; });
    };
    auto told = GetTickCount64(), saved = told;
    Step s = Step::More;
    while (s == Step::More) {
        if (!wanted()) break;
        const Drive d = read(letter);
        if (paused() || d.never || d.held >= began || !(d.want || settings::get(settings::Keep))) break;
        const auto from = GetTickCount64();
        s = step(p, list, keep);
        const auto now = GetTickCount64();
        if (now - told > 900) told = now, beat();
        if (now - saved > 60000) saved = now, save(letter, share, p);
        // The person may be using the same drive.
        Sleep((DWORD)std::min<uint64_t>(200, (now - from) / 5));
    }
    beat();
    if (s == Step::Done) {
        put(k, L"Took", get(k, L"Spent")), put(k, L"Had", p.folders), put(k, L"Done", (uint64_t)time(nullptr)), put(k, L"Want", 0), put(k, L"Part", 0), put(k, L"Held", 0);
        DeleteFileW(fileOf(letter).c_str());
    } else {
        save(letter, share, p);
    }
    put(k, L"State", s == Step::Done ? Read : s == Step::Away ? Away : s == Step::NoIndex ? NoIndex : Unread);
}

}  // namespace

bool ours(wchar_t letter) {
    // Asked of Windows only, so that a phone that is off holds up nothing.
    return !_wcsnicmp(shareOf(letter).c_str(), L"\\\\Filet\\", 8);
}

Tool tool() {
    constexpr wchar_t Said[] = L"Software\\Filet\\FDNT", Name[] = L"Filet Desktop Network Tool.exe";
    Tool t;
    wchar_t v[1024];
    DWORD n = sizeof v;
    if (!RegGetValueW(HKEY_CURRENT_USER, Said, L"Path", RRF_RT_REG_SZ, nullptr, v, &n)) t.path = v;
    n = sizeof v;
    if (!RegGetValueW(HKEY_CURRENT_USER, Said, L"Version", RRF_RT_REG_SZ, nullptr, v, &n)) t.version = v;
    auto exists = [](const std::wstring& f) { return !f.empty() && GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES; };
    if (!exists(t.path)) {
        // Up to 0.3.0 it doesn't say where it is.
        t.version.clear();
        const DWORD got = GetEnvironmentVariableW(L"LOCALAPPDATA", v, 1024);
        t.path = got && got < 1024 ? std::wstring(v) + L"\\Filet Desktop Network Tool\\" + Name : L"";
        if (!exists(t.path)) t.path.clear();
    }
    t.there = !t.path.empty();
    if (HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\Filet-FDNT")) {
        CloseHandle(m);
        t.running = true;
    } else if (t.there) {
        HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        PROCESSENTRY32W p{sizeof p};
        for (BOOL ok = Process32FirstW(all, &p); ok && !t.running; ok = Process32NextW(all, &p)) t.running = !_wcsicmp(p.szExeFile, Name);
        CloseHandle(all);
    }
    return t;
}

void forget() {
    for (wchar_t c = L'A'; c <= L'Z'; c++) {
        const auto k = keyOf(c);
        for (auto* v : {L"State", L"Folders", L"Files", L"Took", L"Had", L"Done", L"Held", L"Want", L"Part", L"Spent", L"Beat"}) RegDeleteKeyValueW(HKEY_CURRENT_USER, k.c_str(), v);
        DeleteFileW(fileOf(c).c_str());
    }
}

// What a letter stood for when it was read.
static std::wstring sharedAs(wchar_t letter) {
    wchar_t v[1024];
    DWORD n = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, keyOf(letter).c_str(), L"Share", RRF_RT_REG_SZ, nullptr, v, &n) ? L"" : v;
}
bool offline(wchar_t letter) {
    letter &= ~0x20;
    if (letter < L'A' || letter > L'Z' || GetLogicalDrives() >> (letter - L'A') & 1) return false;
    return !_wcsnicmp(sharedAs(letter).c_str(), L"\\\\Filet\\", 8) && (get(keyOf(letter), L"Done") || get(keyOf(letter), L"Files"));
}
std::vector<Drive> drives() {
    std::vector<Drive> out;
    for (wchar_t c : letters()) out.push_back(read(c));
    for (wchar_t c = L'A'; c <= L'Z'; c++) {
        if (!offline(c)) continue;
        out.push_back(read(c));
        out.back().offline = true;
        out.back().state = Unread;
        const auto was = sharedAs(c);
        out.back().name = was.substr(was.rfind(L'\\') + 1) + L" (" + c + L":)";
    }
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.letter < b.letter; });
    return out;
}
bool paused() { return get(Key, L"Paused") != 0; }
void pause(bool on) { put(Key, L"Paused", on); }
void readNow(wchar_t letter) {
    for (wchar_t c : letters()) {
        if (letter ? c != letter : read(c).never) continue;
        const auto k = keyOf(c);
        put(k, L"Held", 0), put(k, L"Never", 0), put(k, L"Asked", (uint64_t)time(nullptr)), put(k, L"Want", 1);
    }
    pause(false);
}
void stop(wchar_t letter) {
    for (wchar_t c : letters())
        if (!letter || c == letter) put(keyOf(c), L"Want", 0), put(keyOf(c), L"Held", (uint64_t)time(nullptr));
}
void never(wchar_t letter, bool on) {
    put(keyOf(letter), L"Never", on);
    if (on) put(keyOf(letter), L"Want", 0);
}

bool due(const Drive& d, bool paused, bool keep, uint32_t every, uint64_t now) {
    if (paused || d.never) return false;
    return d.want || (keep && now >= std::max(d.done, d.held) + every);
}

Step step(Pass& p, const std::function<uint32_t(const std::wstring&, std::vector<Item>&)>& list, const std::function<bool(const std::wstring&)>& keep) {
    if (p.next.empty()) return Step::Done;
    const auto folder = std::move(p.next.front());
    p.next.pop_front();
    std::vector<Item> items;
    if (const uint32_t why = list(folder, items)) {
        const bool root = folder.size() <= 3;
        // One that is protected, or gone by now, says nothing about its drive.
        if (!root && (why == ERROR_ACCESS_DENIED || why == ERROR_PATH_NOT_FOUND || why == ERROR_FILE_NOT_FOUND)) return p.next.empty() ? Step::Done : Step::More;
        // Tried again when the drive is back.
        p.next.push_front(folder);
        if (root || ++p.refused >= 3) return p.refused = 0, Step::Away;
        std::rotate(p.next.begin(), p.next.begin() + 1, p.next.end());
        return Step::More;
    }
    p.refused = 0;
    if (!keep(folder)) return p.next.push_front(folder), Step::NoIndex;
    p.folders++;
    const std::wstring base = folder.back() == L'\\' ? folder : folder + L'\\';
    auto ends = [&](const wchar_t* with) {
        const size_t n = wcslen(with);
        return base.size() >= n && !_wcsicmp(base.c_str() + base.size() - n, with);
    };
    for (auto& i : items) {
        if (!i.dir) p.files++;
        // What apps keep for themselves, and a link to a folder above, which would never end.
        if (!i.dir || i.link || i.name.empty() || i.name[0] == L'.' || i.name[0] == L'$' || !_wcsicmp(i.name.c_str(), L"System Volume Information")) continue;
        if (ends(L"\\Android\\") && (!_wcsicmp(i.name.c_str(), L"data") || !_wcsicmp(i.name.c_str(), L"obb"))) continue;
        p.next.push_back(base + i.name);
    }
    return p.next.empty() ? Step::Done : Step::More;
}

void start(std::function<bool()> wanted) {
    std::thread([wanted] {
        // One of the Explorer processes reads. When it ends, the next takes over.
        HANDLE mine = CreateMutexW(nullptr, FALSE, L"Local\\Filet-Explorer-Reader");
        if (!mine) return;
        DWORD got = WAIT_TIMEOUT;
        while (wanted() && (got = WaitForSingleObject(mine, 500)) == WAIT_TIMEOUT) {}
        if (got == WAIT_OBJECT_0 || got == WAIT_ABANDONED) {
            struct Turn {
                std::shared_ptr<std::atomic<bool>> busy = std::make_shared<std::atomic<bool>>(false);
                uint64_t from = 0;
            };
            std::map<wchar_t, Turn> turns;
            while (wanted()) {
                if (!tool().there) {
                    Sleep(2000);
                    continue;
                }
                const bool off = paused(), keep = settings::get(settings::Keep) != 0;
                const auto now = (uint64_t)time(nullptr);
                for (wchar_t c : letters()) {
                    auto& t = turns[c];
                    if (*t.busy) continue;
                    const Drive d = read(c);
                    if (!due(d, off, keep, settings::EverySeconds[settings::get(settings::Every)], now)) continue;
                    const uint64_t wait = d.state == Away ? RetryAway : d.state == NoIndex ? RetryIndex : 0;
                    // Asked for since it was last tried: not to be waited for.
                    if (wait && now < t.from + wait && get(keyOf(c), L"Asked") <= t.from) continue;
                    t.from = now;
                    *t.busy = true;
                    // Each on a thread of its own, so a dead phone holds up nothing.
                    std::thread([c, wanted, busy = t.busy] {
                        pass(c, wanted);
                        *busy = false;
                    }).detach();
                }
                Sleep(500);
            }
            ReleaseMutex(mine);
        }
        CloseHandle(mine);
    }).detach();
}

}  // namespace crawl
