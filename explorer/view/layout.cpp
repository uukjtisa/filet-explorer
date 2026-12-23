#include "explorer/view/layout.h"

#include <windows.h>

#include <algorithm>

namespace view {
namespace {

constexpr wchar_t Key[] = L"Software\\Filet-Explorer";

// No path has a bar in it, so that is what stands between.
std::vector<std::wstring> split(const std::wstring& s, wchar_t by) {
    std::vector<std::wstring> out;
    for (size_t i = 0; i < s.size();) {
        const size_t e = std::min(s.find(by, i), s.size());
        if (e > i) out.push_back(s.substr(i, e - i));
        i = e + 1;
    }
    return out;
}

}  // namespace

std::vector<size_t> Layout::arranged(const std::wstring& section, const std::vector<std::wstring>& ids) const {
    std::vector<size_t> out;
    for (size_t i = 0; i < ids.size(); i++)
        if (!hiddenCards.count(section + L"|" + ids[i])) out.push_back(i);
    if (auto it = cards.find(section); it != cards.end()) {
        auto at = [&](size_t i) { return std::find(it->second.begin(), it->second.end(), ids[i]) - it->second.begin(); };
        std::stable_sort(out.begin(), out.end(), [&](size_t a, size_t b) { return at(a) < at(b); });
    }
    return out;
}

unsigned long long layoutVersion() {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, Key, 0, KEY_QUERY_VALUE, &key)) return 1;
    FILETIME t{};
    RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &t);
    RegCloseKey(key);
    return (unsigned long long)t.dwHighDateTime << 32 | t.dwLowDateTime;
}

Layout loadLayout() {
    Layout l;
    DWORD n = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, Key, L"Layout", RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &n) || n < 4) return l;
    std::vector<wchar_t> b(n / 2 + 2);
    if (RegGetValueW(HKEY_CURRENT_USER, Key, L"Layout", RRF_RT_REG_MULTI_SZ, nullptr, b.data(), &n)) return l;
    for (const wchar_t* p = b.data(); *p; p += wcslen(p) + 1) {
        const std::wstring line = p;
        const size_t cut = line.find(L'=');
        if (cut == std::wstring::npos) continue;
        const std::wstring what = line.substr(0, cut), rest = line.substr(cut + 1);
        auto parts = split(rest, L'|');
        if (what == L"order") {
            // One that this version added goes to the end, one it lost is dropped.
            std::vector<std::wstring> known;
            for (auto& id : parts)
                if (std::find(l.order.begin(), l.order.end(), id) != l.order.end() && std::find(known.begin(), known.end(), id) == known.end()) known.push_back(id);
            for (auto& id : l.order)
                if (std::find(known.begin(), known.end(), id) == known.end()) known.push_back(id);
            l.order = known;
        } else if (what == L"hidden") l.hidden = {parts.begin(), parts.end()};
        else if (what == L"card" && parts.size() == 3) l.hiddenCards[parts[0] + L"|" + parts[1]] = parts[2];
        else if (what.rfind(L"cards.", 0) == 0) l.cards[what.substr(6)] = parts;
        else if (what.rfind(L"size.", 0) == 0) l.size[what.substr(5)] = std::clamp(_wtoi(rest.c_str()), 0, 2);
        else if (what.rfind(L"rows.", 0) == 0) l.rows[what.substr(5)] = std::clamp(_wtoi(rest.c_str()), 2, 8);
        else if (what == L"pin" && rest.size() > 3) l.pins.push_back(rest);
    }
    return l;
}

void saveLayout(const Layout& l) {
    std::wstring all;
    auto line = [&](const std::wstring& what, const std::wstring& rest) { all += what + L"=" + rest, all += L'\0'; };
    auto joined = [](const auto& list) {
        std::wstring s;
        for (auto& i : list) s += (s.empty() ? L"" : L"|") + i;
        return s;
    };
    line(L"order", joined(l.order));
    if (!l.hidden.empty()) line(L"hidden", joined(l.hidden));
    for (auto& [id, name] : l.hiddenCards) line(L"card", id + L"|" + name);
    for (auto& [id, list] : l.cards) line(L"cards." + id, joined(list));
    for (auto& [id, n] : l.size) line(L"size." + id, std::to_wstring(n));
    for (auto& [id, n] : l.rows) line(L"rows." + id, std::to_wstring(n));
    for (auto& p : l.pins) line(L"pin", p);
    all += L'\0';
    RegSetKeyValueW(HKEY_CURRENT_USER, Key, L"Layout", REG_MULTI_SZ, all.data(), (DWORD)all.size() * 2);
}

}  // namespace view
