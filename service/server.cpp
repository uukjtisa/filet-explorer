#include <ctime>

#include "service/server.h"
#include "protocol/settings.h"

#include <sddl.h>

#include <list>

namespace service {
namespace {

struct Connection {
    HANDLE pipe;
    std::thread thread;
    std::atomic<bool> over{false};
};

bool move(HANDLE pipe, HANDLE stop, void* data, DWORD n, bool writing, DWORD timeout) {
    auto* p = (char*)data;
    while (n) {
        OVERLAPPED o{};
        o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        DWORD done = 0;
        BOOL ok = writing ? WriteFile(pipe, p, n, nullptr, &o) : ReadFile(pipe, p, n, nullptr, &o);
        if (ok || GetLastError() == ERROR_IO_PENDING) {
            HANDLE wait[] = {o.hEvent, stop};
            if (WaitForMultipleObjects(2, wait, FALSE, timeout) != WAIT_OBJECT_0) CancelIoEx(pipe, &o);
            ok = GetOverlappedResult(pipe, &o, &done, TRUE);
        }
        CloseHandle(o.hEvent);
        if (!ok || !done) return false;
        p += done;
        n -= done;
    }
    return true;
}

// Changes one of the mod's settings, which Windhawk then tells the mod about.
bool change(const std::string& name, int value) {
    const std::wstring mods = std::wstring(settings::Mods) + L"\\";
    auto put = [](const std::wstring& key, const wchar_t* value, DWORD v) { return !RegSetKeyValueW(HKEY_LOCAL_MACHINE, key.c_str(), value, REG_DWORD, &v, sizeof v); };
    auto there = [&](const std::wstring& mod) {
        return !RegGetValueW(HKEY_LOCAL_MACHINE, (mods + mod).c_str(), L"LibraryFileName", RRF_RT_REG_SZ, nullptr, nullptr, nullptr);
    };
    for (auto& s : settings::All) {
        if (name != s.name) continue;
        if (value < 0 || value >= s.choices()) return false;
        if (&s == &settings::All[settings::Tabs]) {
            // At most one of them at a time.
            bool done = false;
            for (auto* m : settings::TabMods)
                if (there(m)) done |= put(mods + m, L"Disabled", !value || done);
            return done;
        }
        if (!there(settings::Mod)) return false;
        const std::wstring mod = mods + settings::Mod, key = mod + L"\\Settings", called(name.begin(), name.end());
        bool ok;
        if (s.words[0]) {
            const std::string_view w = s.words[value];
            const std::wstring word(w.begin(), w.end());
            ok = !RegSetKeyValueW(HKEY_LOCAL_MACHINE, key.c_str(), called.c_str(), REG_SZ, word.c_str(), (DWORD)(word.size() + 1) * 2);
        } else ok = put(key, called.c_str(), value);
        return ok && put(mod, L"SettingsChangeTime", (DWORD)time(nullptr));
    }
    return false;
}

void answer(Index& index, const std::vector<char>& in, protocol::Writer& w) {
    using namespace protocol;
    Reader r(in.data(), in.size());
    auto version = r.get<uint32_t>();
    auto op = r.get<Op>();
    if (r.ok() && version != kVersion) return w.put(Reply::OtherVersion);
    if (r.ok() && op == Op::Status && r.done()) {
        w.put(Reply::Ok);
        auto drives = index.status();
        w.put((uint8_t)drives.size());
        for (auto& d : drives) {
            w.put(d.letter);
            w.put(d.state);
            w.put(d.percent);
            w.put(d.files);
        }
        return;
    }
    if (r.ok() && op == Op::Set) {
        const std::string name = r.text();
        const int value = r.get<int32_t>();
        return w.put(r.done() && change(name, value) ? Reply::Ok : Reply::BadQuestion);
    }
    if (r.ok() && op == Op::Keep) {
        const auto on = r.get<uint8_t>();
        if (!r.done() || on > 1) return w.put(Reply::BadQuestion);
        return w.put(index.keep(on) ? Reply::Ok : Reply::BadQuestion);
    }
    if (r.ok() && op == Op::Search) {
        Question q;
        if (read(r, q)) {
            static const std::atomic<bool> never{false};
            w.put(Reply::Ok);
            return write(w, index.search(q, never));
        }
    }
    if (r.ok() && op == Op::Remember) {
        Listing l;
        if (read(r, l) && index.remembered().put(std::move(l))) return w.put(Reply::Ok);
        return w.put(Reply::BadQuestion);
    }
    if (r.ok() && op == Op::Counts) {
        const uint32_t network = r.done() ? 0 : r.get<uint32_t>();  // Drives whose remembered files count too.
        const uint32_t kinds = r.done() ? ~0u : r.get<uint32_t>();                 // And of which kinds, bit 1 being photos.
        if (!r.done()) return w.put(Reply::BadQuestion);
        uint32_t n[9];
        index.counts(n);
        if (network) {
            uint32_t more[9] = {};
            index.remembered().counts(network, more);
            for (int i = 0; i < 9; i++)
                if (kinds >> i & 1) n[i] += more[i];
        }
        w.put(Reply::Ok);
        for (auto v : n) w.put(v);
        return;
    }
    w.put(Reply::BadQuestion);
}

void talk(Index& index, HANDLE stop, Connection& c) {
    std::vector<char> in;
    for (;;) {
        uint32_t n = 0;
        if (!move(c.pipe, stop, &n, 4, false, INFINITE) || !n || n > protocol::kMaxQuestion) break;
        in.resize(n);
        if (!move(c.pipe, stop, in.data(), n, false, 2000)) break;
        protocol::Writer w;
        try {
            answer(index, in, w);
        } catch (const std::exception&) {
            break;  // No memory for this one. The page asks again.
        }
        auto& out = w.finish();
        if (!move(c.pipe, stop, (void*)out.data(), (DWORD)out.size(), true, 5000)) break;
    }
    DisconnectNamedPipe(c.pipe);
    CloseHandle(c.pipe);
    c.over = true;
}

}  // namespace

bool serve(Index& index, const std::wstring& sid, HANDLE stop) {
    std::wstring rules = L"D:P(A;;GA;;;SY)(A;;GRGW;;;" + sid + L")";
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(rules.c_str(), SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr))
        return false;
    std::list<Connection> open;
    bool first = true, ok = true;
    while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
        open.remove_if([](Connection& c) {
            if (!c.over) return false;
            c.thread.join();
            return true;
        });
        // Being the first to make the pipe proves no other program is posing as us.
        HANDLE pipe = CreateNamedPipeW(protocol::kPipe,
                                       PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                                       PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 32, 65536, 65536, 0, &sa);
        if (pipe == INVALID_HANDLE_VALUE) {
            if (first) {
                ok = false;
                break;
            }
            WaitForSingleObject(stop, 200);  // All 32 are in use.
            continue;
        }
        first = false;
        OVERLAPPED o{};
        o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        BOOL joined = ConnectNamedPipe(pipe, &o);
        DWORD e = joined ? 0 : GetLastError(), n;
        if (e == ERROR_IO_PENDING) {
            HANDLE wait[] = {o.hEvent, stop};
            if (WaitForMultipleObjects(2, wait, FALSE, INFINITE) != WAIT_OBJECT_0) CancelIoEx(pipe, &o);
            joined = GetOverlappedResult(pipe, &o, &n, TRUE);
        } else if (e == ERROR_PIPE_CONNECTED) {
            joined = TRUE;
        }
        CloseHandle(o.hEvent);
        if (!joined) {
            CloseHandle(pipe);
            continue;
        }
        auto& c = open.emplace_back();
        c.pipe = pipe;
        try {
            c.thread = std::thread([&index, stop, &c] { talk(index, stop, c); });
        } catch (const std::system_error&) {
            CloseHandle(pipe);
            open.pop_back();
        }
    }
    for (auto& c : open) c.thread.join();
    LocalFree(sa.lpSecurityDescriptor);
    return ok;
}

}  // namespace service
