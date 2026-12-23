#include "explorer/view/thumbs.h"
#include "explorer/view/exif.h"
#include "explorer/view/settings.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <commoncontrols.h>
#include <wincodec.h>
#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <semaphore>
#include <string_view>
#include <thread>
#include <vector>

namespace view {
namespace {

constexpr size_t MostBytes = 48 << 20;

// ---- Kept on disk, for every window and the next start. A file is named after
// the picture's path, time and size, so a changed file gets a new one, and
// reading it never touches the drive the original is on.
constexpr uint64_t DiskMost = 256ull << 20, DiskLeast = 200ull << 20;
struct Head {
    uint32_t mark = 0x31544546;  // "FET1"
    uint32_t width = 0, height = 0, seconds = 0;
};
const std::wstring& diskRoot() {
    static const std::wstring& root = *new std::wstring([] {
        PWSTR p = nullptr;
        std::wstring s;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) s = std::wstring(p) + L"\\Filet-Explorer";
        CoTaskMemFree(p);
        if (s.empty()) return s;
        CreateDirectoryW(s.c_str(), nullptr);
        s += L"\\Thumbs";
        CreateDirectoryW(s.c_str(), nullptr);
        // Copies of private pictures don't belong in Windows' own search.
        SetFileAttributesW(s.c_str(), FILE_ATTRIBUTE_NOT_CONTENT_INDEXED);
        return s;
    }());
    return root;
}
std::wstring diskName(const std::wstring& key) {
    uint64_t a = 14695981039346656037ull, b = 0x9E3779B97F4A7C15ull;
    for (wchar_t c : key) a = (a ^ c) * 1099511628211ull, b = (b ^ (c + (b >> 29))) * 0xBF58476D1CE4E5B9ull;
    wchar_t n[48];
    swprintf_s(n, L"\\%016llx%016llx.fet", (unsigned long long)a, (unsigned long long)b);
    return diskRoot() + n;
}
IWICImagingFactory* wic() {
    thread_local winrt::com_ptr<IWICImagingFactory> f;
    if (!f) CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(f.put()));
    return f.get();
}
// ---- ffmpeg, when this PC has it, for what Windows can't show: MKV, WebM, PSD,
// covers in music. Only from folders on PATH or where installers put it, never
// the current folder, which could be anyone's.
const std::wstring& ffmpeg() {
    static const std::wstring& found = *new std::wstring([] {
        auto there = [](const std::wstring& f) { return GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES; };
        auto expand = [](const wchar_t* s) {
            wchar_t o[MAX_PATH];
            DWORD n = ExpandEnvironmentStringsW(s, o, MAX_PATH);
            return std::wstring(n && n <= MAX_PATH ? o : L"");
        };
        // The programs themselves before the stubs that start them.
        for (auto* s : {L"%ProgramData%\\chocolatey\\lib\\ffmpeg\\tools\\ffmpeg\\bin\\ffmpeg.exe", L"%USERPROFILE%\\scoop\\apps\\ffmpeg\\current\\bin\\ffmpeg.exe",
                        L"%SystemDrive%\\ffmpeg\\bin\\ffmpeg.exe", L"%ProgramFiles%\\ffmpeg\\bin\\ffmpeg.exe", L"%LOCALAPPDATA%\\Microsoft\\WinGet\\Links\\ffmpeg.exe"})
            if (auto f = expand(s); !f.empty() && there(f)) return f;
        std::wstring path(32767, 0);
        path.resize(GetEnvironmentVariableW(L"PATH", path.data(), (DWORD)path.size()));
        for (size_t at = 0; at < path.size();) {
            size_t end = std::min(path.find(L';', at), path.size());
            std::wstring dir = path.substr(at, end - at);
            at = end + 1;
            std::erase(dir, L'"');
            if (dir.size() < 3 || dir[1] != L':') continue;
            if (dir.back() != L'\\') dir += L'\\';
            if (there(dir + L"ffmpeg.exe")) return dir + L"ffmpeg.exe";
        }
        return std::wstring();
    }());
    return found;
}
bool oneOf(std::wstring_view type, std::wstring_view list) {  // ".mkv.webm."
    return list.find(std::wstring(type) + L".") != std::wstring_view::npos;
}
std::wstring typeOf(const std::wstring& path) {
    size_t dot = path.rfind(L'.'), slash = path.rfind(L'\\');
    std::wstring t = dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash) ? L"" : path.substr(dot);
    CharLowerBuffW(t.data(), (DWORD)t.size());
    return t;
}
constexpr std::wstring_view Moving = L".mp4.mkv.webm.mov.avi.wmv.m4v.flv.3gp.mpg.mpeg.m2ts.",
                            Others = L".mp3.flac.m4a.ogg.opus.wma.aac.aiff.psd.jxl.heic.heif.avif.webp.tif.tiff.jpg.jpeg.png.gif.bmp.dng.";

