#include "explorer/view/settings.h"

#include <windows.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

#include "protocol/client.h"

namespace settings {
namespace {

std::atomic<int> g_now[Count];
std::once_flag g_first;

std::wstring wide(const char* s) { return {s, s + strlen(s)}; }
bool number(const std::wstring& key, const wchar_t* name, DWORD& v) {
    DWORD n = sizeof v;
    return !RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &v, &n);
}

int read(Id id) {
    const std::wstring mods = std::wstring(Mods) + L"\\";
    DWORD v = 0;
    if (id == Tabs) {
        for (auto* m : TabMods)
            if (number(mods + m, L"Disabled", v) && !v) return 1;
        return 0;
    }
    auto& s = All[id];
    const std::wstring key = mods + Mod + L"\\Settings", name = wide(s.name);
    if (s.words[0]) {
        wchar_t t[32];
        DWORD n = sizeof t;
        if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), name.c_str(), RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, t, &n)) return s.normal;
        for (int i = 0; i < s.choices(); i++)
            if (wide(s.words[i]) == t) return i;
        return s.normal;
    }
    return number(key, name.c_str(), v) ? v != 0 : s.normal;
}
bool load() {
    bool changed = false;
    for (int i = 0; i < Count; i++) {
        const int v = read((Id)i);
        changed |= g_now[i].exchange(v) != v;
    }
    return changed;
}

}  // namespace

int get(Id id) {
    std::call_once(g_first, [] { load(); });
    return g_now[id];
}

void set(Id id, int value, std::function<void()> failed) {
    get(id);
    g_now[id] = value;
    std::thread([=] {
        protocol::Client client(3000);
        if (client.set(All[id].name, value)) return;
        load();
        if (failed) failed();
    }).detach();
}

void watch(std::function<void()> changed, std::function<bool()> wanted) {
    get(Fill);
    std::thread([=] {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, Mods, 0, KEY_NOTIFY | KEY_READ | KEY_WOW64_64KEY, &key)) return;
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        while (wanted()) {
            if (RegNotifyChangeKeyValue(key, TRUE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_NAME, event, TRUE)) break;
            if (load()) changed();  // What changed while nobody was listening.
            DWORD w;
            while ((w = WaitForSingleObject(event, 1000)) == WAIT_TIMEOUT && wanted()) {}
            Sleep(60);  // Windhawk writes them one by one.
        }
        RegCloseKey(key);
        CloseHandle(event);
    }).detach();
}

bool showsPhones(const std::wstring& query) {
    if (query.rfind(L"new:", 0) == 0) return get(InNew) != 0;
    constexpr const wchar_t* Kinds[] = {L"type:image", L"type:video", L"type:audio", L"type:document", L"type:archive", L"type:app"};
    for (int i = 0; i < 6; i++)
        if (query.rfind(Kinds[i], 0) == 0) return get((Id)(InPhotos + i)) != 0;
    return false;
}

bool inWindhawk() {
    DWORD v;
    return number(std::wstring(Mods) + L"\\" + Mod, L"Disabled", v);
}

}  // namespace settings
