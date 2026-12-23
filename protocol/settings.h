// The settings, as Windhawk keeps them for the mod. The page reads them itself;
// only an administrator may change them, so it asks the service, which knows
// just these.
#pragma once
#include <iterator>
#include <string_view>

namespace settings {

enum Id { Fill, OpenHome, Pc, Categories, Bin, Search, Click, Shift, Menu, Net, Video, Tabs, Count };

struct Setting {
    const char* name;
    int normal;
    const char* words[2];  // Kept as one of these when they are set, else as 0 or 1.
};
constexpr Setting All[Count] = {
    {"fillRows", 1, {}},      {"openToHome", 1, {}},  {"thisPC", 1, {}},
    {"categories", 1, {}},    {"recycleBin", 1, {}},  {"instantSearch", 1, {}},
    {"oneClick", 0, {"selects", "opens"}},            {"filetShift", 1, {}},
    {"rightClick", 0, {"windows", "simple"}},         {"checkNetwork", 1, {}},
    {"ffmpeg", 1, {}},        {"tabs", 1, {}},  // This one is another mod, on or off.
};

constexpr wchar_t Mods[] = L"SOFTWARE\\Windhawk\\Engine\\Mods";
constexpr wchar_t Mod[] = L"local@filet-explorer";
constexpr const wchar_t* TabMods[] = {L"explorer-browser-tabs", L"local@explorer-browser-tabs", L"local@filet-explorer-tabs"};

}  // namespace settings
