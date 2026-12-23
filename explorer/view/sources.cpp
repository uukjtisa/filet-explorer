#include "explorer/view/sources.h"

#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <winrt/base.h>

#include <ctime>
#include <deque>
#include <thread>

#include "core/search.h"
#include "protocol/client.h"

namespace view {

bool listFolder(const std::wstring& folder, std::vector<WIN32_FIND_DATAW>& out) {
    out.clear();
    std::wstring path = folder;
    if (path.back() != L'\\') path += L'\\';
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileExW((path + L"*").c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    do {
        if (wcscmp(f.cFileName, L".") && wcscmp(f.cFileName, L"..")) out.push_back(f);
    } while (FindNextFileW(h, &f));
    DWORD end = GetLastError();
    FindClose(h);
    SetLastError(end);
    return end == ERROR_NO_MORE_FILES;
}

bool sendFolder(protocol::Client& client, const std::wstring& folder, const std::vector<WIN32_FIND_DATAW>& files) {
    protocol::Listing l;
    l.folder = narrow(folder);
    for (auto& f : files)
        l.entries.push_back({narrow(f.cFileName), (uint64_t(f.nFileSizeHigh) << 32) | f.nFileSizeLow, unixTime(f.ftLastWriteTime),
                             uint8_t(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? protocol::Folder : 0)});
    return client.remember(l);
}

void walk(std::shared_ptr<Walk> w, size_t part, std::string text, bool remember) {
    std::thread([=] {
        DWORD old;
        SetThreadErrorMode(SEM_FAILCRITICALERRORS, &old);
        auto query = core::parse(text, (uint32_t)time(nullptr));
        protocol::Client client;
        std::wstring root;
        {
            std::lock_guard g(w->lock);
            root = w->parts[part].root;
        }
        const bool kept = remember && crawl::ours(root[0]);
        std::deque<std::wstring> next{root};
        std::vector<WIN32_FIND_DATAW> files;
        int refused = 0;
        bool failed = false;
        while (!next.empty() && !w->cancel) {
            auto folder = std::move(next.front());
            next.pop_front();
            bool ok = listFolder(folder, files);
            DWORD why = ok ? 0 : GetLastError();
            if (w->cancel) return;
            if (!ok) {
                // A protected folder says nothing about its drive.
                if (why == ERROR_ACCESS_DENIED && folder != root) continue;
                // The first folder refusing, or three in a row, is a drive that's away.
                if (folder == root || ++refused >= 3) {
                    failed = true;
                    break;
                }
                continue;
            }
            refused = 0;
            if (kept) sendFolder(client, folder, files);
            std::vector<Row> found;
            std::wstring base = folder.back() == L'\\' ? folder : folder + L'\\';
            for (auto& f : files) {
                if (f.cFileName[0] == L'.') continue;
                bool dir = f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
                uint64_t size = (uint64_t(f.nFileSizeHigh) << 32) | f.nFileSizeLow;
                uint32_t when = unixTime(f.ftLastWriteTime);
                auto name = narrow(f.cFileName);
                if (core::test(query, {name, dir, size, when, unixTime(f.ftCreationTime)}) != core::Rank::None)
                    found.push_back(rowOf(base + f.cFileName, dir, size, when));
                // A link to a folder above would never end.
                if (dir && !(f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) next.push_back(base + f.cFileName);
            }
            std::lock_guard g(w->lock);
            w->parts[part].folders++;
            for (auto& r : found)
                if (w->rows.size() < 2000) w->rows.push_back(std::move(r));
            w->changed = true;
        }
        std::lock_guard g(w->lock);
        w->parts[part].done = true;
        w->parts[part].failed = failed;
        w->changed = true;
    }).detach();
}

void native(std::shared_ptr<Walk> w, size_t part, std::wstring query, std::wstring folder) {
    std::thread([=] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        [&] {
            auto escaped = [](const std::wstring& s) {
                wchar_t b[2048];
                DWORD n = 2048;
                return SUCCEEDED(UrlEscapeW(s.c_str(), b, &n, URL_ESCAPE_SEGMENT_ONLY | URL_ESCAPE_PERCENT | URL_ESCAPE_AS_UTF8)) ? std::wstring(b, n) : L"";
            };
            std::wstring name = L"search-ms:query=" + escaped(query);
            if (!folder.empty()) name += L"&crumb=location:" + escaped(folder);
            winrt::com_ptr<IShellItem> search;
            winrt::com_ptr<IEnumShellItems> each;
            if (FAILED(SHCreateItemFromParsingName(name.c_str(), nullptr, IID_PPV_ARGS(search.put()))) ||
                FAILED(search->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(each.put()))))
                return;
            winrt::com_ptr<IShellItem> item;
            for (int n = 0; n < 300 && !w->cancel && each->Next(1, item.put(), nullptr) == S_OK; n++) {
                auto one = std::exchange(item, nullptr);
                PWSTR p = nullptr;
                if (FAILED(one->GetDisplayName(SIGDN_FILESYSPATH, &p))) continue;
                std::wstring path = p;
                CoTaskMemFree(p);
                WIN32_FILE_ATTRIBUTE_DATA a{};
                if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) continue;
                std::lock_guard g(w->lock);
                w->rows.push_back(rowOf(path, a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY,
                                        (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow, unixTime(a.ftLastWriteTime)));
                w->changed = true;
            }
        }();
        {
            std::lock_guard g(w->lock);
            w->parts[part].done = true;
            w->changed = true;
        }
        winrt::uninit_apartment();
    }).detach();
}

void rememberFolder(std::wstring folder) {
    std::thread([folder = std::move(folder)] {
        std::vector<WIN32_FIND_DATAW> files;
        if (!crawl::ours(folder[0]) || !listFolder(folder, files)) return;
        protocol::Client client;
        sendFolder(client, folder, files);
    }).detach();
}

}  // namespace view
