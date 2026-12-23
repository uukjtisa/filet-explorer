// How the person arranged Home: which sections and cards, in what order, how big.
#pragma once
#include <map>
#include <set>
#include <string>
#include <vector>

namespace view {

struct Layout {
    std::vector<std::wstring> order{L"dev", L"net", L"cat", L"pin", L"new", L"rec"};
    std::set<std::wstring> hidden;                            // Sections.
    std::map<std::wstring, std::wstring> hiddenCards;         // "section|card", and what it is called.
    std::map<std::wstring, std::vector<std::wstring>> cards;  // Their order, by section.
    std::map<std::wstring, int> size, rows;                   // Small, normal, large; files listed.
    std::vector<std::wstring> pins;                           // "d" or "f", then the path.

    int sizeOf(const std::wstring& id) const { auto i = size.find(id); return i == size.end() ? 1 : i->second; }
    int rowsOf(const std::wstring& id) const { auto i = rows.find(id); return i == rows.end() ? 8 : i->second; }
    // The indexes of the ones to show, in the person's order; new ones come last.
    std::vector<size_t> arranged(const std::wstring& section, const std::vector<std::wstring>& ids) const;
};

// Kept in the registry, one for all windows.
Layout loadLayout();
void saveLayout(const Layout& l);
unsigned long long layoutVersion();  // Another one after every save, from any window or app.

}  // namespace view