// Runs it once. False when it gave no picture.
bool runFfmpeg(const std::wstring& path, int size, int second, Picture& p) {
    SECURITY_ATTRIBUTES pass{sizeof pass, nullptr, TRUE};
    HANDLE outR = nullptr, outW = nullptr, errR = nullptr, errW = nullptr;
    if (!CreatePipe(&outR, &outW, &pass, 1 << 20)) return false;
    if (!CreatePipe(&errR, &errW, &pass, 1 << 18)) return CloseHandle(outR), CloseHandle(outW), false;
    SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(errR, HANDLE_FLAG_INHERIT, 0);
    HANDLE nothing = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &pass, OPEN_EXISTING, 0, nullptr);
    std::wstring s = std::to_wstring(size), line = L"\"" + ffmpeg() + L"\" -v info -hide_banner -nostdin -threads 1 " + (second ? L"-ss " + std::to_wstring(second) + L" " : L"") +
                     L"-protocol_whitelist file -i \"" + path + L"\" -map 0:v:0 -frames:v 1 -vf scale=" + s + L":" + s +
                     L":force_original_aspect_ratio=increase -c:v bmp -pix_fmt bgra -f image2pipe -";
    // Only these three handles go along, none of Explorer's others.
    HANDLE give[] = {outW, errW, nothing};
    SIZE_T need = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &need);
    std::vector<BYTE> room(need);
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof start;
    start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    start.StartupInfo.hStdInput = nothing, start.StartupInfo.hStdOutput = outW, start.StartupInfo.hStdError = errW;
    start.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)room.data();
    PROCESS_INFORMATION run{};
    bool ok = InitializeProcThreadAttributeList(start.lpAttributeList, 1, 0, &need) &&
              UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, give, sizeof give, nullptr, nullptr) &&
              CreateProcessW(ffmpeg().c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                             &start.StartupInfo, &run);
    CloseHandle(outW), CloseHandle(errW), CloseHandle(nothing);
    std::string out, err;
    if (ok) {
        auto drain = [](HANDLE h, std::string& to) {
            DWORD n = 0, got = 0;
            if (!PeekNamedPipe(h, nullptr, 0, nullptr, &n, nullptr) || !n) return false;
            size_t was = to.size();
            to.resize(was + n);
            ReadFile(h, to.data() + was, n, &got, nullptr);
            to.resize(was + got);
            return true;
        };
        const auto began = GetTickCount64();
        for (;;) {
            bool ended = WaitForSingleObject(run.hProcess, 0) == WAIT_OBJECT_0, more = drain(outR, out);
            more |= drain(errR, err);
            if (more) continue;
            if (ended) break;
            if (GetTickCount64() - began > 15000 || out.size() > (32 << 20)) {
                TerminateProcess(run.hProcess, 1);
                p.late = true;
                break;
            }
            Sleep(4);
        }
        CloseHandle(run.hProcess), CloseHandle(run.hThread);
    } else {
        p.late = true;  // Couldn't be started, which says nothing of the file.
    }
    CloseHandle(outR), CloseHandle(errR);
    if (size_t at = err.find("Duration: "); at != std::string::npos && !p.seconds) {
        int h, m, sec;
        if (sscanf_s(err.c_str() + at + 10, "%d:%d:%d", &h, &m, &sec) == 3) p.seconds = h * 3600 + m * 60 + sec;
    }
    auto number = [&](size_t at) { int32_t v; return memcpy(&v, out.data() + at, 4), v; };
    if (out.size() < 54 || out[0] != 'B' || out[1] != 'M' || (number(26) >> 16) != 32) return false;
    const int from = number(10), w = number(18), tall = number(22), h = std::abs(tall);
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048 || from < 54 || out.size() < (size_t)from + (size_t)w * h * 4) return false;
    p.pixels.resize((size_t)w * h);
    for (int y = 0; y < h; y++) memcpy(&p.pixels[(size_t)y * w], out.data() + from + (size_t)(tall > 0 ? h - 1 - y : y) * w * 4, (size_t)w * 4);
    for (auto& v : p.pixels)
        if (uint32_t a = v >> 24; a != 255) v = a << 24 | ((v >> 16 & 255) * a / 255) << 16 | ((v >> 8 & 255) * a / 255) << 8 | (v & 255) * a / 255;
    p.width = w, p.height = h;
    return true;
}
void withFfmpeg(const std::wstring& path, int size, Picture& p) {
    if (!settings::get(settings::Video) || ffmpeg().empty() || path.find(L'"') != std::wstring::npos) return;
    const std::wstring type = typeOf(path);
    const bool moving = oneOf(type, Moving);
    if (type.empty() || (!moving && !oneOf(type, Others))) return;
    // Two at a time, so the quick ones aren't kept waiting behind it. Those of
    // phones wait for each other only.
    static std::counting_semaphore<2>&near_ = *new std::counting_semaphore<2>(2), &far_ = *new std::counting_semaphore<2>(1);
    const wchar_t root[] = {path[0], L':', L'\\', 0};
    auto& turn = GetDriveTypeW(root) == DRIVE_FIXED ? near_ : far_;
    turn.acquire();
    // The first frame is often black; a short one has nothing at a second in.
    if (!moving || (!runFfmpeg(path, size, 1, p) && !p.late)) runFfmpeg(path, size, 0, p);
    turn.release();
}

// Small ones and icons are kept as they are, to be read the moment a window
// opens, without waiting for a worker or a decoder.
constexpr uint32_t RawMark = 0x52544546;  // "FETR"
bool rawKind(int size, bool icon) { return size <= 96 || icon; }
bool readRaw(const std::wstring& key, Picture& p) {
    HANDLE f = CreateFileW(diskName(key).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    Head h;
    DWORD got = 0, size = GetFileSize(f, nullptr);
    bool ok = ReadFile(f, &h, sizeof h, &got, nullptr) && got == sizeof h && h.mark == RawMark && h.width && h.height && h.width <= 2048 && h.height <= 2048 &&
              size == sizeof h + h.width * h.height * 4;
    if (ok) {
        p.pixels.resize((size_t)h.width * h.height);
        ok = ReadFile(f, p.pixels.data(), size - sizeof h, &got, nullptr) && got == size - sizeof h;
        p.width = h.width, p.height = h.height, p.seconds = h.seconds;
        if (!ok) p = {};
    }
    CloseHandle(f);
    return ok;
}
void writeRaw(const std::wstring& key, const Picture& p) {
    if (p.pixels.empty() || diskRoot().empty()) return;
    const std::wstring name = diskName(key), aside = name + std::to_wstring(GetCurrentThreadId());
    HANDLE f = CreateFileW(aside.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NOT_CONTENT_INDEXED, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    Head h;
    h.mark = RawMark, h.width = p.width, h.height = p.height, h.seconds = p.seconds;
    DWORD a = 0, b = 0, size = (DWORD)p.pixels.size() * 4;
    bool ok = WriteFile(f, &h, sizeof h, &a, nullptr) && WriteFile(f, p.pixels.data(), size, &b, nullptr) && b == size;
    CloseHandle(f);
    if (!ok || !MoveFileExW(aside.c_str(), name.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(aside.c_str());
}

bool readDisk(const std::wstring& key, Picture& p) {
    HANDLE f = CreateFileW(diskName(key).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD size = GetFileSize(f, nullptr), got = 0;
    FILETIME written{}, now;
    GetFileTime(f, nullptr, nullptr, &written);
    GetSystemTimeAsFileTime(&now);
    std::vector<BYTE> all(size >= sizeof(Head) && size < (8 << 20) ? size : 0);
    bool ok = !all.empty() && ReadFile(f, all.data(), size, &got, nullptr) && got == size;
    CloseHandle(f);
    Head h;
    if (!ok) return false;
    memcpy(&h, all.data(), sizeof h);
    if (h.mark == Head{}.mark && !h.width && size == sizeof h) {
        // Known to have none. Tried again after three days, as a codec may have come.
        auto ticks = [](FILETIME t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
        p.seconds = h.seconds;
        // Or when it was before ffmpeg was here to try.
        if (h.height != 3 && !ffmpeg().empty()) return false;
        return ticks(now) - ticks(written) < 3 * 864000000000ull;
    }
    if (h.mark != Head{}.mark || !h.width || !h.height || h.width > 2048 || h.height > 2048 || !wic()) return false;
    winrt::com_ptr<IWICStream> stream;
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    winrt::com_ptr<IWICFormatConverter> pixels;
    if (FAILED(wic()->CreateStream(stream.put())) || FAILED(stream->InitializeFromMemory(all.data() + sizeof h, size - sizeof h)) ||
        FAILED(wic()->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put())) || FAILED(decoder->GetFrame(0, frame.put())) ||
        FAILED(wic()->CreateFormatConverter(pixels.put())) ||
        FAILED(pixels->Initialize(frame.get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    UINT w = 0, t = 0;
    pixels->GetSize(&w, &t);
    if (w != h.width || t != h.height) return false;
    p.pixels.resize((size_t)w * t);
    if (FAILED(pixels->CopyPixels(nullptr, w * 4, w * t * 4, (BYTE*)p.pixels.data()))) return p.pixels.clear(), false;
    p.width = w, p.height = t, p.seconds = h.seconds;
    return true;
}
void writeDisk(const std::wstring& key, const Picture& p) {
    if (diskRoot().empty() || !wic()) return;
    if (p.pixels.empty()) {
        HANDLE f = CreateFileW(diskName(key).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NOT_CONTENT_INDEXED, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        Head head;
        head.seconds = p.seconds;
        head.height = ffmpeg().empty() ? 1 : 3;
        DWORD done;
        WriteFile(f, &head, sizeof head, &done, nullptr);
        CloseHandle(f);
        return;
    }
    ULARGE_INTEGER free{};
    // Not on a drive that is about to be full.
    if (!GetDiskFreeSpaceExW(diskRoot().c_str(), &free, nullptr, nullptr) || free.QuadPart < (1ull << 30)) return;
    const bool solid = std::all_of(p.pixels.begin(), p.pixels.end(), [](uint32_t v) { return v >> 24 == 255; });
    winrt::com_ptr<IStream> memory;
    winrt::com_ptr<IWICBitmapEncoder> encoder;
    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    winrt::com_ptr<IPropertyBag2> options;
    winrt::com_ptr<IWICBitmap> bitmap;
    const UINT w = p.width, h = p.height;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, memory.put())) ||
        FAILED(wic()->CreateEncoder(solid ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, encoder.put())) ||
        FAILED(encoder->Initialize(memory.get(), WICBitmapEncoderNoCache)) || FAILED(encoder->CreateNewFrame(frame.put(), options.put())))
        return;
    if (solid) {
        PROPBAG2 name{};
        name.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT v{};
        v.vt = VT_R4, v.fltVal = .88f;
        options->Write(1, &name, &v);
    }
    // With alpha the bytes are kept as they are, already multiplied.
    if (FAILED(frame->Initialize(options.get())) || FAILED(frame->SetSize(w, h)) ||
        FAILED(wic()->CreateBitmapFromMemory(w, h, solid ? GUID_WICPixelFormat32bppBGR : GUID_WICPixelFormat32bppBGRA, w * 4, w * h * 4, (BYTE*)p.pixels.data(), bitmap.put())) ||
        FAILED(frame->WriteSource(bitmap.get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit()))
        return;
    HGLOBAL block = nullptr;
    STATSTG about{};
    if (FAILED(memory->Stat(&about, STATFLAG_NONAME)) || FAILED(GetHGlobalFromStream(memory.get(), &block))) return;
    // Written aside and renamed, so no other window reads half of one.
    const std::wstring name = diskName(key), aside = name + std::to_wstring(GetCurrentThreadId());
    HANDLE f = CreateFileW(aside.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NOT_CONTENT_INDEXED, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    Head head;
    head.width = w, head.height = h, head.seconds = p.seconds;
    DWORD a = 0, b = 0, size = (DWORD)about.cbSize.QuadPart;
    void* bytes = GlobalLock(block);
    bool ok = bytes && WriteFile(f, &head, sizeof head, &a, nullptr) && WriteFile(f, bytes, size, &b, nullptr) && b == size;
    GlobalUnlock(block);
    CloseHandle(f);
    if (!ok || !MoveFileExW(aside.c_str(), name.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(aside.c_str());
}
// The oldest go when there are too many. Once a day, by whichever window is first.
void tidyDisk() {
    const std::wstring& root = diskRoot();
    if (root.empty()) return;
    FILETIME now, then{};
    GetSystemTimeAsFileTime(&now);
    auto ticks = [](FILETIME t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    DWORD size = sizeof then;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Filet-Explorer", L"ThumbsTidied", RRF_RT_REG_BINARY, nullptr, &then, &size);
    if (ticks(now) - ticks(then) < 864000000000ull) return;
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Filet-Explorer", L"ThumbsTidied", REG_BINARY, &now, sizeof now);
    struct One { uint64_t when, size; std::wstring name; };
    std::vector<One> all;
    uint64_t total = 0;
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileExW((root + L"\\*.fet*").c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do all.push_back({ticks(f.ftLastWriteTime), (uint64_t(f.nFileSizeHigh) << 32) | f.nFileSizeLow, f.cFileName}), total += all.back().size;
    while (FindNextFileW(h, &f));
    FindClose(h);
    if (total <= DiskMost) return;
    std::sort(all.begin(), all.end(), [](auto& a, auto& b) { return a.when < b.when; });
    for (auto& o : all) {
        if (total <= DiskLeast) break;
        if (DeleteFileW((root + L"\\" + o.name).c_str())) total -= o.size;
    }
}

enum What { Still, Video, Icon, OwnIcon };

void copy(HBITMAP b, Picture& p);

// The icon of a type, from the shell's own list. Never looks for the file, so
// one on a phone costs nothing, and takes a millisecond where asking for a
// picture of the file can take a second the first time.
Picture typeIcon(const std::wstring& path, int size) {
    Picture p;
    auto indexOf = [](const wchar_t* name) {
        SHFILEINFOW about{};
        return SHGetFileInfoW(name, FILE_ATTRIBUTE_NORMAL, &about, sizeof about, SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES) ? about.iIcon : -1;
    };
    // One at a time: asked from several threads at once, the shell now and then
    // answers with the blank page for a type that has an app.
    static std::mutex& one = *new std::mutex;
    std::lock_guard g(one);
    static const int nobody = indexOf(L"C:\\a.fex-no-such-type");
    int index = indexOf(path.c_str());
    const size_t dot = path.rfind(L'.');
    wchar_t app[MAX_PATH];
    DWORD size_ = MAX_PATH;
    const bool claimed = dot != std::wstring::npos &&
                         SUCCEEDED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, path.c_str() + dot, nullptr, app, &size_));
    for (int i = 0; i < 8 && claimed && (index < 0 || index == nobody); i++) Sleep(40), index = indexOf(path.c_str());
    // No app claims it: ours says more than a blank page.
    if (index < 0 || index == nobody) return p;
    winrt::com_ptr<IImageList> list;
    HICON icon = nullptr;
    if (FAILED(SHGetImageList(size > 48 ? SHIL_JUMBO : size > 32 ? SHIL_EXTRALARGE : SHIL_LARGE, IID_PPV_ARGS(list.put()))) ||
        FAILED(list->GetIcon(index, ILD_TRANSPARENT, &icon)) || !icon)
        return p;
    ICONINFO parts{};
    if (GetIconInfo(icon, &parts)) {
        copy(parts.hbmColor, p);
        DeleteObject(parts.hbmColor);
        DeleteObject(parts.hbmMask);
    }
    DestroyIcon(icon);
    // An app without a large icon has its small one in the corner of a big box.
    if (p.width == 256 && p.height == 256) {
        bool small_ = true;
        for (int y = 0; y < 256 && small_; y++)
            for (int x = y < 48 ? 48 : 0; x < 256; x++)
                if (p.pixels[y * 256 + x] >> 24) {
                    small_ = false;
                    break;
                }
        if (small_) {
            std::vector<uint32_t> corner(48 * 48);
            for (int y = 0; y < 48; y++) std::copy_n(&p.pixels[y * 256], 48, &corner[y * 48]);
            p.pixels = std::move(corner);
            p.width = p.height = 48;
        }
    }
    for (auto& v : p.pixels) {
        const uint32_t a = v >> 24;
        v = a << 24 | ((v >> 16 & 255) * a / 255) << 16 | ((v >> 8 & 255) * a / 255) << 8 | (v & 255) * a / 255;
    }
    return p;
}

Picture iconOf(const std::wstring& path, int size, bool own) {
    if (!own) return typeIcon(path, size);
    Picture p;
    winrt::com_ptr<IShellItemImageFactory> item;
    HBITMAP b = nullptr;
    HRESULT ok = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(item.put()));
    if (SUCCEEDED(ok)) {
        // "Pending" while the shell fetches it the first time.
        for (int i = 0; i < 40 && (ok = item->GetImage({size, size}, SIIGBF_ICONONLY, &b)) == E_PENDING; i++) Sleep(25);
        if (SUCCEEDED(ok) && b) copy(b, p);
        if (b) DeleteObject(b);
    }
    return p.pixels.empty() ? typeIcon(path, size) : p;
}

// Until when a drive that didn't answer is left alone.
std::atomic<uint64_t> g_rest[26];
int driveOf(const std::wstring& path) { return path.empty() ? 0 : (path[0] | 32) >= L'a' && (path[0] | 32) <= L'z' ? (path[0] | 32) - L'a' : 0; }
bool isFar(const std::wstring& path) {
    const wchar_t root[] = {path[0], L':', L'\\', 0};
    return GetDriveTypeW(root) != DRIVE_FIXED;
}

// Decodes a picture in memory, no larger than it's needed, the right way up.
bool decode(const BYTE* data, size_t n, int size, int turn, Picture& p) {
    winrt::com_ptr<IWICStream> stream;
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    winrt::com_ptr<IWICBitmapScaler> scaled;
    winrt::com_ptr<IWICFormatConverter> pixels;
    winrt::com_ptr<IWICBitmap> held;
    winrt::com_ptr<IWICBitmapFlipRotator> turned;
    UINT w = 0, h = 0;
    if (!wic() || FAILED(wic()->CreateStream(stream.put())) || FAILED(stream->InitializeFromMemory((BYTE*)data, (DWORD)n)) ||
        FAILED(wic()->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put())) || FAILED(decoder->GetFrame(0, frame.put())) ||
        FAILED(frame->GetSize(&w, &h)) || !w || !h)
        return false;
    const double k = std::min({1.0, (double)size / std::min(w, h), 2048.0 / std::max(w, h)});
    static constexpr WICBitmapTransformOptions Turns[] = {WICBitmapTransformRotate0, WICBitmapTransformRotate0, WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
                                                         (WICBitmapTransformOptions)(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal), WICBitmapTransformRotate90,
                                                         (WICBitmapTransformOptions)(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal), WICBitmapTransformRotate270};
    if (FAILED(wic()->CreateBitmapScaler(scaled.put())) ||
        FAILED(scaled->Initialize(frame.get(), std::max(1u, (UINT)(w * k)), std::max(1u, (UINT)(h * k)), WICBitmapInterpolationModeFant)) ||
        FAILED(wic()->CreateFormatConverter(pixels.put())) ||
        FAILED(pixels->Initialize(scaled.get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(wic()->CreateBitmapFromSource(pixels.get(), WICBitmapCacheOnLoad, held.put())) || FAILED(wic()->CreateBitmapFlipRotator(turned.put())) ||
        FAILED(turned->Initialize(held.get(), Turns[std::clamp(turn, 1, 8)])) || FAILED(turned->GetSize(&w, &h)))
        return false;
    p.pixels.resize((size_t)w * h);
    if (FAILED(turned->CopyPixels(nullptr, w * 4, w * h * 4, (BYTE*)p.pixels.data()))) return p.pixels.clear(), false;
    p.width = w, p.height = h;
    return true;
}

// A photo on a phone. The small one inside it comes with the first part of the
// file, which is quick over Wi-Fi; all of it is fetched only when that won't do.
void farPhoto(const std::wstring& path, int size, Picture& p) {
    constexpr size_t First = 128 << 10, Most = 24 << 20;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    auto trouble = [&](DWORD e) {
        p.late = true;
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND && e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION) g_rest[driveOf(path)] = GetTickCount64() + 60000;
    };
    if (f == INVALID_HANDLE_VALUE) return trouble(GetLastError());
    LARGE_INTEGER all{};
    GetFileSizeEx(f, &all);
    std::vector<BYTE> data;
    auto upTo = [&](size_t want) {
        want = (size_t)std::min<uint64_t>(want, all.QuadPart);
        while (data.size() < want) {
            const size_t was = data.size();
            data.resize(std::min(want, was + (1 << 20)));
            DWORD got = 0;
            const bool ok = ReadFile(f, data.data() + was, (DWORD)(data.size() - was), &got, nullptr);
            const DWORD e = ok ? 0 : GetLastError();
            data.resize(was + got);
            if (!ok) return trouble(e), false;
            if (!got) break;
        }
        return true;
    };
    Picture tiny;
    if (upTo(First)) {
        const Exif x = exifOf(data.data(), data.size());
        if (x.size) decode(data.data() + x.at, x.size, size, x.turn, tiny);
        // Good enough when it needn't be drawn much larger than it is.
        if (!tiny.pixels.empty() && std::min(tiny.width, tiny.height) * 5 >= size * 4) p = std::move(tiny);
        else if ((uint64_t)all.QuadPart <= Most && upTo(Most)) decode(data.data(), data.size(), size, x.turn, p);
    }
    CloseHandle(f);
    if (p.pixels.empty() && !tiny.pixels.empty()) p.pixels = std::move(tiny.pixels), p.width = tiny.width, p.height = tiny.height;
}

Picture make(const std::wstring& path, int size, int what) {
    if (what >= Icon) return iconOf(path, size, what == OwnIcon);
    const bool video = what == Video;
    Picture p;
    wchar_t root[] = {path[0], L':', L'\\', 0};
    // Windows would fetch the whole file over Wi-Fi to make one for a phone.
    bool phone = GetDriveTypeW(root) != DRIVE_FIXED;
    if (phone && g_rest[driveOf(path)] > GetTickCount64()) return p.late = true, p;
    winrt::com_ptr<IPropertyStore> about;
    if (video && !phone && SUCCEEDED(SHGetPropertyStoreFromParsingName(path.c_str(), nullptr, GPS_DEFAULT, IID_PPV_ARGS(about.put())))) {
        static constexpr PROPERTYKEY Duration{{0x64440490, 0x4C8B, 0x11D1, {0x8B, 0x70, 0x08, 0x00, 0x36, 0xB1, 0x1A, 0x03}}, 3};
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(about->GetValue(Duration, &v)) && v.vt == VT_UI8) p.seconds = (uint32_t)(v.uhVal.QuadPart / 10000000);
        PropVariantClear(&v);
    }
    winrt::com_ptr<IShellItemImageFactory> item;
    HBITMAP b = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(item.put()))) ||
        FAILED(item->GetImage({size, size}, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK | (phone ? SIIGBF_INCACHEONLY : 0), &b)) || !b) {
        if (phone && oneOf(typeOf(path), L".jpg.jpeg.png.webp.gif.bmp.heic.heif.avif.")) farPhoto(path, size, p);
        else withFfmpeg(path, size, p);
        return p;
    }
    copy(b, p);
    DeleteObject(b);
    return p;
}

void copy(HBITMAP b, Picture& p) {
    BITMAP shape{};
    GetObjectW(b, sizeof shape, &shape);
    int w = shape.bmWidth, h = std::abs(shape.bmHeight);
    if (w > 0 && h > 0 && w <= 2048 && h <= 2048) {
        p.pixels.resize((size_t)w * h);
        BITMAPINFO i{{sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB}};
        HDC dc = GetDC(nullptr);
        if (GetDIBits(dc, b, 0, h, p.pixels.data(), &i, DIB_RGB_COLORS) == h) p.width = w, p.height = h;
        else p.pixels.clear();
        ReleaseDC(nullptr, dc);
        // Some makers leave the alpha empty, meaning solid.
        if (std::all_of(p.pixels.begin(), p.pixels.end(), [](uint32_t v) { return !(v >> 24); }))
            for (auto& v : p.pixels) v |= 0xFF000000;
    }
}

}  // namespace

struct Thumbs::State {
    struct Entry {
        std::shared_ptr<const Picture> picture;
        uint64_t used = 0, since = 0;
        bool asked = false;
    };
    std::mutex lock;
    std::condition_variable wake;
    std::function<void()> made;
    std::map<std::wstring, Entry> entries;
    struct Job {
        std::wstring key, path;
        int size, what;
        bool ahead;
    };
    std::vector<Job> queue;
    size_t bytes = 0;
    uint64_t clock = 0;
    bool stop = false;
    int far_ = 0, threads = 1;  // At work on phones, and all of them.
    // The one to do next: the latest asked for, but phones never keep every
    // thread, since one that is gone takes many seconds to say so.
    std::vector<Job>::iterator pick() {
        for (auto it = queue.end(); it != queue.begin();)
            if (--it; far_ < threads - 1 || it->what >= Icon || !isFar(it->path)) return it;
        return queue.end();
    }
};

Thumbs::Thumbs(std::function<void()> made) : m_state(std::make_shared<State>()) {
    m_state->made = std::move(made);
    const int threads = m_state->threads = std::clamp((int)std::thread::hardware_concurrency() / 2, 2, 6);
    for (int i = 0; i < threads; i++)
        std::thread([s = m_state, i] {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            std::unique_lock g(s->lock);
            for (;;) {
                std::vector<State::Job>::iterator at;
                s->wake.wait(g, [&] { return s->stop || (at = s->pick()) != s->queue.end(); });
                if (s->stop) break;
                State::Job job = std::move(*at);
                s->queue.erase(at);
                const bool phone = job.what < Icon && isFar(job.path);
                s->far_ += phone;
                g.unlock();
                auto fresh = std::make_shared<Picture>();
                if (job.what >= Icon) {
                    *fresh = make(job.path, job.size, job.what);
                    writeRaw(job.key, *fresh);
                } else if (!readDisk(job.key, *fresh)) {
                    *fresh = make(job.path, job.size, job.what);
                    // A phone's may come yet, and a file still being written changes.
                    wchar_t root[] = {job.path[0], L':', L'\\', 0};
                    if (!fresh->pixels.empty() || (!fresh->late && GetDriveTypeW(root) == DRIVE_FIXED)) {
                        if (rawKind(job.size, false) && !fresh->pixels.empty()) writeRaw(job.key, *fresh);
                        else writeDisk(job.key, *fresh);
                    }
                }
                std::shared_ptr<const Picture> p = std::move(fresh);
                g.lock();
                if (phone && s->far_-- == s->threads - 1) s->wake.notify_one();
                if (s->stop) break;
                auto& e = s->entries[job.key];
                if (job.what >= Icon && e.picture) {
                    // Shown from disk already: only news when the app has changed.
                    if (p->pixels.empty() || p->pixels == e.picture->pixels) continue;
                    s->bytes -= e.picture->pixels.size() * 4;
                }
                e.picture = p;
                e.used = ++s->clock;
                s->bytes += p->pixels.size() * 4;
                while (s->bytes > MostBytes) {
                    auto old = s->entries.end();
                    for (auto it = s->entries.begin(); it != s->entries.end(); ++it)
                        if (it->second.picture && !it->second.picture->pixels.empty() && (old == s->entries.end() || it->second.used < old->second.used)) old = it;
                    if (old == s->entries.end()) break;
                    s->bytes -= old->second.picture->pixels.size() * 4;
                    s->entries.erase(old);
                }
                if ((!p->pixels.empty() && !job.ahead) || job.what >= Icon) s->made();
            }
            g.unlock();
            if (!i) tidyDisk();
            CoUninitialize();
        }).detach();
}

Thumbs::~Thumbs() {
    std::lock_guard g(m_state->lock);
    m_state->stop = true;
    m_state->queue.clear();
    m_state->wake.notify_all();
}

std::shared_ptr<const Picture> Thumbs::get(const std::wstring& path, uint32_t when, int size, bool video, bool ahead) {
    return ask(path + L"|" + std::to_wstring(when) + L"|" + std::to_wstring(size), path, size, video ? Video : Still, ahead);
}

std::shared_ptr<const Picture> Thumbs::icon(const std::wstring& path, uint32_t when, int size) {
    // Programs carry their own; the rest share one for each type.
    const std::wstring type = typeOf(path);
    wchar_t root[] = {path[0], L':', L'\\', 0};
    bool own = (type == L".exe" || type == L".ico" || type == L".scr" || type == L".lnk" || type == L".url") && GetDriveTypeW(root) == DRIVE_FIXED;
    std::wstring key = own ? path + L"*|" + std::to_wstring(when) : L"*" + type;
    return ask(key + L"|" + std::to_wstring(size), path, size, own ? OwnIcon : Icon, false);
}

std::shared_ptr<const Picture> Thumbs::ask(const std::wstring& key, const std::wstring& path, int size, int what, bool ahead) {
    std::lock_guard g(m_state->lock);
    auto& e = m_state->entries[key];
    e.used = ++m_state->clock;
    if (!e.picture && !e.asked) {
        e.asked = true;
        e.since = GetTickCount64();
        if (Picture kept; !ahead && rawKind(size, what >= Icon) && readRaw(key, kept)) {
            e.picture = std::make_shared<const Picture>(std::move(kept));
            m_state->bytes += e.picture->pixels.size() * 4;
            auto shown = e.picture;
            if (what == Icon) m_state->queue.insert(m_state->queue.begin(), {key, path, size, what, true}), m_state->wake.notify_one();
            return shown;
        }
        if (ahead) m_state->queue.insert(m_state->queue.begin(), {key, path, size, what, true});
        else m_state->queue.push_back({key, path, size, what, false});
        // Scrolled past long ago: forget it, to be asked again if seen.
        if (m_state->queue.size() > 200) {
            m_state->entries.erase(m_state->queue.front().key);
            m_state->queue.erase(m_state->queue.begin());
        }
        m_state->wake.notify_one();
    } else if (!e.picture && !ahead) {
        // Asked for ahead of time, and on screen by now.
        auto& q = m_state->queue;
        auto it = std::find_if(q.begin(), q.end(), [&](auto& j) { return j.ahead && j.key == key; });
        if (it != q.end()) it->ahead = false, std::rotate(it, it + 1, q.end());
    }
    return e.picture;
}

int Thumbs::waited(const std::wstring& path, uint32_t when, int size) {
    std::lock_guard g(m_state->lock);
    auto it = m_state->entries.find(path + L"|" + std::to_wstring(when) + L"|" + std::to_wstring(size));
    return it == m_state->entries.end() || it->second.picture ? -1 : (int)(GetTickCount64() - it->second.since);
}

std::shared_ptr<const Picture> Thumbs::other(const std::wstring& path, uint32_t when) {
    std::wstring key = path + L"|" + std::to_wstring(when) + L"|";
    std::lock_guard g(m_state->lock);
    std::shared_ptr<const Picture> best;
    for (auto it = m_state->entries.lower_bound(key); it != m_state->entries.end() && it->first.starts_with(key); ++it)
        if (auto& p = it->second.picture; p && !p->pixels.empty() && (!best || p->width > best->width)) best = p;
    return best;
}

}  // namespace view
