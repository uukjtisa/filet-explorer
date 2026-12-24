#include "explorer/view/view.h"

#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite_3.h>
#include <commctrl.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <thread>
#include <unordered_set>

#include "explorer/view/data.h"
#include "explorer/view/layout.h"
#include "explorer/view/settings.h"
#include "explorer/view/thumbs.h"
#include "protocol/client.h"

namespace view {
namespace {

constexpr wchar_t kClass[] = L"FiletExplorerView";
constexpr UINT WM_DATA = WM_APP + 1, WM_NAMED = WM_APP + 2, WM_UNKEPT = WM_APP + 3, WM_PIN = WM_APP + 4;
constexpr wchar_t Bin[] = L"::{645FF040-5081-101B-9F08-00AA002F954E}";
constexpr UINT_PTR SayTimer = 7, BusyTimer = 8, OpenTimer = 0xFE1, GrabTimer = 0xFE2, ReadTimer = 0xFE3;

// The mock's colours (docs/design/mockups/filet-explorer-home-mock.html, :root).
struct Palette {
    UINT32 bg, card, hover, line, edge, text, text2, text3, accent, blue, red, track, chip, chipText, token;
};
constexpr Palette Dark{0x191919, 0x202020, 0x2D2D2D, 0x333333, 0x292929, 0xFFFFFF, 0xC5C5C5, 0x8F8F8F,
                       0x4CC2FF, 0x0070CB, 0xC42B1C, 0x3D3D3D, 0x12384C, 0x9BDCFF, 0x262626};
constexpr Palette Light{0xFFFFFF, 0xF7F7F7, 0xEDEDED, 0xDDDDDD, 0xE5E5E5, 0x1A1A1A, 0x444444, 0x6E6E6E,
                        0x005FB8, 0x0070CB, 0xC42B1C, 0xDDDDDD, 0xD6EBFA, 0x003E73, 0xEFEFEF};
constexpr UINT32 KindColor[9] = {0x5A5A5A, 0x0F7B8A, 0x8A3FFC, 0xC2399B, 0x2B6CB0, 0xA15C07, 0x3B7D3B, 0x4A5568, 0};
constexpr wchar_t KindGlyph[9] = {0xE7C3, 0xE91B, 0xE714, 0xEC4F, 0xE8A5, 0xF012, 0xE71D, 0xE943, 0};

enum class Do { None, Fold, Style, Slide, Home, Drive, Go, Launch, Reveal, Query, Reach, Original, Bin, Shut, Gear, Set, Group, Defaults, EditHome, ResetHome, GrabSection, GrabCard, Options, MoveUp, MoveDown, HideSection, ShowSection, HideCard, ShowCard, Size, Rows, Pin, AddPin, Network };
struct Spot {
    D2D1_RECT_F at;
    Do what;
    std::wstring arg;
    int row = -1;
    bool file = false;  // A row or tile that can be selected.
    bool tile = false;
};

// The page lies over a folder of Explorer's. A drop must not end up in there; it
// is only taken where folders are pinned.
struct Drops : winrt::implements<Drops, IDropTarget> {
    std::function<bool(POINT)> takes;  // Empty once the page is gone.
    std::function<void(const std::vector<std::wstring>&)> take;
    bool files = false;
    HRESULT over(POINTL p, DWORD* e) {
        *e = files && takes && takes({p.x, p.y}) ? *e & DROPEFFECT_LINK ? DROPEFFECT_LINK : *e & DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* o, DWORD, POINTL p, DWORD* e) noexcept override {
        FORMATETC f{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        files = o && o->QueryGetData(&f) == S_OK;
        return over(p, e);
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL p, DWORD* e) noexcept override { return over(p, e); }
    HRESULT STDMETHODCALLTYPE DragLeave() noexcept override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* o, DWORD, POINTL p, DWORD* e) noexcept override {
        over(p, e);
        if (*e == DROPEFFECT_NONE || !o) return S_OK;
        FORMATETC f{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM m{};
        if (FAILED(o->GetData(&f, &m))) return S_OK;
        std::vector<std::wstring> all;
        const auto d = (HDROP)m.hGlobal;
        for (UINT i = 0, n = std::min(DragQueryFileW(d, 0xFFFFFFFF, nullptr, 0), 20u); i < n; i++) {
            std::wstring path(DragQueryFileW(d, i, nullptr, 0), 0);
            DragQueryFileW(d, i, path.data(), (UINT)path.size() + 1);
            all.push_back(std::move(path));
        }
        ReleaseStgMedium(&m);
        if (take) take(all);
        return S_OK;
    }
};

bool appsDark() {
    DWORD v = 1, n = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &n);
    return v == 0;
}

std::wstring bytes(uint64_t n) {
    if (n < 1024) return std::to_wstring(n) + L" bytes";
    const wchar_t* units[] = {L"KB", L"MB", L"GB", L"TB", L"PB"};
    double v = (double)n;
    int u = -1;
    while (v >= 1024 && u < 4) v /= 1024, u++;
    // Three digits and never rounded up, as Explorer does.
    int places = v < 10 ? 2 : v < 100 ? 1 : 0;
    double scale = std::pow(10.0, places);
    wchar_t b[32];
    swprintf_s(b, L"%.*f %s", places, std::floor(v * scale) / scale, units[u]);
    return b;
}

std::wstring grouped(uint64_t n) {
    std::wstring s = std::to_wstring(n);
    for (int i = (int)s.size() - 3; i > 0; i -= 3) s.insert(i, L",");
    return s;
}

std::wstring ago(uint32_t when) {
    auto now = (uint32_t)time(nullptr);
    uint32_t m = when < now ? (now - when) / 60 : 0;
    if (m < 1) return L"Just now";
    if (m < 60) return std::to_wstring(m) + L" min ago";
    if (m < 1440) return std::to_wstring(m / 60) + L" h ago";
    if (m < 2880) return L"Yesterday";
    if (m < 1440 * 30) return std::to_wstring(m / 1440) + L" days ago";
    time_t t = when;
    tm l;
    localtime_s(&l, &t);
    wchar_t b[32];
    wcsftime(b, 32, L"%b %e, %Y", &l);
    return b;
}

// Whether any of it can be seen, also while another window is the active one.
bool seen(HWND h) {
    HWND root = GetAncestor(h, GA_ROOT);
    RECT r;
    if (!IsWindowVisible(h) || IsIconic(root) || !GetWindowRect(h, &r)) return false;
    if (GetForegroundWindow() == root) return true;
    for (int i = 1; i < 6; i++)
        for (int j = 1; j < 6; j++) {
            HWND at = WindowFromPoint({r.left + (r.right - r.left) * i / 6, r.top + (r.bottom - r.top) * j / 6});
            if (at && GetAncestor(at, GA_ROOT) == root) return true;
        }
    return false;
}

class View {
public:
    View(HWND hwnd, const FexHost& host)
        : m_hwnd(hwnd), m_host(host), m_data([hwnd] { PostMessageW(hwnd, WM_DATA, 0, 0); }, [hwnd] { return seen(hwnd); }) {
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, m_d2d.put());
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (::IUnknown**)m_write.put_void());
    }

    LRESULT handle(UINT m, WPARAM w, LPARAM l) {
        switch (m) {
            case WM_SIZE:
                // Drawn at once: a paint that waits its turn shows as a jerk.
                RedrawWindow(m_hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
                return 0;
            case WM_NAMED: named(w != 0); return 0;
            case WM_PIN: {
                std::unique_ptr<std::wstring> path((std::wstring*)l);
                pin({*path});
                return 0;
            }
            case WM_UNKEPT:
                m_unkept = true;
                InvalidateRect(m_hwnd, nullptr, FALSE);
                return 0;
            case WM_CTLCOLOREDIT: {
                const bool dark = m_p.bg < 0x808080;
                SetTextColor((HDC)w, dark ? 0xFFFFFF : 0);
                SetBkColor((HDC)w, dark ? 0x1E1E1E : 0xFFFFFF);
                static HBRUSH d = CreateSolidBrush(0x1E1E1E), b = CreateSolidBrush(0xFFFFFF);
                return (LRESULT)(dark ? d : b);
            }
            case WM_DATA: report(); [[fallthrough]];
            case WM_SETTINGCHANGE: m_looked = m == WM_SETTINGCHANGE ? 0 : m_looked; [[fallthrough]];
            case WM_DPICHANGED_AFTERPARENT:
                InvalidateRect(m_hwnd, nullptr, FALSE);
                return 0;
            case WM_TIMER:
                if (w == BusyTimer) {
                    KillTimer(m_hwnd, BusyTimer);
                    InvalidateRect(m_hwnd, nullptr, FALSE);
                    return 0;
                }
                if (w == OpenTimer) return opening(), 0;
                if (w == ReadTimer) {
                    // Drawing asks for the next one, and stops once nothing is read.
                    if (!seen(m_hwnd)) return SetTimer(m_hwnd, ReadTimer, 700, nullptr), 0;
                    KillTimer(m_hwnd, ReadTimer);
                    InvalidateRect(m_hwnd, nullptr, FALSE);
                    return 0;
                }
                if (w == GrabTimer) return edge(), 0;
                if (w != SayTimer) break;
                KillTimer(m_hwnd, SayTimer);
                m_said.clear();
                InvalidateRect(m_hwnd, nullptr, FALSE);
                return 0;
            case WM_ERASEBKGND: return 1;
            case WM_PAINT: {
                PAINTSTRUCT p;
                BeginPaint(m_hwnd, &p);
                paint();
                EndPaint(m_hwnd, &p);
                return 0;
            }
            case WM_MOUSEMOVE: {
                if (!(w & MK_LBUTTON)) release(), m_mayDrag = false;
                if (m_mayDrag) {
                    auto p = point(l);
                    if (std::abs(p.x - m_pressAt.x) < 5 && std::abs(p.y - m_pressAt.y) < 5) return 0;
                    m_mayDrag = m_pressed = false;
                    m_late = 0;
                    m_down = -1;
                    act(FexDrag);
                    return 0;
                }
                if (!m_grab.empty()) return dragTo(point(l)), 0;
                if (m_barHeld) {
                    dragBar(point(l).y);
                    return 0;
                }
                if (bool on = overBar(point(l)); on != m_barHot) m_barHot = on, InvalidateRect(m_hwnd, nullptr, FALSE);
                if (m_sliding) {
                    slide(point(l).x);
                    return 0;
                }
                if (!m_tracking) {
                    TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, m_hwnd, 0};
                    m_tracking = TrackMouseEvent(&t);
                }
                hover(point(l));
                return 0;
            }
            case WM_MOUSELEAVE:
                m_tracking = false;
                release();
                if (std::exchange(m_barHot, false)) InvalidateRect(m_hwnd, nullptr, FALSE);
                hover({-1, -1});
                return 0;
            case WM_MOUSEWHEEL:
                if (POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)}; m_side && m_query.empty() && ScreenToClient(m_hwnd, &p) && p.x * 96.0f / GetDpiForWindow(m_hwnd) >= m_sideFrom) {
                    m_sideScroll = std::clamp(m_sideScroll - GET_WHEEL_DELTA_WPARAM(w) / 120.0f * 70, 0.0f, std::max(0.0f, m_sideTall - m_viewHeight + 90));
                    InvalidateRect(m_hwnd, nullptr, FALSE);
                    return 0;
                }
                if (!m_query.empty() && GET_KEYSTATE_WPARAM(w) & MK_CONTROL) {
                    int step = style().look == List ? 8 : 20;
                    resize(extent() + (GET_WHEEL_DELTA_WPARAM(w) > 0 ? step : -step));
                    keep();
                    return 0;
                }
                scroll(m_scroll - GET_WHEEL_DELTA_WPARAM(w) / 120.0f * 90);
                return 0;
            case WM_LBUTTONDBLCLK:
                if (int at = hit(point(l)); at >= 0 && m_spots[at].file && !m_host.choose && !(w & (MK_CONTROL | MK_SHIFT))) {
                    m_down = -1;
                    // When one click opens, the first of the two did.
                    if (!settings::get(settings::Click)) run(Spot(m_spots[at]));
                    return 0;
                }
                if (m_host.choose) {
                    int at = hit(point(l));
                    if (at >= 0 && m_spots[at].what == Do::Launch) {
                        m_down = -1;
                        m_host.choose(m_host.context, std::wstring(m_spots[at].arg).c_str(), TRUE);
                        return 0;
                    }
                }
                [[fallthrough]];
            case WM_LBUTTONDOWN:
                SetFocus(m_hwnd);
                if (point(l).y >= m_viewHeight && hit(point(l)) < 0) {  // The status line is only read.
                    m_down = -1;
                    return 0;
                }
                if (auto p = point(l); overBar(p)) {
                    // Beside the handle, the handle comes to the mouse.
                    auto b = bar();
                    m_barGrip = p.y >= b.top && p.y <= b.top + b.tall ? p.y - b.top : b.tall / 2;
                    m_barHeld = true;
                    m_down = -1;
                    SetCapture(m_hwnd);
                    dragBar(p.y);
                    return 0;
                }
                m_down = hit(point(l));
                if (m_down >= 0 && (m_spots[m_down].what == Do::GrabSection || m_spots[m_down].what == Do::GrabCard)) {
                    m_grab = m_spots[m_down].arg;
                    m_grabCard = m_spots[m_down].what == Do::GrabCard;
                    m_down = -1;
                    SetCapture(m_hwnd);
                    SetTimer(m_hwnd, GrabTimer, 30, nullptr);
                    InvalidateRect(m_hwnd, nullptr, FALSE);
                    return 0;
                }
                m_pressed = true;
                m_pressAt = point(l);
                InvalidateRect(m_hwnd, nullptr, FALSE);
                if (!m_host.choose) {
                    if (m_down >= 0 && m_spots[m_down].file) {
                        press(Spot(m_spots[m_down]), w & MK_CONTROL, w & MK_SHIFT);
                        return 0;
                    }
                    if (m_down < 0 && !(w & (MK_CONTROL | MK_SHIFT))) unpick();
                }
                if (m_down >= 0 && m_spots[m_down].what == Do::Slide) {
                    m_sliding = true;
                    m_down = -1;
                    SetCapture(m_hwnd);
                    slide(point(l).x);
                }
                return 0;
            case WM_CAPTURECHANGED:
                if (!m_grab.empty()) {
                    m_grab.clear();
                    KillTimer(m_hwnd, GrabTimer);
                    if (std::exchange(m_moved, false)) keepLayout();
                    InvalidateRect(m_hwnd, nullptr, FALSE);
                }
                if (std::exchange(m_barHeld, false)) InvalidateRect(m_hwnd, nullptr, FALSE);
                if (std::exchange(m_sliding, false)) keep();
                return 0;
            case WM_XBUTTONUP:
                if (!m_own || inBin() || GET_XBUTTON_WPARAM(w) != XBUTTON1) break;
                setQuery(L"");
                return TRUE;
            case WM_SYSKEYDOWN:
                if (!m_own || inBin() || w != VK_LEFT) break;
                setQuery(L"");
                return 0;
            case WM_LBUTTONUP: {
                release();
                m_mayDrag = false;
                if (int late = std::exchange(m_late, 0)) {
                    // Pressed on what was already selected, and not dragged.
                    if (late == 1) m_picked = {m_anchor};
                    else m_picked.erase(m_anchor);
                    InvalidateRect(m_hwnd, nullptr, FALSE);
                }
                if (m_sliding || m_barHeld || !m_grab.empty()) {
                    ReleaseCapture();
                    return 0;
                }
                int at = hit(point(l));
                if (at >= 0 && at == std::exchange(m_down, -1) && (m_host.choose || !m_spots[at].file || (settings::get(settings::Click) && !(w & (MK_CONTROL | MK_SHIFT))))) run(Spot(m_spots[at]));
                return 0;
            }
            case WM_RBUTTONUP: {
                int at = hit(point(l));
                if (at < 0) return 0;
                Spot s = m_spots[at];
                // On "Show in folder" the menu is still the file's.
                if (s.what == Do::Reveal)
                    for (auto& o : m_spots)
                        if (o.row == s.row && o.what != Do::Reveal && o.at.top <= s.at.top && o.at.bottom >= s.at.bottom && (o.what == Do::Go || o.what == Do::Launch)) s = Spot(o);
                if (s.file && !m_host.choose) {
                    if (!m_picked.count(s.arg)) press(s, false, false), m_mayDrag = false, m_late = 0;
                    InvalidateRect(m_hwnd, nullptr, FALSE);
                    if (chosen().size() > 1) {
                        POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
                        ClientToScreen(m_hwnd, &p);
                        act(FexMenu, p);
                        return 0;
                    }
                }
                if (s.what == Do::Pin) s.what = s.arg[0] == L'd' ? Do::Go : Do::Launch, s.arg = s.arg.substr(1);
                if (s.what == Do::Drive || s.what == Do::Go || s.what == Do::Launch) {
                    POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
                    ClientToScreen(m_hwnd, &p);
                    m_host.menu(m_host.context, s.arg.c_str(), s.what == Do::Drive ? FexDrive : s.what == Do::Go ? FexFolder : FexFile, p);
                }
                return 0;
            }
            case WM_SETCURSOR: SetCursor(LoadCursorW(nullptr, m_opening.empty() ? IDC_ARROW : IDC_APPSTARTING)); return TRUE;
            case WM_SETFOCUS:
                if (!m_cut.empty()) moved();
                break;
            case WM_CREATE:
                m_drops = winrt::make_self<Drops>();
                m_drops->takes = [this](POINT p) {
                    if (!ScreenToClient(m_hwnd, &p)) return false;
                    const float k = 96.0f / GetDpiForWindow(m_hwnd);
                    for (auto& [id, at] : m_sections)
                        if (id == L"pin" && m_query.empty() && p.x * k >= at.left && p.x * k < at.right && p.y * k >= at.top && p.y * k < at.bottom) return true;
                    return false;
                };
                m_drops->take = [this](auto& all) { pin(all); };
                RegisterDragDrop(m_hwnd, m_drops.get());
                break;
            case WM_DESTROY:
                RevokeDragDrop(m_hwnd);
                if (m_drops) m_drops->takes = nullptr, m_drops->take = nullptr;
                m_edit = nullptr;
                if (m_editFont) DeleteObject(std::exchange(m_editFont, nullptr));
                break;
            case WM_GETDLGCODE: return DLGC_WANTARROWS;
            case WM_KEYDOWN:
                if (key((UINT)w)) return 0;
                break;
        }
        return DefWindowProcW(m_hwnd, m, w, l);
    }

    void query(const wchar_t* q, const wchar_t* folder) {
        std::wstring f = folder ? folder : L"", s = q ? q : L"";
        // A category or a "See all" is a page of its own. The empty search box
        // has nothing to say about it.
        if (m_own && s.empty() && f == m_folder) return;
        m_own = false;
        if (f != m_folder) m_reach = f.empty() ? L"pc" : L"here";
        if (s == m_query && f == m_folder) return;
        m_folder = f;
        m_query = s;
        forget();
        m_status.clear();
        m_scroll = 0;
        m_row = 0;
        ask();
        report();
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    // Left, right and Backspace belong to the search box while it's in use.
    bool key(UINT k) {
        const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
        if (inBin() && k == VK_SPACE) return quickLook(), true;
        if (m_editing && k == VK_ESCAPE) return editHome(false), true;
        if (!m_look.empty()) {
            if (k == VK_ESCAPE) return shutLook(), true;
            if (k == VK_UP || k == VK_DOWN) k = k == VK_UP ? VK_LEFT : VK_RIGHT;
        }
        if (!m_host.choose) {
            const bool some = !chosen().empty();
            if (ctrl && k == 'A') return pickAll(), true;
            if (k == VK_ESCAPE && some) return unpick(), true;
            if (ctrl && k == 'C') return some && (act(FexCopy), true);
            if (ctrl && k == 'X') return some && (act(FexCut), true);
            if (k == VK_DELETE) return some && (act(shift ? FexErase : FexDelete), true);
            if (k == VK_F2) return rename(), true;
            if (k == VK_RETURN && some && !m_keyed) return openPicked(), true;
        }
        if (m_query.empty()) return false;
        if (inBin() && (k == VK_BACK || k == VK_ESCAPE)) return false;
        if (m_own && (k == VK_BACK || k == VK_ESCAPE)) return setQuery(L""), true;
        auto f = m_data.found();
        int n = std::min(m_rows, f ? (int)f->rows.size() : 0), to = m_row;
        if (!n) return false;
        if (k == VK_RETURN) {
            auto& row = f->rows[std::clamp(m_row, 0, n - 1)];
            if (m_host.choose && !row.dir) m_host.choose(m_host.context, std::wstring(row.path).c_str(), TRUE);
            else run({{}, row.dir ? Do::Go : Do::Launch, row.path, m_row});
            return true;
        }
        if (k == VK_LEFT && (m_own || GetFocus() == m_hwnd)) to--;
        else if (k == VK_RIGHT && (m_own || GetFocus() == m_hwnd)) to++;
        else if (k == VK_UP || k == VK_DOWN) {
            int step = k == VK_DOWN ? 1 : -1, at = bandOf(m_row), next = at + step;
            while (next >= 0 && next < (int)m_bands.size() && !m_bands[next].count) next += step;
            if (at < 0 || next < 0 || next >= (int)m_bands.size()) return true;
            to = m_bands[next].first + std::min(m_row - m_bands[at].first, m_bands[next].count - 1);
        } else return false;
        m_row = std::clamp(to, 0, n - 1);
        if (!m_host.choose && (m_own || GetFocus() == m_hwnd)) {
            auto& path = f->rows[m_row].path;
            if (shift) extend(path);
            else m_picked = {path};
            m_anchor = path;
            if (!m_look.empty()) m_look = path;
        }
        m_keyed = m_reveal = true;
        InvalidateRect(m_hwnd, nullptr, FALSE);
        return true;
    }
    bool inBin() const { return m_own && m_query.rfind(L"bin:", 0) == 0; }
    void showBin(const wchar_t* text) {
        const std::wstring q = std::wstring(L"bin:") + (text ? text : L"");
        if (m_own && m_query == q) return;
        const bool fresh = !inBin();
        m_own = m_wasOwn = true;
        m_query = q;
        m_folder.clear();
        forget();
        if (fresh) m_binKind = 0;
        m_scroll = 0;
        m_row = 0;
        m_want = 1000;
        m_bands.clear();
        m_keyed = false;
        m_status.clear();
        ask();
        report();
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    void quickLook() {
        if (!m_look.empty()) return shutLook();
        auto all = chosen();
        auto f = m_data.found();
        if (all.empty() && f && f->query == m_query && !f->rows.empty()) {
            m_picked = {f->rows[0].path};
            m_anchor = f->rows[0].path;
            m_row = 0;
        }
        m_look = m_anchor;
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    void refresh() {
        m_data.refresh();
        if (!m_query.empty()) m_data.again();
    }
    void gone(const wchar_t* list) {
        std::vector<std::wstring> all;
        for (; *list; list += wcslen(list) + 1) all.push_back(list);
        for (auto& p : all) m_picked.erase(p);
        m_data.gone(all);
    }
    // Cut files are moved when they are pasted, somewhere else.
    void moved() {
        std::wstring away;
        std::erase_if(m_cut, [&](auto& p) {
            if (GetDriveTypeW((p.substr(0, 2) + L"\\").c_str()) == DRIVE_REMOTE || GetFileAttributesW((L"\\\\?\\" + p).c_str()) != INVALID_FILE_ATTRIBUTES) return false;
            away += p, away += L'\0';
            return true;
        });
        if (!away.empty()) gone((away += L'\0').c_str());
    }
    void open(const wchar_t* q) { setQuery(q); }
    void drivesOnly(bool only) {
        if (std::exchange(m_drivesOnly, only) == only) return;
        m_scroll = 0;
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    void picker(const wchar_t* only, bool dark) {
        m_dark = dark;
        m_looked = 0;
        if (m_only != only) {
            m_only = only;
            m_data.only(only);
            m_laid = nullptr;
            ask();
        }
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    bool state(wchar_t* query, int size, wchar_t* name, int nameSize, BOOL* own) const {
        if (inBin()) return false;  // A folder of its own, that history knows.
        wcsncpy_s(query, size, m_query.c_str(), _TRUNCATE);
        // The tab says "All Videos"; New files and Recently opened stay as they are.
        const std::wstring called = !m_own ? m_query : (m_query.rfind(L"type:", 0) == 0 ? L"All " : L"") + std::wstring(about().name);
        wcsncpy_s(name, nameSize, called.c_str(), _TRUNCATE);
        *own = m_own;
        return !m_query.empty();
    }
    void host(const FexHost* h) {
        static const FexHost none{nullptr, [](void*, const wchar_t*) {}, [](void*, const wchar_t*) {}, nullptr, [](void*, const wchar_t*) {},
                                  [](void*, const wchar_t*, FexItem, POINT) {}, [](void*) {}, [](void*, const wchar_t*) {}, [](void*) {}, [](void*) {}, [](void*, const wchar_t*) {}};
        m_host = h ? *h : none;
        if (!h && m_own) m_own = m_wasOwn = false, m_query.clear();
        m_down = -1;
        forget();
    }
    void say(const wchar_t* text) {
        opened();
        m_said = text;
        SetTimer(m_hwnd, SayTimer, std::max<UINT>(2500, (UINT)m_said.size() * 90), nullptr);
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

private:
    using Rect = D2D1_RECT_F;

    D2D1_POINT_2F point(LPARAM l) const {
        float k = 96.0f / GetDpiForWindow(m_hwnd);
        return {GET_X_LPARAM(l) * k, GET_Y_LPARAM(l) * k};
    }
    int hit(D2D1_POINT_2F p) const {
        for (int i = (int)m_spots.size() - 1; i >= 0; i--) {
            auto& r = m_spots[i].at;
            if (p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom) return i;
        }
        return -1;
    }
    // Selecting. The lists as they are on the page now: what isn't in them any
    // more is never acted on, even if it was selected before.
    std::vector<const std::vector<Row>*> lists() {
        std::vector<const std::vector<Row>*> out;
        m_heldFound = m_data.found();
        m_heldHome = m_data.home();
        if (m_query.empty()) {
            if (m_heldHome && !m_drivesOnly) {
                auto part = [&](const wchar_t* id, const std::vector<Row>& all, std::vector<Row>& held) {
                    if (m_shut.count(id) || m_editing || (ownLayout() && m_layout.hidden.count(id))) return;
                    held = all;
                    if (ownLayout() && held.size() > (size_t)m_layout.rowsOf(id)) held.resize(m_layout.rowsOf(id));
                    out.push_back(&held);
                };
                part(L"new", m_heldHome->fresh, m_heldNew);
                part(L"rec", m_heldHome->opened, m_heldRecent);
            }
        } else if (m_heldFound && m_heldFound->query == m_query) out.push_back(&m_heldFound->rows);
        return out;
    }
    std::vector<const Row*> chosen() {
        std::vector<const Row*> out;
        if (m_picked.empty()) return out;
        std::unordered_set<std::wstring_view> had;
        for (auto* list : lists())
            for (auto& r : *list)
                if (m_picked.count(r.path) && had.insert(r.path).second) out.push_back(&r);
        return out;
    }
    void shutLook() {
        m_look.clear();
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    void forget() {
        m_look.clear();
        if (m_edit) named(false);
        m_picked.clear();
        m_anchor.clear();
        m_mayDrag = false;
        m_late = 0;
    }
    void unpick() {
        if (m_picked.empty()) return;
        forget();
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    void pickAll() {
        for (auto* list : lists())
            for (auto& r : *list) m_picked.insert(r.path);
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    // As in Filet (RangeSelect.kt): from the last one touched to this one, added
    // to what is selected. This one is where the next range starts.
    void extend(const std::wstring& to) {
        m_picked.insert(to);
        for (auto* list : lists()) {
            auto at = [&](const std::wstring& p) { return std::find_if(list->begin(), list->end(), [&](auto& r) { return r.path == p; }); };
            auto a = at(m_anchor), b = at(to);
            if (m_anchor.empty() || a == list->end() || b == list->end()) continue;
            if (b < a) std::swap(a, b);
            for (; a <= b && a != list->end(); ++a) m_picked.insert(a->path);
            return;
        }
    }
    void press(const Spot& s, bool ctrl, bool shift) {
        const bool had = m_picked.count(s.arg) != 0;
        if (shift) extend(s.arg);
        else if (ctrl && had) m_late = 2;
        else if (ctrl) m_picked.insert(s.arg);
        else if (had) m_late = 1;
        else m_picked = {s.arg};
        m_anchor = s.arg;
        m_mayDrag = true;
        if (s.row >= 0) m_row = s.row;
        m_keyed = false;
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    void act(FexAct what, POINT at = {}) {
        std::wstring paths;
        if (what == FexCut || what == FexCopy) m_cut.clear();
        for (auto* r : chosen()) {
            paths += r->path, paths += L'\0';
            if (what == FexCut && r->path.size() > 2 && r->path[1] == L':') m_cut.push_back(r->path);
        }
        if (paths.empty() || !m_host.act) return;
        paths += L'\0';
        m_host.act(m_host.context, what, paths.c_str(), at);  // Last: the page may be gone after it.
    }
public:
    // A box over the name, as in Explorer's own lists.
    void rename() {
        if (m_edit || inBin()) return;
        auto all = chosen();
        if (all.empty()) return;
        const Row* row = all[0];
        for (auto* r : all)
            if (r->path == m_anchor) row = r;
        auto at = std::find_if(m_spots.begin(), m_spots.end(), [&](auto& s) { return s.file && s.arg == row->path; });
        if (at == m_spots.end()) return;
        const float k = GetDpiForWindow(m_hwnd) / 96.0f;
        Rect r = at->at;
        if (at->tile) r = {r.left + 2, r.bottom - 26, r.right - 2, r.bottom - 2};
        else {
            const float mid = (r.top + r.bottom) / 2, side = r.bottom - r.top - 12;
            r = {r.left + 8 + side, mid - 20, std::min(r.right - 8, r.left + 8 + side + 420), mid + 3};
        }
        m_renaming.clear();
        for (auto* one : all) m_renaming += one->path, m_renaming += L'\0';
        m_renaming += L'\0';
        m_wasNamed = row->name;
        m_edit = CreateWindowExW(0, L"EDIT", row->name.c_str(), WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, (int)(r.left * k), (int)(r.top * k),
                                 (int)((r.right - r.left) * k), (int)((r.bottom - r.top) * k), m_hwnd, nullptr, nullptr, nullptr);
        if (!m_edit) return;
        if (!m_editFont) m_editFont = CreateFontW(-(int)(13 * k), 0, 0, 0, 400, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI Variable Text");
        SendMessageW(m_edit, WM_SETFONT, (WPARAM)m_editFont, TRUE);
        SetWindowSubclass(m_edit, [](HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) -> LRESULT {
            HWND page = GetParent(h);
            if (m == WM_KEYDOWN && (w == VK_RETURN || w == VK_ESCAPE)) return PostMessageW(page, WM_NAMED, w == VK_RETURN, 0), 0;
            if (m == WM_CHAR && (w == VK_RETURN || w == VK_ESCAPE)) return 0;
            if (m == WM_KILLFOCUS) PostMessageW(page, WM_NAMED, 1, 0);
            return DefSubclassProc(h, m, w, l);
        }, 1, 0);
        const size_t dot = row->dir ? std::wstring::npos : row->name.rfind(L'.');
        SetFocus(m_edit);
        SendMessageW(m_edit, EM_SETSEL, 0, dot == std::wstring::npos || !dot ? -1 : (LPARAM)dot);
    }

private:
    void named(bool keep) {
        HWND edit = std::exchange(m_edit, nullptr);
        if (!edit) return;
        wchar_t name[512];
        GetWindowTextW(edit, name, 512);
        if (GetFocus() == edit) SetFocus(m_hwnd);
        DestroyWindow(edit);
        std::wstring to = name;
        while (!to.empty() && (to.back() == L' ' || to.back() == L'.')) to.pop_back();
        if (!keep || to.empty() || to == m_wasNamed) return;
        if (to.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) return say(L"A name can't have any of these: \\ / : * ? \" < > |");
        std::wstring list = to + L'\0' + m_renaming;
        if (m_host.act) m_host.act(m_host.context, FexRename, list.c_str(), {});
    }
    void openPicked() {
        std::vector<Spot> all;
        for (auto* r : chosen()) all.push_back({{}, r->dir ? Do::Go : Do::Launch, r->path});
        if (all.size() == 1) return run(all[0]);
        int n = 0;
        for (auto& s : all)
            if (s.what == Do::Launch && n++ < 15) m_host.open(m_host.context, s.arg.c_str());
    }
    static std::wstring lowered(std::wstring s) {
        if (s == L"Just now" || s == L"Today" || s == L"Yesterday" || s == L"This week" || s.rfind(L"Earlier", 0) == 0) CharLowerBuffW(s.data(), 1);
        return s;
    }
    void put(settings::Id id, int value) {
        m_unkept = false;
        // Switched on, it starts, whatever was paused before.
        if (id == settings::Keep && value) crawl::pause(false);
        settings::set(id, value, [this, h = m_hwnd] { PostMessageW(h, WM_UNKEPT, 0, 0); });
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    // A button in the settings.
    void press(Rect r, const std::wstring& name, const wchar_t* arg, float foot, int kind = 0) {
        const bool dark = m_p.bg < 0x808080, over = hot(r);
        if (kind == 1) fill(r, over ? (dark ? 0x75D2FF : 0x1975C5) : m_p.accent, 5);
        else if (kind == 2) fill(r, over ? 0xD94C3D : 0xC42B1C, 5);
        else fill(r, over ? m_p.hover : m_p.token, 5), outline(r, m_p.line, 5);
        text(name, r, {.size = 11.5f, .weight = kind ? 600 : 400, .color = kind == 1 ? (dark ? 0x00141Eu : 0xFFFFFFu) : kind == 2 ? 0xFFFFFFu : m_p.text2, .align = 1});
        if (r.bottom < foot) spot(r, Do::Network, arg);
    }
    // What makes drives of phones, and where to get it.
    float toolNote(float left, float y, float edge, float foot) {
        if (m_tool.there && m_tool.running) {
            color(0x6CCB5F);
            m_target->FillEllipse({{left + 4, y + 6}, 3, 3}, m_brush.get());
            text(L"Connected to Filet Desktop Network Tool" + (m_tool.version.empty() ? L"" : L" " + m_tool.version), {left + 13, y - 2, edge, y + 14}, {.size = 11, .color = m_p.text3});
            return y + 20;
        }
        std::wstring says = m_tool.there ? L"Filet Desktop Network Tool is installed but closed. Open it and leave it running: your phones are drives here only while it is."
                                         : L"This needs Filet Desktop Network Tool, which is free. It makes each phone with Filet on your network a drive here.\n1. Get it and install it.\n2. Open it, and open Filet on your phone.\n3. Come back here. It's found by itself.";
        if (m_toolAt && GetTickCount64() - m_toolAt < 6000) says += m_tool.there ? L"\nLooked just now: still closed." : L"\nLooked just now: it isn't installed on this PC.";
        Style way{.size = 11, .color = m_p.text2, .lines = 12, .draw = false};
        const float tall = text(says, {left + 10, 0, edge - 10, 300}, way).height;
        const Rect box{left, y + 2, edge, y + 2 + tall + 52};
        fill(box, m_p.token, 6);
        way.draw = true;
        text(says, {left + 10, y + 10, edge - 10, y + 14 + tall}, way);
        press({left + 10, y + 18 + tall, left + 110, y + 44 + tall}, m_tool.there ? L"Open it" : L"Get it", m_tool.there ? L"tool" : L"get", foot, 1);
        press({left + 118, y + 18 + tall, left + 218, y + 44 + tall}, L"Look again", L"look", foot);
        return box.bottom + 6;
    }
    // The lists that show what is on phones, each on or off.
    float phonesIn(float left, float y, float edge, float foot) {
        using namespace settings;
        text(L"Show phone files in", {left, y + 4, edge, y + 21}, {.size = 12, .color = m_p.text});
        y += 27;
        int on = 0;
        for (int i = InPhotos; i <= InApps; i++) on += get((Id)i);
        float x = left;
        auto one = [&](const wchar_t* name, bool lit, const std::wstring& arg) {
            const float w = text(name, {0, 0, 200, 20}, {.size = 11.5f, .draw = false}).width + 20;
            if (x + w > edge) x = left, y += 31;
            const Rect r{x, y, x + w, y + 26};
            fill(r, lit ? m_p.chip : hot(r) ? m_p.hover : m_p.token, 13);
            outline(r, lit ? m_p.accent : m_p.line, 13);
            text(name, r, {.size = 11.5f, .color = lit ? m_p.chipText : m_p.text2, .align = 1});
            if (r.bottom < foot) spot(r, Do::Set, arg);
            x += w + 5;
        };
        auto of = [](int id) { return std::wstring(1, (wchar_t)(L'a' + id)) + (wchar_t)(L'0' + !get((Id)id)); };
        one(L"New files", get(InNew), of(InNew));
        one(L"All categories", on == 6, std::wstring(L"*") + (on == 6 ? L'0' : L'1'));
        x = left, y += 31;
        constexpr const wchar_t* Names[] = {L"Photos", L"Videos", L"Audio", L"Documents", L"Archives", L"Apps"};
        for (int i = 0; i < 6; i++) one(Names[i], get((Id)(InPhotos + i)), of(InPhotos + i));
        return y + 33;
    }
    // The saved index itself.
    void index(float left, float& y, float edge, float foot) {
        const bool shut = m_sideShut.count(L"Index") != 0;
        glyph(shut ? 0xE76C : 0xE70D, {left, y, left + 12, y + 34}, 9, m_p.text2);
        text(L"Index", {left + 19, y, edge, y + 34}, {.size = 12.5f, .weight = 600, .color = m_p.text});
        if (y + 34 < foot) spot({left, y, edge, y + 34}, Do::Group, L"Index");
        y += 36;
        if (!shut) {
            uint64_t far_ = 0;
            for (auto& d : m_network) far_ += d.files;
            const std::wstring says = m_sure ? L"Delete the saved list of names? Your files aren't touched. Search gets slower and categories stay empty until you build it again."
                                      : m_off ? L"Deleted. Nothing is read or kept until you build it again. Categories and quick search need it."
                                              : grouped(m_data.status().files) + L" files on this PC" + (far_ ? L" and " + grouped(far_) + L" on Filet drives" : L"") + L". Only names, sizes and dates are kept, never what's in a file.";
            Style way{.size = 11, .color = m_sure ? m_p.text : m_p.text3, .lines = 6, .draw = false};
            const float tall = text(says, {left, 0, edge, 300}, way).height, half = (edge - left - 8) / 2;
            way.draw = true;
            text(says, {left, y, edge, y + tall + 4}, way);
            y += tall + 9;
            const Rect a{left, y, left + half, y + 27}, b{left + half + 8, y, edge, y + 27};
            if (m_sure) press(a, L"Keep it", L"no", foot), press(b, L"Delete it", L"erase", foot, 2);
            else press(a, L"Open index folder", L"folder", foot), press(b, m_off ? L"Build the index" : L"Delete index\u2026", m_off ? L"build" : L"delete", foot, m_off);
            y += 34;
        }
        y += 6;
        fill({left, y, edge, y + 1}, m_p.edge);
        y += 5;
    }
    // What the chosen time means, and how long the drives really take.
    float everyNote(float left, float y, float edge) {
        static constexpr const wchar_t* Means[] = {
            L"Freshest. New photos show up within the hour, but a slow phone may be read almost nonstop. Uses the most battery and Wi-Fi. Pick it for phones that are often charging.",
            L"A good middle, about 4 reads a day. New photos can take up to 6 hours to show up. Pick it if you aren't sure.",
            L"Gentle, about 2 reads a day. New photos can take half a day to show up. Pick it for a slow phone or a weak battery.",
            L"Lightest, one read a day. New photos can take a day to show up. Pick it if you rarely look for new ones."};
        const int every = settings::get(settings::Every);
        const std::wstring says = std::wstring(Means[every]) + L"\nFolders you open update right away with any of these.";
        Style fine_{.size = 11, .color = m_p.text2, .lines = 9, .draw = false};
        const float tall = text(says, {left + 10, 0, edge - 10, 400}, fine_).height;
        std::vector<std::pair<std::wstring, bool>> took;
        for (auto& d : m_network)
            if (d.done && !d.never) {
                const bool slow = d.took * 2 > settings::EverySeconds[every];
                took.push_back({std::wstring{d.letter, L':'} + L" took " + lasting(d.took) + (d.had ? L", " + folders(d.had) : L"") + (slow ? L" \u00B7 pick a longer time" : L""), slow});
            }
        const Rect box{left, y + 2, edge, y + 2 + tall + 16 + took.size() * 17};
        fill(box, m_p.token, 6);
        fine_.draw = true;
        text(says, {left + 10, y + 10, edge - 10, y + 10 + tall + 4}, fine_);
        float at = y + 12 + tall;
        for (auto& [line, slow] : took) text(line, {left + 10, at, edge - 10, at + 16}, {.size = 11, .color = slow ? 0xFCA311 : m_p.text3}), at += 17;
        return box.bottom + 6;
    }
    // The settings, beside the home page. Windhawk shows the same ones.
    void panel(float x, float right) {
        m_onSide = true;
        const float clip = std::exchange(m_clipTop, 0.0f), foot = m_viewHeight - 40;
        const bool dark = m_p.bg < 0x808080;
        fill({x, 0, right, m_viewHeight}, dark ? 0x1D1D1D : 0xFBFBFB);
        spot({x, 0, right, m_viewHeight}, Do::None, L"");
        m_target->PushAxisAlignedClip({x, 46, right, foot}, D2D1_ANTIALIAS_MODE_ALIASED);
        m_clipTop = 46;
        const float left = x + 14, edge = right - 16;
        float y = 50 - m_sideScroll;
        using namespace settings;
        struct Item { Id id; const wchar_t *name, *note; const wchar_t* words[4]; };
        static constexpr Item home[] = {{Fill, L"Fill the empty space", L"Cards get wider so every row is full"}, {OpenHome, L"Explorer opens to Home"}, {Pc, L"Filet view in This PC"}};
        static constexpr Item pages[] = {{Categories, L"Categories", L"Photos, Videos and so on"}, {settings::Bin, L"Recycle Bin", L"Previews, search and quick look"}, {Search, L"Instant search", L"Results from every drive"}};
        static constexpr Item files[] = {{Click, L"One click on a file", nullptr, {L"Selects", L"Opens"}}, {Shift, L"Filet-style Shift", L"From the last file, also on the desktop"}, {Menu, L"Right-click menu", nullptr, {L"Windows", L"Simple"}}, {Video, L"Video previews with ffmpeg", L"Used only when it is on this PC"}};
        static constexpr Item drives[] = {{Net, L"Check network drives first", L"A dead drive can't freeze the others"},
                                          {Keep, L"Keep Filet drives indexed", L"Your phones, so they're searched at once"},
                                          {Every, L"Read again every", nullptr, {L"1 h", L"6 h", L"12 h", L"1 day"}}};
        static constexpr Item tabs[] = {{Tabs, L"Browser-like tabs in Explorer"}};
        auto group = [&](const wchar_t* name, const Item* items, size_t n) {
            const bool shut = m_sideShut.count(name) != 0;
            glyph(shut ? 0xE76C : 0xE70D, {left, y, left + 12, y + 34}, 9, m_p.text2);
            text(name, {left + 19, y, edge, y + 34}, {.size = 12.5f, .weight = 600, .color = m_p.text});
            if (y + 34 < foot) spot({left, y, edge, y + 34}, Do::Group, name);
            y += 36;
            if (items == home && !shut && ownLayout()) {
                text(L"Edit Home", {left, y + 4, edge - 60, y + 21}, {.size = 12, .color = m_p.text});
                text(L"Move, hide, resize and pin", {left, y + 21, edge - 60, y + 37}, {.size = 11, .color = m_p.text3});
                if (y + 36 < foot && y > 30) push(edge, y + 21, m_editing ? L"Done" : L"Edit", 0, Do::EditHome, m_editing ? L"0" : L"", true);
                y += 43;
            }
            for (size_t i = 0; i < n && !shut; i++) {
                auto& it = items[i];
                const bool locked = it.id == Keep && !m_tool.there;  // Nothing to read without it.
                if (it.id == Every && (!get(Keep) || !m_tool.there)) continue;
                const float tall = it.note ? 43.0f : 34.0f;
                const int on = get(it.id);
                const std::wstring key(1, (wchar_t)(L'a' + it.id));
                float end = edge;
                if (it.words[0]) {
                    for (int k = All[it.id].choices() - 1; k >= 0; k--) {
                        const float w = text(it.words[k], {0, 0, 200, 20}, {.size = 11.5f, .draw = false}).width + 20;
                        Rect r{end - w, y + tall / 2 - 13, end, y + tall / 2 + 13};
                        fill(r, on == k ? m_p.chip : hot(r) ? m_p.hover : m_p.token, 4);
                        outline(r, on == k ? m_p.accent : m_p.line, 4);
                        text(it.words[k], r, {.size = 11.5f, .color = on == k ? m_p.chipText : m_p.text2, .align = 1});
                        if (r.bottom < foot) spot(r, Do::Set, key + (wchar_t)(L'0' + k));
                        end -= w - 1;
                    }
                } else {
                    Rect r{edge - 38, y + tall / 2 - 10, edge, y + tall / 2 + 10};
                    const bool over = !locked && hot({left, y, edge, y + tall});
                    if (on) fill(r, locked ? m_p.track : m_p.accent, 10);
                    else outline(r, locked ? m_p.track : over ? m_p.text2 : m_p.text3, 10);
                    color(on ? (dark ? 0x00141E : 0xFFFFFF) : m_p.text2);
                    m_target->FillEllipse({{on ? r.right - 10 : r.left + 10, y + tall / 2}, over ? 7.0f : 6.0f, over ? 7.0f : 6.0f}, m_brush.get());
                    // The whole line is the switch.
                    if (!locked && y + tall < foot + 14) spot({left, y, edge, std::min(y + tall, foot)}, Do::Set, key + (wchar_t)(L'0' + !on));
                    end = r.left;
                }
                const float mid = y + tall / 2;
                text(it.name, {left, it.note ? mid - 17 : mid - 9, end - 10, it.note ? mid : mid + 9}, {.size = 12, .color = m_p.text});
                if (it.note) text(it.note, {left, mid, end - 10, mid + 16}, {.size = 11, .color = m_p.text3});
                y += tall;
                if (it.id == Every) y = everyNote(left, y, edge);
                if (it.id == Keep) y = toolNote(left, y, edge, foot);
            }
            if (items == drives && !shut) {
                if (m_tool.there) y = phonesIn(left, y, edge, foot);
                y += 5;
                const bool busy = reading();
                Rect r{left, y, left + (edge - left - 8) / 2, y + 27};
                auto one = [&](const wchar_t* name, const wchar_t* arg, bool main) {
                    if (main) fill(r, hot(r) ? (dark ? 0x75D2FF : 0x1975C5) : m_p.accent, 5);
                    else fill(r, hot(r) ? m_p.hover : m_p.token, 5), outline(r, m_p.line, 5);
                    text(name, r, {.size = 11.5f, .weight = main ? 600 : 400, .color = main ? (dark ? 0x00141E : 0xFFFFFF) : m_p.text2, .align = 1});
                    if (r.bottom < foot) spot(r, Do::Network, arg);
                    r = {r.right + 8, y, edge, y + 27};
                };
                if (online() && m_tool.there && !m_off) {
                    one(L"Index all now", L"all", !busy && !m_paused);
                    if (busy || m_paused) one(busy ? L"Pause" : L"Resume", busy ? L"pause" : L"go", true);
                    y += 34;
                }
            }
            y += 6;
            fill({left, y, edge, y + 1}, m_p.edge);
            y += 5;
        };
        group(L"Home", home, std::size(home));
        group(L"Pages", pages, std::size(pages));
        group(L"Files", files, std::size(files));
        group(L"Drives", drives, std::size(drives));
        index(left, y, edge, foot);
        group(L"Tabs", tabs, std::size(tabs));
        Rect reset{left, y + 8, left + 128, y + 35};
        fill(reset, hot(reset) ? m_p.hover : m_p.token, 5);
        outline(reset, m_p.line, 5);
        text(L"Reset all settings", reset, {.size = 11.5f, .color = m_p.text2, .align = 1});
        if (reset.bottom < foot) spot(reset, Do::Defaults, L"");
        m_sideTall = y + 45 + m_sideScroll;
        m_target->PopAxisAlignedClip();
        m_clipTop = 0;
        fill({x, 0, x + 1, m_viewHeight}, m_p.edge);
        text(L"Settings", {left, 0, right - 50, 45}, {.size = 14, .weight = 600, .color = m_p.text});
        Rect shut{right - 40, 9, right - 12, 37};
        if (hot(shut)) fill(shut, m_p.hover, 5);
        glyph(0xE711, shut, 11, m_p.text2);
        spot(shut, Do::Gear, L"");
        fill({x, 45, right, 46}, m_p.edge);
        fill({x, foot, right, foot + 1}, m_p.edge);
        const bool kept = !m_unkept && inWindhawk();
        color(kept ? 0x6CCB5F : 0xFCA311);
        m_target->FillEllipse({{left + 4, foot + 20}, 4, 4}, m_brush.get());
        text(kept ? L"In sync with Windhawk" : L"Not saved. The index service can't be reached", {left + 16, foot, edge, m_viewHeight}, {.size = 11.5f, .color = m_p.text2});
        m_clipTop = clip;
        m_onSide = false;
    }

    // One file, large, over the list it is in.
    void look(float width) {
        if (m_look.empty()) return;
        auto f = m_data.found();
        const Row* row = nullptr;
        if (f && f->query == m_query && !f->rows.empty()) {
            for (size_t i = 0; i < f->rows.size(); i++)
                if (f->rows[i].path == m_look) row = &f->rows[i], m_lookAt = (int)i;
            // Restored or deleted from here: on to the next.
            if (!row) {
                m_lookAt = std::clamp(m_lookAt, 0, (int)f->rows.size() - 1);
                row = &f->rows[m_lookAt];
                m_look = m_anchor = row->path;
                m_picked = {m_look};
                m_row = m_lookAt;
            }
        }
        if (!row) return m_look.clear();
        m_onLook = true;
        const float clip = std::exchange(m_clipTop, 0.0f);
        m_brush->SetColor(D2D1::ColorF(0, .78f));
        m_target->FillRectangle({0, 0, width, m_viewHeight}, m_brush.get());
        spot({0, 0, width, m_viewHeight}, Do::Shut, L"");
        const float w = std::min(width - 60, 900.0f), h = m_viewHeight - 44, x = (width - w) / 2, y = 22;
        Rect box{x, y, x + w, y + h}, area{x + 1, y + 1, x + w - 1, y + h - 54};
        fill(box, m_p.card, 10);
        outline(box, m_p.line, 10);
        spot(box, Do::None, L"");
        std::shared_ptr<const Picture> p;
        if (!row->dir && row->kind >= 1 && row->kind <= 4) {
            p = m_thumbs.get(row->path, row->when, 512, row->kind == 2);
            if (!p) p = m_thumbs.other(row->path, row->when);
        }
        auto b = p && !p->pixels.empty() ? bitmapOf(p) : nullptr;
        const float cx = (area.left + area.right) / 2, cy = (area.top + area.bottom) / 2;
        if (b) {
            const float k = std::min((area.right - area.left - 20) / p->width, (area.bottom - area.top - 20) / p->height), hw = p->width * k / 2, hh = p->height * k / 2;
            m_target->DrawBitmap(b.get(), {cx - hw, cy - hh, cx + hw, cy + hh}, 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        } else if (row->dir || !appIcon({cx - 48, cy - 60, cx + 48, cy + 36}, *row)) {
            kindIcon({cx - 40, cy - 50, cx + 40, cy + 30}, row->dir ? 8 : row->kind);
        }
        if (!b) text(isMedia(*row) ? L"Making a preview\u2026 or this file has none." : L"No preview for this kind of file.", {area.left, cy + 48, area.right, cy + 70}, {.size = 12, .color = m_p.text3, .align = 1});
        float right = x + w - 12;
        static constexpr struct { const wchar_t *name, *arg; } Does[] = {{L"Delete for good", L"d"}, {L"Open", L"o"}, {L"Restore", L"r"}};
        for (auto& d : Does) {
            if (row->dir && d.arg[0] == L'o') continue;
            const float bw = text(d.name, {0, 0, 200, 20}, {.size = 12, .draw = false}).width + 24;
            Rect r{right - bw, y + h - 41, right, y + h - 13};
            fill(r, hot(r) ? m_p.hover : m_p.token, 5);
            outline(r, m_p.line, 5);
            text(d.name, r, {.size = 12, .color = d.arg[0] == L'd' ? (m_p.bg < 0x808080 ? 0xFF99A4 : 0xC42B1C) : m_p.text, .align = 1});
            spot(r, Do::Bin, d.arg);
            right -= bw + 7;
        }
        text(row->name, {x + 14, y + h - 46, right - 8, y + h - 27}, {.size = 13.5f, .weight = 600, .color = m_p.text});
        text(bytes(row->size) + L" \u00B7 deleted " + lowered(ago(row->when)) + L" \u00B7 from " + row->folder, {x + 14, y + h - 27, right - 8, y + h - 9}, {.size = 11.5f, .color = m_p.text3});
        m_clipTop = clip;
        m_onLook = false;
    }

    // Beside the count of files in the status line, as Explorer has it.
    std::wstring selected() {
        if (m_hot >= 0 && m_hot < (int)m_spots.size() && m_spots[m_hot].what == Do::Drive)
            if (auto places = m_data.places())
                for (auto& p : *places)
                    if (p.path == m_spots[m_hot].arg) {
                        std::wstring said = L"   |   " + p.name;
                        for (auto& d : m_network)
                            if (p.network && d.letter == p.path[0]) said += d.never ? L", never indexed" : d.state == crawl::Reading ? L", indexing, " + folders(d.folders) + L" so far" : d.done ? L", indexed " + lowered(ago((uint32_t)d.done)) : d.part ? L", partly indexed" : L", not indexed yet";
                        return said;
                    }
        auto all = chosen();
        if (inBin() && m_hot >= 0 && m_hot < (int)m_spots.size() && m_spots[m_hot].file && all.size() < 2) {
            // Where the one under the mouse was, which a tile doesn't say.
            if (auto f = m_data.found())
                for (auto& r : f->rows)
                    if (r.path == m_spots[m_hot].arg) return L"   |   " + r.name + L", from " + r.folder;
        }
        if (all.empty() || m_host.choose) return L"";
        uint64_t size = 0;
        for (auto* r : all) size += r->size;
        std::wstring said = L"   |   " + grouped(all.size());
        auto f = m_data.found();
        if (!m_query.empty() && f && f->total > f->rows.size() && all.size() == f->rows.size()) said += L" of " + grouped(f->total);
        said += all.size() == 1 ? L" item selected" : L" items selected";
        if (size) said += L"   " + bytes(size);
        return said;
    }

    // A place that was clicked and isn't there yet. A drive on a phone or a
    // network can take many seconds, and Explorer itself says nothing meanwhile.
    void opening() {
        const auto gone = GetTickCount64() - m_openingAt;
        // The page goes when the place opens. When it can't be, Explorer says so
        // in a box that the window waits for.
        if (m_opening.empty() || gone > 90000 || !IsWindowVisible(m_hwnd) || !IsWindowEnabled(GetAncestor(m_hwnd, GA_ROOT))) return opened();
        POINT c;
        if (GetCursorPos(&c) && WindowFromPoint(c) == m_hwnd) SetCursor(LoadCursorW(nullptr, IDC_APPSTARTING));
        if (gone > OpeningAfter) InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    void opened() {
        KillTimer(m_hwnd, OpenTimer);
        if (m_opening.empty()) return;
        m_opening.clear();
        POINT c;
        if (GetCursorPos(&c) && WindowFromPoint(c) == m_hwnd) SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    void release() {
        if (std::exchange(m_pressed, false)) InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    // The ground of a card: lighter with a clear edge under the mouse, and a
    // little smaller while it is pressed. What is on it goes in what is returned.
    Rect ground(Rect r, bool busy = false) {
        const bool over = hot(r), dark = m_p.bg < 0x808080;
        const bool held = over && m_pressed && m_pressAt.x >= r.left && m_pressAt.x < r.right && m_pressAt.y >= r.top && m_pressAt.y < r.bottom;
        if (held) r = {r.left + 2, r.top + 2, r.right - 2, r.bottom - 2};
        fill(r, held ? m_p.token : over ? (dark ? 0x303030 : 0xE9E9E9) : m_p.card, 8);
        outline(r, over || busy ? (dark ? 0x5C5C5C : 0xB4B4B4) : m_p.edge, 8);
        return r;
    }
    void hover(D2D1_POINT_2F p) {
        m_mouse = p;
        int at = hit(p);
        if (at != m_hot) InvalidateRect(m_hwnd, nullptr, FALSE);
        m_hot = at;
    }
    void scroll(float to) {
        if (m_edit) named(true);
        m_scroll = std::clamp(to, 0.0f, std::max(0.0f, m_height - m_shown));
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    // Phones and other network drives, as far as they are read into the index.
    std::wstring nameOf(wchar_t letter) const {
        if (auto places = m_data.places())
            for (auto& p : *places)
                if (p.path[0] == letter && p.path.size() == 3) return p.name;
        for (auto& d : m_network)
            if (d.letter == letter && !d.name.empty()) return d.name;
        return std::wstring{letter, L':'};
    }
    static std::wstring folders(uint32_t n) { return grouped(n) + (n == 1 ? L" folder" : L" folders"); }
    static std::wstring lasting(uint32_t seconds) {
        const uint32_t m = (seconds + 59) / 60;
        return seconds < 60 ? std::to_wstring(seconds) + L" s" : m < 60 ? std::to_wstring(m) + L" min" : std::to_wstring(m / 60) + L" h" + (m % 60 ? L" " + std::to_wstring(m % 60) + L" min" : L"");
    }
    bool wanted(const crawl::Drive& d) const { return !d.never && !d.offline && (d.want || (settings::get(settings::Keep) && !(d.held > d.done))); }
    bool online() const { return std::any_of(m_network.begin(), m_network.end(), [](auto& d) { return !d.offline; }); }
    bool reading() const { return !m_paused && std::any_of(m_network.begin(), m_network.end(), [](auto& d) { return d.state == crawl::Reading; }); }
    std::wstring networkLine() const {
        if (m_off) return L"";
        int busy = 0, waits = 0, left = 0, fresh = 0;
        const crawl::Drive *one = nullptr, *away = nullptr;
        uint32_t read = 0;
        uint64_t oldest = 0;
        for (auto& d : m_network) {
            if (d.state == crawl::Reading) busy++, one = &d, read += d.folders;
            if (!wanted(d)) continue;
            waits++;
            left += d.want || d.part || !d.done;
            fresh += !d.done;
            if (d.state == crawl::Away) away = &d;
            if (d.done && (!oldest || d.done < oldest)) oldest = d.done;
        }
        if (m_paused) return left || (waits && settings::get(settings::Keep)) ? L"Indexing paused" : L"";
        if (busy) return (busy == 1 ? L"Indexing " + nameOf(one->letter) : L"Indexing " + std::to_wstring(busy) + L" drives") + L" \u00B7 " + folders(read);
        if (away) return nameOf(away->letter) + L" isn't answering";
        if (fresh) return std::to_wstring(fresh) + (fresh == 1 ? L" Filet drive" : L" Filet drives") + L" still to read";
        return waits && oldest && settings::get(settings::Keep) ? L"Filet drives read " + lowered(ago((uint32_t)oldest)) : L"";
    }
    void report() {
        auto st = m_data.status();
        if (st.networkAt >= m_toolAt) m_tool = st.tool;
        if (st.networkAt >= m_offAt && m_off != st.off) m_off = st.off, InvalidateRect(m_hwnd, nullptr, FALSE);
        const std::wstring was = networkLine() + (m_paused ? L"p" : L"");
        // Not one from before the last click on Pause.
        if (st.networkAt >= m_networkAt) m_network = st.network, m_paused = st.paused;
        if (was != networkLine() + (m_paused ? L"p" : L"")) InvalidateRect(m_hwnd, nullptr, FALSE);
        if (UINT32 dot = !st.running ? 0x888888 : st.ready ? 0x6CCB5F : 0xFCE100; dot != m_dot) m_dot = dot, InvalidateRect(m_hwnd, nullptr, FALSE);
        std::wstring line;
        if (m_query.empty()) {
            line = !st.known ? L"" : !st.running ? L"Index not running \u00B7 using Windows Search"
                   : m_off     ? L"The index is deleted \u00B7 using Windows Search"
                   : st.ready  ? grouped(st.files) + L" files indexed \u00B7 up to date"
                               : L"Building the index \u00B7 " + std::to_wstring(st.percent) + L"% \u00B7 Windows Search is helping until it is done";
        } else if (auto f = m_data.found(); f && f->query == m_query) {
            bool away = std::any_of(f->groups.begin(), f->groups.end(), [](auto& g) { return g.bad; });
            line = grouped(f->total) + (inBin() ? (f->total == 1 ? L" item" : L" items") : m_own ? L" files" : f->total == 1 ? L" result" : L" results");
            if (f->helped) line += !f->answered ? L" \u00B7 from Windows Search, the index isn't running" : L" \u00B7 index still filling, Windows Search is helping";
            else if (f->busy) line += f->query.rfind(L"bin:", 0) == 0 ? L" \u00B7 reading the rest" : L" \u00B7 still searching phones";
            else if (away) line += L" \u00B7 a phone is away, its results aren't checked";
            else if (f->checked && !inBin()) line += L" \u00B7 all checked";
            if (m_own && !inBin() && settings::showsPhones(m_query)) {
                std::wstring off;
                int n = 0;
                for (auto& d : m_network)
                    if (d.offline && (!style().drive || style().drive == d.letter)) off = nameOf(d.letter), n++;
                if (n) line += L" \u00B7 " + (n == 1 ? off + L" is offline, showing what was saved" : std::to_wstring(n) + L" phones are offline, showing what was saved");
            }
        } else return;
        if (line == m_status) return;
        m_status = line;
        m_host.status(m_host.context, line.c_str());
    }
    void ask() {
        if (m_query.empty()) return;
        Ask a;
        a.query = m_query;
        a.recent = m_query.rfind(L"opened:", 0) == 0;
        a.phones = m_reach == L"all";
        if (m_own) {
            auto& s = style();
            a.own = true;
            a.phones = false;
            bool arrivals = m_query.rfind(L"new:", 0) == 0;
            a.kind = inBin() ? m_binKind : 0;
            a.order = s.sort == 1 ? protocol::Order::Name : s.sort == 2 ? protocol::Order::Largest : arrivals ? protocol::Order::NewestCreated : protocol::Order::NewestModified;
            a.drives = s.drive ? 1u << (s.drive - L'A') : 0;
            a.want = m_want;
            a.key = m_query + L"|" + std::to_wstring(s.sort) + (s.drive ? s.drive : L'*') + std::to_wstring(a.kind);
            m_data.search(a);
            return;
        }
        if (m_reach == L"here") a.under = m_folder;
        else if (m_reach.size() == 2 && m_reach[1] == L':') a.drives = 1u << (m_reach[0] - L'A');
        m_data.search(a);
    }
    void setQuery(const std::wstring& q) {
        // Opened from the home page, it stays out of Explorer's search box:
        // text there makes Explorer leave for a search page of its own.
        const bool left = m_own && q.empty();
        m_own = !q.empty() && (m_own || m_query.empty());
        bool typed = !m_own && !m_query.empty() && !m_wasOwn;
        m_wasOwn = m_own;
        m_query = q;
        forget();
        m_scroll = 0;
        m_row = 0;
        m_status.clear();
        m_want = 1000;
        m_bands.clear();
        m_keyed = false;
        if (typed) m_host.queryChanged(m_host.context, q.c_str());
        ask();
        if (q.empty()) report();  // Not blank until the next news.
        InvalidateRect(m_hwnd, nullptr, FALSE);
        if (left) m_host.home(m_host.context);
    }
    void run(const Spot& s) {
        switch (s.what) {
            case Do::Fold:
                if (!m_shut.erase(s.arg)) m_shut.insert(s.arg);
                break;
            case Do::Home:
                if (inBin()) return m_host.navigate(m_host.context, L"::{F874310E-B6B7-47DC-BC84-B9E6B38F5903}");
                setQuery(L"");
                return;
            case Do::Shut: shutLook(); return;
            case Do::EditHome: return editHome(s.arg.empty());
            case Do::ResetHome:
                if (m_undo) m_layout = *std::exchange(m_undo, std::nullopt);
                else m_undo = m_layout, m_layout = Layout{}, m_layout.pins = m_undo->pins;
                keepLayout();
                break;
            case Do::Options:
                m_options = m_options == s.arg ? L"" : s.arg;
                break;
            case Do::MoveUp:
            case Do::MoveDown: moveSection(s.arg, s.what == Do::MoveUp ? -1 : 1); break;
            case Do::HideSection: m_layout.hidden.insert(s.arg), keepLayout(); break;
            case Do::ShowSection: m_layout.hidden.erase(s.arg), keepLayout(); break;
            case Do::HideCard: {
                const size_t cut = s.arg.rfind(L'|');
                const std::wstring id = s.arg.substr(0, cut);
                // A pin is taken off; it can be pinned again.
                if (id.rfind(L"pin|", 0) == 0) std::erase(m_layout.pins, id.substr(4));
                else m_layout.hiddenCards[id] = s.arg.substr(cut + 1);
                keepLayout();
                break;
            }
            case Do::ShowCard: m_layout.hiddenCards.erase(s.arg), keepLayout(); break;
            case Do::Size: m_layout.size[s.arg.substr(1)] = s.arg[0] - L'0', keepLayout(); break;
            case Do::Rows: m_layout.rows[s.arg.substr(1)] = s.arg[0] - L'0', keepLayout(); break;
            case Do::Pin: return run({{}, s.arg[0] == L'd' ? Do::Go : Do::Launch, s.arg.substr(1)});
            case Do::AddPin: return choosePin();
            case Do::Gear:
                m_side = !m_side;
                break;
            case Do::Group:
                if (!m_sideShut.erase(s.arg)) m_sideShut.insert(s.arg);
                break;
            case Do::Set:
                if (s.arg[0] == L'*') {
                    for (int i = settings::InPhotos; i <= settings::InApps; i++)
                        if (settings::get((settings::Id)i) != s.arg[1] - L'0') put((settings::Id)i, s.arg[1] - L'0');
                    break;
                }
                put((settings::Id)(s.arg[0] - L'a'), s.arg[1] - L'0'); break;
            case Do::Network:
                m_sure = s.arg == L"delete";
                if (s.arg == L"get") {
                    ShellExecuteW(m_hwnd, L"open", L"https://uukjtisa.github.io/filet/pc/", nullptr, nullptr, SW_SHOWNORMAL);
                    break;
                }
                if (s.arg == L"look") {
                    m_tool = crawl::tool();
                    m_toolAt = GetTickCount64();
                    if (m_tool.there && m_tool.running) m_data.refresh();
                    break;
                }
                if (s.arg == L"tool") {
                    ShellExecuteW(m_hwnd, L"open", m_tool.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    break;
                }
                if (s.arg == L"folder") {
                    wchar_t f[MAX_PATH];
                    DWORD n = sizeof f;
                    if (!RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Filet-Explorer", L"DataFolder", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, f, &n)) m_host.navigate(m_host.context, f);
                    return;
                }
                if (s.arg == L"erase" || s.arg == L"build") {
                    const bool on = s.arg == L"build";
                    // Told at once; what the service says comes with the next look.
                    std::thread([on, h = m_hwnd] {
                        protocol::Client client(5000);
                        const bool ok = client.keep(on);
                        if (ok && !on) crawl::forget();
                        if (!ok) PostMessageW(h, WM_UNKEPT, 0, 0);
                    }).detach();
                    m_off = !on;
                    m_offAt = GetTickCount64() + 1500;
                    break;
                }
                if (s.arg == L"delete" || s.arg == L"no") break;
                if (s.arg == L"all") crawl::readNow(0);
                else crawl::pause(s.arg == L"pause");
                m_networkAt = GetTickCount64() + 1;
                m_network = crawl::drives();
                m_paused = crawl::paused();
                break;
            case Do::Defaults:
                for (int i = 0; i < settings::Count; i++)
                    if (settings::get((settings::Id)i) != settings::All[i].normal) put((settings::Id)i, settings::All[i].normal);
                break;
            case Do::Bin:
                if (s.arg == L"r" || s.arg == L"d") return act(s.arg == L"r" ? FexRestore : FexDelete);
                if (s.arg == L"o") return openPicked();
                if (m_host.act) m_host.act(m_host.context, s.arg == L"R" ? FexRestoreAll : s.arg == L"E" ? FexEmpty : FexOriginalBin, L"\0", {});
                return;
            case Do::Slide: return;
            case Do::Style: {
                auto& st = style();
                forget();
                wchar_t v = s.arg[1];
                if (s.arg[0] == L'l') st.look = v - L'0';
                if (s.arg[0] == L's') st.sort = v - L'0';
                if (s.arg[0] == L'd') st.drive = v == L'*' ? 0 : v;
                if (s.arg[0] == L't') m_binKind = v - L'0';
                m_bands.clear();
                m_scroll = 0;
                m_row = 0;
                m_want = 1000;
                keep();
                if (s.arg[0] != L'l') ask();
                else m_laid = nullptr;
                break;
            }
            case Do::Drive:
            case Do::Go:
                if (inBin()) return say(L"Restore this folder to open it.");
                m_opening = s.arg;
                m_openingAt = GetTickCount64();
                SetTimer(m_hwnd, OpenTimer, 33, nullptr);
                m_host.navigate(m_host.context, s.arg.c_str()); return;
            case Do::Launch:
                if (m_host.choose) {
                    if (s.row >= 0) m_row = s.row, m_keyed = true;
                    m_chosen = s.arg;
                    m_host.choose(m_host.context, s.arg.c_str(), FALSE);
                    break;
                }
                m_host.open(m_host.context, s.arg.c_str()); return;
            case Do::Reveal: m_host.reveal(m_host.context, s.arg.c_str()); return;
            case Do::Query: {
                const bool home = m_query.empty();
                setQuery(s.arg);
                if (home && m_own) m_host.opened(m_host.context);
                return;
            }
            case Do::Reach:
                m_reach = s.arg;
                m_scroll = 0;
                m_row = 0;
                ask();
                break;
            case Do::Original: m_host.originalView(m_host.context); return;
            case Do::None: return;
        }
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    // Drawing.
    void color(UINT32 c) { m_brush->SetColor(D2D1::ColorF(c)); }
    void fill(Rect r, UINT32 c, float radius = 0) {
        color(c);
        if (radius) m_target->FillRoundedRectangle({r, radius, radius}, m_brush.get());
        else m_target->FillRectangle(r, m_brush.get());
    }
    void outline(Rect r, UINT32 c, float radius) {
        color(c);
        m_target->DrawRoundedRectangle({{r.left + .5f, r.top + .5f, r.right - .5f, r.bottom - .5f}, radius, radius}, m_brush.get());
    }
    IDWriteTextFormat* format(float size, int weight, bool glyphs = false) {
        auto& f = m_formats[{(int)(size * 10), weight, glyphs}];
        if (!f) {
            m_write->CreateTextFormat(glyphs ? L"Segoe Fluent Icons" : L"Segoe UI Variable Text", nullptr,
                                      (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                      size, L"", f.put());
        }
        return f.get();
    }
    struct Style {
        float size = 12;
        int weight = 400;
        UINT32 color = 0;
        int align = 0;  // 0 left, 1 center, 2 right.
        int lines = 1;
        bool draw = true;
        std::wstring mark;  // Shown in the accent colour.
    };
    // Draws text cut to the box with an ellipsis. Returns its size.
    D2D1_SIZE_F text(const std::wstring& s, Rect r, const Style& st) {
        float w = std::max(0.0f, r.right - r.left), h = std::max(0.0f, r.bottom - r.top);
        // Shaping the letters is the slow part, so a text is kept once made and
        // only fitted to its new box when the window changes size.
        if (m_texts.size() > 1500) m_texts.clear();
        auto& t = m_texts[{s, (int)(st.size * 10), st.weight, st.align, st.lines, st.mark}];
        if (t) {
            t->SetMaxWidth(w);
            t->SetMaxHeight(h);
        } else {
            if (FAILED(m_write->CreateTextLayout(s.c_str(), (UINT32)s.size(), format(st.size, st.weight), w, h, t.put()))) return {};
            t->SetWordWrapping(st.lines > 1 ? DWRITE_WORD_WRAPPING_EMERGENCY_BREAK : DWRITE_WORD_WRAPPING_NO_WRAP);
            if (st.lines > 1) t->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 16, 12.5f);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            auto& dots = m_dots[{(int)(st.size * 10), st.weight}];
            if (!dots) m_write->CreateEllipsisTrimmingSign(format(st.size, st.weight), dots.put());
            t->SetTrimming(&trim, dots.get());
            t->SetTextAlignment(st.align == 1 ? DWRITE_TEXT_ALIGNMENT_CENTER : st.align == 2 ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
            if (st.lines == 1) t->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        DWRITE_TEXT_METRICS m{};
        t->GetMetrics(&m);
        if (st.draw) {
            if (!st.mark.empty()) {
                auto low = [](std::wstring v) { CharLowerBuffW(v.data(), (DWORD)v.size()); return v; };
                size_t at = low(s).find(low(st.mark));
                if (at != std::wstring::npos) {
                    m_mark->SetColor(D2D1::ColorF(m_p.accent));
                    t->SetDrawingEffect(m_mark.get(), {(UINT32)at, (UINT32)st.mark.size()});
                    t->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, {(UINT32)at, (UINT32)st.mark.size()});
                }
            }
            color(st.color);
            m_target->DrawTextLayout({r.left, r.top}, t.get(), m_brush.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        return {std::min(m.width, w), m.height};
    }
    void glyph(wchar_t g, Rect r, float size, UINT32 c) {
        auto* f = format(size, 400, true);
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        color(c);
        m_target->DrawTextW(&g, 1, f, r, m_brush.get());
    }
    ID2D1Bitmap* bitmap(HBITMAP b) {
        auto& cached = m_bitmaps[b];
        if (cached) return cached.get();
        DIBSECTION d{};
        if (!GetObjectW(b, sizeof d, &d) || !d.dsBm.bmBits || d.dsBm.bmBitsPixel != 32) return nullptr;
        int w = d.dsBm.bmWidth, h = std::abs(d.dsBm.bmHeight);
        std::vector<UINT32> px((size_t)w * h);
        BITMAPINFO i{{sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB}};
        HDC dc = GetDC(nullptr);
        GetDIBits(dc, b, 0, h, px.data(), &i, DIB_RGB_COLORS);
        ReleaseDC(nullptr, dc);
        m_target->CreateBitmap(D2D1::SizeU(w, h), px.data(), w * 4,
                               D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), cached.put());
        return cached.get();
    }
    bool hot(Rect r) const {
        if (!m_look.empty() && !m_onLook) return false;  // Covered.
        if (m_mouse.x >= m_sideFrom && !m_onSide) return false;
        if (!m_onFoot && (m_mouse.y < m_clipTop || m_mouse.y >= m_viewHeight)) return false;  // Under the bar above or the status line.
        return m_mouse.x >= r.left && m_mouse.x < r.right && m_mouse.y >= r.top && m_mouse.y < r.bottom;
    }
    void spot(Rect r, Do what, std::wstring arg, int row = -1, bool file = false) {
        if (m_inert) return;  // While Home is being arranged nothing on it opens.
        if (!m_onFoot) r.top = std::max(r.top, m_clipTop), r.bottom = std::min(r.bottom, m_viewHeight);
        if (r.bottom > r.top) m_spots.push_back({r, what, std::move(arg), row, file});
    }

    void folderIcon(Rect r) {
        float x = r.left, y = r.top;
        fill({x + 1, y + 4, x + 12, y + 12}, 0xE8A33D, 2);
        fill({x + 1, y + 6, x + 23, y + 12}, 0xE8A33D, 2);
        fill({x + 1, y + 8, x + 23, y + 21}, 0xFFD36B, 2);
    }
    void kindIcon(Rect r, int kind) {
        if (kind == 8) {
            float k = (r.right - r.left) / 24;
            m_target->SetTransform(D2D1::Matrix3x2F::Scale(k, k, {r.left, r.top}));
            folderIcon(r);
            m_target->SetTransform(D2D1::Matrix3x2F::Identity());
            return;
        }
        fill(r, KindColor[kind], 5);
        glyph(KindGlyph[kind], r, (r.right - r.left) * .58f, 0xFFFFFF);
    }

    // The detailed ones, made from explorer/icons at the size they are shown.
    void categoryIcon(Rect r, int kind) {
        float dpi = 96;
        m_target->GetDpi(&dpi, &dpi);
        const int size = (int)std::lround((r.right - r.left) * dpi / 96);
        auto& b = m_categoryIcons[{kind, size}];
        if (!b) {
            HMODULE self = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&FexCreate, &self);
            HICON icon = nullptr;
            SHSTOCKICONINFO bin{sizeof bin};
            if (kind < 20) icon = (HICON)LoadImageW(self, MAKEINTRESOURCEW(100 + kind), IMAGE_ICON, size, size, 0);
            else if (SUCCEEDED(SHGetStockIconInfo(kind == 20 ? SIID_RECYCLER : kind == 21 ? SIID_RECYCLERFULL : SIID_FOLDER, SHGSI_ICONLOCATION, &bin))) SHDefExtractIconW(bin.szPath, bin.iIcon, 0, &icon, nullptr, size);
            ICONINFO about{};
            if (!icon || !GetIconInfo(icon, &about)) return kindIcon(r, kind);
            std::vector<UINT32> px(size * size);
            BITMAPINFO info{{sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB}};
            HDC dc = GetDC(nullptr);
            GetDIBits(dc, about.hbmColor, 0, size, px.data(), &info, DIB_RGB_COLORS);
            ReleaseDC(nullptr, dc);
            DeleteObject(about.hbmColor);
            DeleteObject(about.hbmMask);
            DestroyIcon(icon);
            for (auto& p : px) {
                UINT32 a = p >> 24;
                p = a << 24 | ((p >> 16 & 255) * a / 255) << 16 | ((p >> 8 & 255) * a / 255) << 8 | (p & 255) * a / 255;
            }
            auto how = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
            if (FAILED(m_target->CreateBitmap(D2D1::SizeU(size, size), px.data(), size * 4, how, b.put()))) return kindIcon(r, kind);
        }
        m_target->DrawBitmap(b.get(), r);
    }

    winrt::com_ptr<ID2D1Bitmap> bitmapOf(const std::shared_ptr<const Picture>& p) {
        if (m_pictures.size() > 300) m_pictures.clear();
        auto& [held, b] = m_pictures[p.get()];
        if (!b) {
            held = p;
            auto kind = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            if (FAILED(m_target->CreateBitmap(D2D1::SizeU(p->width, p->height), p->pixels.data(), p->width * 4, kind, b.put()))) return nullptr;
        }
        return b;
    }
    // Media show what they are; everything else, the app that opens it.
    static bool hasApp(const Row& f) { return !f.dir && (f.kind < 1 || f.kind > 3); }
    // ---- The scroll bar at the right edge.
    struct Bar { float top, tall; };
    Bar bar() const {
        const float tall = std::max(30.0f, m_shown * m_shown / std::max(1.0f, m_height));
        return {m_scroll / std::max(1.0f, m_height - m_shown) * (m_shown - tall), tall};
    }
    bool overBar(auto p) const { return m_height > m_shown + 1 && p.x >= m_wide - 13 && p.x <= m_wide && p.y >= 0 && p.y <= m_shown; }
    void dragBar(float y) {
        const float room = m_shown - bar().tall;
        if (room > 1) scroll((y - m_barGrip) / room * (m_height - m_shown));
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    static bool isMedia(const Row& f) { return !f.dir && f.kind >= 1 && f.kind <= 3; }
    // A picture that is on its way gets a moment before an icon stands in for it.
    bool soonThere(const Row& f, int size) {
        const int ms = m_thumbs.waited(f.path, f.when, size);
        if (ms < 0 || ms > 150) return false;
        SetTimer(m_hwnd, BusyTimer, 160, nullptr);
        return true;
    }
    // False when there is none. Nothing is drawn while it's still being made,
    // rather than another icon first.
    bool appIcon(Rect r, const Row& f) {
        const float side = r.right - r.left, px = side * GetDpiForWindow(m_hwnd) / 96;
        auto p = m_thumbs.icon(f.path, f.when, px <= 32 ? 32 : px <= 48 ? 48 : px <= 96 ? 96 : 256);
        if (!p) return true;
        if (p->pixels.empty()) return false;
        auto b = bitmapOf(p);
        if (!b) return false;
        const float k = side / std::max(p->width, p->height), w = p->width * k, h = p->height * k;
        const float x = r.left + (side - w) / 2, y = r.top + (r.bottom - r.top - h) / 2;
        m_target->DrawBitmap(b.get(), {x, y, x + w, y + h}, 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        return true;
    }

    // The file's own picture, filling the box. Null while there is none.
    std::shared_ptr<const Picture> picture(Rect r, const Row& f, int size = 96, float radius = 4) {
        if (f.dir || f.kind < 1 || f.kind > 4) return nullptr;
        auto p = m_thumbs.get(f.path, f.when, size, f.kind == 2);
        if (!p) p = m_thumbs.other(f.path, f.when);
        if (!p || p->pixels.empty()) return nullptr;
        auto b = bitmapOf(p);
        if (!b) return nullptr;
        winrt::com_ptr<ID2D1BitmapBrush> brush;
        if (FAILED(m_target->CreateBitmapBrush(b.get(), brush.put()))) return nullptr;
        float w = r.right - r.left, h = r.bottom - r.top, k = std::max(w / p->width, h / p->height);
        brush->SetTransform(D2D1::Matrix3x2F::Scale(k, k) *
                            D2D1::Matrix3x2F::Translation(r.left + (w - p->width * k) / 2, r.top + (h - p->height * k) / 2));
        m_target->FillRoundedRectangle({r, radius, radius}, brush.get());
        return p;
    }

    // A folding section title. Returns whether it's open.
    bool title(float x, float& y, float right, const wchar_t* id, const std::wstring& name, const std::wstring& note, const wchar_t* all = nullptr) {
        bool shut = m_shut.count(id);
        glyph(shut ? 0xE76C : 0xE70D, {x, y, x + 12, y + 30}, 9, m_p.text2);
        float w = text(name, {x + 18, y, right, y + 30}, {.size = 13, .color = m_p.text}).width;
        text(note, {x + 18 + w + 8, y, right, y + 30}, {.size = 11, .color = m_p.text3});
        spot({x, y, right, y + 30}, Do::Fold, id);
        if (all) {
            const bool network = !wcscmp(id, L"net");
            Rect r{right - (network ? 86 : 56), y + 4, right, y + 26};
            if (hot(r)) fill(r, m_p.hover, 4);
            text(!network ? L"See all" : *all == L'g' ? L"Resume" : *all == L'p' ? L"Pause" : L"Index all now", r, {.size = 11.5f, .color = m_p.accent, .align = 1});
            spot(r, network ? Do::Network : Do::Query, all);
        }
        y += 30;
        return !shut;
    }

    // What shows that a drive is being read: a ring that turns, and a light that
    // runs along its bar. Still for those who turned animations off in Windows.
    static bool moving() {
        BOOL on = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
        return on;
    }
    void spinner(float x, float y) {
        constexpr float R = 5.5f;
        if (!m_arc) {
            winrt::com_ptr<ID2D1GeometrySink> to;
            if (FAILED(m_d2d->CreatePathGeometry(m_arc.put())) || FAILED(m_arc->Open(to.put()))) return m_arc = nullptr, void();
            to->BeginFigure({0, -R}, D2D1_FIGURE_BEGIN_HOLLOW);
            to->AddArc({{R, 0}, {R, R}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL});
            to->EndFigure(D2D1_FIGURE_END_OPEN);
            to->Close();
        }
        color(m_p.track);
        m_target->DrawEllipse({{x, y}, R, R}, m_brush.get(), 1.8f);
        const bool on = moving();
        m_target->SetTransform(D2D1::Matrix3x2F::Rotation(on ? (float)(GetTickCount64() % 1000) * .36f : 0) * D2D1::Matrix3x2F::Translation(x, y));
        color(m_p.accent);
        m_target->DrawGeometry(m_arc.get(), m_brush.get(), 1.8f);
        m_target->SetTransform(D2D1::Matrix3x2F::Identity());
        if (on) SetTimer(m_hwnd, ReadTimer, 50, nullptr);
    }
    void shine(Rect bar) {
        if (!moving()) return;
        const float wide = 70, from = bar.left - wide + (bar.right - bar.left + wide) * (float)(GetTickCount64() % 1700) / 1700;
        const D2D1::ColorF lit(m_p.bg < 0x808080 ? 0xFFFFFF : m_p.accent, .7f), none(m_p.bg < 0x808080 ? 0xFFFFFF : m_p.accent, 0);
        const D2D1_GRADIENT_STOP stops[] = {{0, none}, {.7f, lit}, {1, none}};
        winrt::com_ptr<ID2D1GradientStopCollection> all;
        winrt::com_ptr<ID2D1LinearGradientBrush> light;
        if (FAILED(m_target->CreateGradientStopCollection(stops, 3, all.put())) || FAILED(m_target->CreateLinearGradientBrush({{from, 0}, {from + wide, 0}}, all.get(), light.put()))) return;
        m_target->FillRoundedRectangle({bar, 2.5f, 2.5f}, light.get());
    }

    void card(Rect r, const Place& p) {
        spot(r, Do::Drive, p.path);
        const auto since = GetTickCount64() - m_openingAt;
        const bool busy = !m_opening.empty() && p.path == m_opening && since > OpeningAfter;
        r = ground(r, busy);
        float top = r.top + 10, bottom = r.bottom - 25, mid = (top + bottom) / 2;
        float fade = p.away ? .5f : 1;
        const bool tight = r.right - r.left < 222 || r.bottom - r.top < 90, big_ = r.bottom - r.top > 110 && !tight;
        if (auto* b = p.icon ? bitmap(p.icon) : nullptr)
            m_target->DrawBitmap(b, tight ? Rect{r.left + 11, mid - 18, r.left + 47, mid + 18} : big_ ? Rect{r.left + 14, mid - 28, r.left + 70, mid + 28} : Rect{r.left + 14, mid - 21, r.left + 56, mid + 21}, fade);
        float x = r.left + (tight ? 56 : big_ ? 84 : 70), right = r.right - (tight ? 8 : 12);
        const bool read = !busy && p.network && !m_paused && std::any_of(m_network.begin(), m_network.end(), [&](auto& d) { return d.letter == p.path[0] && d.state == crawl::Reading; });
        const float ring = right - 6;
        if (read) right -= 18;
        std::wstring name = p.name, value, note;
        // Said beside the name for the kinds of drive that aren't ordinary.
        std::wstring kind = p.system == L"CDFS" || p.system == L"UDF" ? p.system : L"";
        if (busy) value = L"Opening\u2026";
        else if (p.away) value = L"Away";
        else if (p.sized) value = bytes(p.free), note = L"free of " + bytes(p.total);
        else if (p.asking) value = L"Checking\u2026";
        else value = L"Connected", note = L"by USB";
        float room = right - x;
        // One line, so that cards beside each other line up. A long name is cut
        // before its letter; the status line has all of it.
        const float y0 = mid - 19;
        std::wstring letter;
        if (size_t cut = name.rfind(L" ("); cut != std::wstring::npos && name.size() - cut == 5 && name.back() == L')') letter = name.substr(cut), name.resize(cut);
        const float own = letter.empty() ? 0 : text(letter, {0, 0, 60, 16}, {.draw = false}).width + 4;
        float used = text(name, {x, y0, right - own, y0 + 16}, {.color = m_p.text2}).width;
        if (own) text(letter, {x + used, y0, right, y0 + 16}, {.color = m_p.text2}), used += own;
        if (!kind.empty() && used + 40 < room) text(kind, {x + used + 5, y0 + 1, right, y0 + 16}, {.size = 10.5f, .color = m_p.text3});
        if (read) right += 18, spinner(ring, y0 + 8);
        float y = y0 + 16;
        const float big = tight ? 15.5f : big_ ? 20.0f : 17.0f;
        if (!note.empty() && p.sized && text(value, {0, 0, 300, 22}, {.size = big, .weight = 600, .draw = false}).width + 5 + text(note, {0, 0, 300, 22}, {.size = 11.5f, .draw = false}).width > room) note = L"free";
        float w = text(value, {x, y, right, y + 22}, {.size = big, .weight = 600, .color = p.away && !busy ? m_p.text3 : m_p.text}).width;
        text(note, {x + w + 5, y + 1, right, y + 23}, {.size = 11.5f, .color = m_p.text3});
        if (p.sized || p.asking || p.away || busy) {
            Rect bar{r.left + 12, r.bottom - 17, r.right - 12, r.bottom - 12};
            fill(bar, m_p.track, 2.5f);
            if (busy) {
                // From side to side, for as long as it takes.
                const float wide = bar.right - bar.left, part = (float)((since - OpeningAfter) % 1400) / 1400, from = bar.left + wide * (part * 1.35f - .35f);
                fill({std::max(bar.left, from), bar.top, std::min(bar.right, from + wide * .35f), bar.bottom}, m_p.blue, 2.5f);
            } else if (p.sized && p.total && !p.away) {
                float part = 1 - (float)((double)p.free / (double)p.total);
                if (part > .01f) fill({bar.left, bar.top, bar.left + (bar.right - bar.left) * part, bar.bottom}, part > .9f ? m_p.red : m_p.blue, 2.5f);
            }
            if (read) shine(bar);
        }
    }

    void line(Rect r, const Row& f, bool result, int index) {
        const bool picked = m_picked.count(f.path) != 0;
        bool selected = picked || (result ? m_picked.empty() && index == m_row : m_host.choose && !m_chosen.empty() && f.path == m_chosen), over = hot(r);
        if (picked) fill(r, m_p.chip, 5);
        else if (over || selected) fill(r, m_p.hover, 5);
        if (selected) fill({r.left, r.top + 8, r.left + 3, r.bottom - 8}, m_p.accent, 1.5f);
        spot(r, f.dir ? Do::Go : Do::Launch, f.path, result ? index : -1, true);
        const float mid = (r.top + r.bottom) / 2, side = r.bottom - r.top - 12;
        Rect box{r.left + 5, mid - side / 2, r.left + 5 + side, mid + side / 2};
        const float grow = std::min(side, 64.0f) / 2;
        const float middle = (box.left + box.right) / 2;
        const Rect at{middle - grow, mid - grow, middle + grow, mid + grow};
        const int want = side * GetDpiForWindow(m_hwnd) / 96 > 96 ? 256 : 96;
        // Media show their picture; without one, as all else, the app's icon.
        if (!(isMedia(f) && (picture(box, f, want) || soonThere(f, want))) && (f.dir || !appIcon(at, f))) {
            if (side > 44) fill(box, m_p.card, 5);
            float c = r.left + 5 + side / 2, h = std::clamp(side * .3f, 12.0f, 26.0f);
            kindIcon({c - h, mid - h, c + h, mid + h}, f.dir ? 8 : f.kind);
        }
        // The words grow with the row, a little slower than the picture does.
        const float k = 1 + std::clamp((r.bottom - r.top - 42) / 78, -.1f, 1.0f) * .6f;
        const float minor = std::round(11.5f * k * 2) / 2, major = std::round(13 * k * 2) / 2;
        float x = r.left + 12 + side, right = r.right - 8;
        text(ago(f.when), {right - 92 * k, r.top, right, r.bottom}, {.size = minor, .color = m_p.text3, .align = 2});
        right -= 100 * k;
        if (result) {
            if (!f.dir) text(bytes(f.size), {right - 72 * k, r.top, right, r.bottom}, {.size = minor, .color = m_p.text3, .align = 2});
            right -= 82 * k;
            Rect go{right - 96 * k, mid - 11 * k, right, mid + 11 * k};
            if (inBin()) {
                const float from = std::max(x + 160, right - 230 * k);
                text(f.folder, {from, r.top, right, r.bottom}, {.size = minor, .color = m_p.text3});
                right = from - 10;
                text(f.name, {x, r.top, right, r.bottom}, {.size = major, .color = m_p.text});
                return;
            }
            if (over || selected) {
                if (hot(go)) fill(go, m_p.card, 4);
                text(L"Show in folder", go, {.size = minor, .color = m_p.accent, .align = 1});
                spot(go, Do::Reveal, f.path, index);
            }
            right -= 102 * k;
        }
        text(f.name, {x, mid - 18 * k, right, mid + 1}, {.size = major, .color = m_p.text, .mark = result ? m_marked : L""});
        text(f.folder, {x, mid, right, mid + 16 * k}, {.size = minor, .color = m_p.text3});
    }

    // As in Filet (CategoryGrid): every row is full. The cards are shared out over
    // as few rows as they need, the longer rows first, and each row's cards are as
    // wide as fills it.
    float grid(float x, float y, float right, float least, float height, size_t n, auto draw) {
        if (!n) return y;
        const bool full = settings::get(settings::Fill) != 0;
        const int most = std::max(1, (int)((right - x + 8) / (least + 8))), all = (int)n, rows = (all + most - 1) / most;
        for (int row = 0, i = 0; row < rows; row++, y += height + 8) {
            const int here = full ? all / rows + (row < all % rows) : std::min(most, all - i);
            const float w = full ? (right - x - 8 * (here - 1)) / here : (right - x - 8 * (most - 1)) / most;
            for (int k = 0; k < here; k++, i++) {
                const float cx = x + k * (w + 8);
                draw((size_t)i, Rect{cx, y, cx + w, y + height});
            }
        }
        return y;
    }

    // How many cards there were, as hundreds near and ones far. Kept for the next
    // window when given one.
    int cards(int now) {
        if (m_cards < 0) {
            DWORD v = 0, n = sizeof v;
            RegGetValueW(HKEY_CURRENT_USER, L"Software\\Filet-Explorer", L"Cards", RRF_RT_REG_DWORD, nullptr, &v, &n);
            m_cards = v < 3000 ? (int)v : 0;
        }
        if (now >= 0 && now != m_cards) {
            m_cards = now;
            DWORD v = now;
            RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Filet-Explorer", L"Cards", REG_DWORD, &v, sizeof v);
        }
        return m_cards;
    }
    // Arranging Home. A picker and This PC keep the plain one.
    bool ownLayout() const { return !m_drivesOnly && !m_host.choose && m_only.empty(); }
    void keepLayout() {
        saveLayout(m_layout);
        m_layoutSeen = layoutVersion();
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    void editHome(bool on) {
        m_editing = on;
        m_options.clear();
        m_undo.reset();
        m_scroll = 0;
        forget();
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    void moveSection(const std::wstring& id, int by) {
        // Past the next one that is on the page.
        for (size_t i = 0; i < m_sections.size(); i++) {
            if (m_sections[i].first != id) continue;
            const int to = (int)i + by;
            if (to < 0 || to >= (int)m_sections.size()) return;
            const std::wstring other = m_sections[to].first;
            std::erase(m_layout.order, id);
            auto at = std::find(m_layout.order.begin(), m_layout.order.end(), other);
            m_layout.order.insert(by > 0 && at != m_layout.order.end() ? at + 1 : at, id);
            std::swap(m_sections[i].first, m_sections[to].first);
            if (m_grab.empty()) keepLayout();
            else m_moved = true;
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return;
        }
    }
    void dragTo(D2D1_POINT_2F p) {
        m_mouse = p;
        if (!m_grabCard) {
            for (size_t i = 0; i < m_sections.size(); i++) {
                if (m_sections[i].first != m_grab) continue;
                auto middle = [&](size_t k) { return (m_sections[k].second.top + m_sections[k].second.bottom) / 2; };
                if (i && p.y < middle(i - 1)) moveSection(m_grab, -1), redraw();
                else if (i + 1 < m_sections.size() && p.y > middle(i + 1)) moveSection(m_grab, 1), redraw();
                return;
            }
            return;
        }
        // The held card takes the place of the one under the mouse, and the others
        // close up around it.
        const std::wstring section = m_grab.substr(0, m_grab.find(L'|') + 1);
        for (auto& s : m_spots) {
            if (s.what != Do::GrabCard || s.arg == m_grab || s.arg.rfind(section, 0) != 0 || p.x < s.at.left || p.x >= s.at.right || p.y < s.at.top || p.y >= s.at.bottom) continue;
            auto& list = m_cardsNow[section.substr(0, section.size() - 1)];
            const std::wstring held = m_grab.substr(section.size()), other = s.arg.substr(section.size());
            const auto to = std::find(list.begin(), list.end(), other) - list.begin();
            std::erase(list, held);
            list.insert(list.begin() + std::min<size_t>(to, list.size()), held);
            m_layout.cards[section.substr(0, section.size() - 1)] = list;
            m_moved = true;
            redraw();
            return;
        }
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    void redraw() { RedrawWindow(m_hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW); }
    // Held near the top or the foot, the page moves along.
    void edge() {
        const float before = m_scroll;
        if (m_mouse.y < 90) scroll(m_scroll - 12);
        else if (m_mouse.y > m_viewHeight - 40) scroll(m_scroll + 12);
        if (m_scroll != before) redraw(), dragTo(m_mouse);
    }
    void pin(const std::vector<std::wstring>& paths) {
        for (auto& path : paths) {
            const DWORD a = GetFileAttributesW(path.c_str());
            if (a == INVALID_FILE_ATTRIBUTES || path.size() < 3) continue;
            const std::wstring one = (a & FILE_ATTRIBUTE_DIRECTORY ? L"d" : L"f") + path;
            if (std::find(m_layout.pins.begin(), m_layout.pins.end(), one) == m_layout.pins.end()) m_layout.pins.push_back(one);
        }
        keepLayout();
    }
    void choosePin() {
        std::thread([h = m_hwnd, top = GetAncestor(m_hwnd, GA_ROOT)] {
            winrt::init_apartment(winrt::apartment_type::single_threaded);
            {
                winrt::com_ptr<IFileOpenDialog> d;
                winrt::com_ptr<IShellItem> item;
                PWSTR path = nullptr;
                if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(d.put())))) {
                    d->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
                    d->SetTitle(L"Pin a folder to Home");
                    if (d->Show(top) == S_OK && SUCCEEDED(d->GetResult(item.put())) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                        auto* one = new std::wstring(path);
                        CoTaskMemFree(path);
                        if (!PostMessageW(h, WM_PIN, 0, (LPARAM)one)) delete one;
                    }
                }
            }
            winrt::uninit_apartment();
        }).detach();
    }

    // A small card with an icon, a name and a line under it. `icon` draws it.
    void small_(Rect r, auto icon, const std::wstring& name, const std::wstring& note) {
        const float h = r.bottom - r.top, mid = (r.top + r.bottom) / 2;
        const bool tight = r.right - r.left < 134 || h < 50, big = h > 70 && !tight;
        const float side = tight ? 27.0f : big ? 42.0f : 32.0f, from = r.left + (tight ? 8 : 11), in = from + side + (tight ? 6 : 11);
        icon(Rect{from, mid - side / 2, from + side, mid + side / 2});
        const float one = tight ? 11.5f : big ? 14.0f : 12.5f, two = tight ? 10.0f : big ? 12.0f : 11.0f;
        text(name, {in, mid - 18, r.right - 4, mid + 1}, {.size = one, .color = m_p.text});
        text(note, {in, mid + 1, r.right - 4, mid + 17}, {.size = two, .color = m_p.text3});
    }
    void dashed(Rect r, UINT32 c, float radius) {
        if (!m_dash) {
            const float gaps[] = {4, 3};
            m_d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_MITER, 10, D2D1_DASH_STYLE_CUSTOM, 0), gaps, 2, m_dash.put());
        }
        color(c);
        m_target->DrawRoundedRectangle({{r.left + .5f, r.top + .5f, r.right - .5f, r.bottom - .5f}, radius, radius}, m_brush.get(), 1, m_dash.get());
    }
    // A button with words or one glyph; returns its left edge.
    float push(float right, float mid, const std::wstring& name, wchar_t icon, Do what, const std::wstring& arg, bool main = false, bool plain = false) {
        const float w = icon ? 28.0f : text(name, {0, 0, 300, 20}, {.size = 11.5f, .draw = false}).width + 20;
        Rect r{right - w, mid - 13, right, mid + 13};
        const bool over = hot(r), dark = m_p.bg < 0x808080;
        if (main) fill(r, over ? (dark ? 0x75D2FF : 0x1975C5) : m_p.accent, 5);
        else if (!plain || over) fill(r, over ? m_p.hover : m_p.token, 5);
        if (!plain && !main) outline(r, m_p.line, 5);
        const UINT32 ink = main ? (dark ? 0x00141E : 0xFFFFFF) : m_p.text2;
        if (icon) glyph(icon, r, 11, ink);
        else text(name, r, {.size = 11.5f, .weight = main ? 600 : 400, .color = ink, .align = 1});
        spot(r, what, arg);
        return r.left;
    }

    float home(float width) {
        if (const auto v = layoutVersion(); m_grab.empty() && m_layoutSeen != v) m_layout = loadLayout(), m_layoutSeen = v;
        static const Layout plain;
        const bool mine = ownLayout();
        if (!mine) m_editing = false;
        const bool ed = m_editing;
        const Layout& lay = mine ? m_layout : plain;
        const float bar = ed ? 46.0f : 0.0f;
        const float x = 18, right = width - 18;
        float y = 10 + bar - m_scroll;
        if (ed) {
            m_clipTop = bar;
            m_target->PushAxisAlignedClip({0, bar, width, m_viewHeight}, D2D1_ANTIALIAS_MODE_ALIASED);
        }
        auto places = m_data.places();
        auto h = m_data.home();
        std::vector<const Place*> near_, far_;
        if (places)
            for (auto& p : *places) (p.network ? far_ : near_).push_back(&p);
        // Until the drives are known, as many empty cards as last time hold
        // their place, so nothing below jumps when they come.
        const bool known = places && !places->empty(), folders = m_only == L"folders";
        const int before = cards(known ? (int)near_.size() * 100 + (int)far_.size() : -1);
        if (auto soon = m_data.soon(); !m_drivesOnly && soon && !std::exchange(m_warmed, true))
            for (auto& f : *soon) m_thumbs.get(f.path, f.when, 256, f.kind == 2, true);
        const bool buttons = !m_host.choose && m_only.empty() && !ed;
        bool first = true;
        m_sections.clear();
        m_cardsNow.clear();

        // The cards of a section: what each is by, its name, and how it is drawn.
        struct Card { std::wstring id, name; std::function<void(Rect)> draw; };
        auto cardsOf = [&](const std::wstring& id, const std::vector<Card>& all, float sx, float sy, float sr) {
            std::vector<std::wstring> ids;
            for (auto& c : all) ids.push_back(c.id);
            auto show = mine ? lay.arranged(id, ids) : std::vector<size_t>();
            if (!mine) for (size_t i = 0; i < all.size(); i++) show.push_back(i);
            if (ed) for (size_t i : show) if (all[i].id != L"+") m_cardsNow[id].push_back(all[i].id);
            const int size = mine ? lay.sizeOf(id) : 1;
            const bool drives = id == L"dev" || id == L"net";
            float least = drives ? (size == 0 ? 170.0f : size == 2 ? 300.0f : 212.0f) : size == 0 ? 92.0f : size == 2 ? 170.0f : m_only.empty() ? 106.0f : 145.0f;
            const float tall = drives ? (size == 0 ? 78.0f : size == 2 ? 124.0f : 98.0f) : size == 0 ? 44.0f : size == 2 ? 80.0f : 57.0f;
            if (drives && size == 1) {
                // One is not left over when a little less width for each takes it in.
                const float room = sr - sx;
                const int c = std::max(1, (int)((room + 8) / (least + 8))), n = (int)show.size();
                const float each = (room - 8 * c) / (c + 1);
                if (n > c && n % c == 1 && each >= 180) least = each - .5f;
            }
            return grid(sx, sy, sr, least, tall, show.size(), [&](size_t i, Rect r) {
                auto& c = all[show[i]];
                m_inert = ed;
                c.draw(r);
                m_inert = false;
                if (!ed || c.id == L"+") return;
                const std::wstring key = id + L"|" + c.id;
                spot(r, Do::GrabCard, key);
                if (m_grab == key) {
                    color(m_p.accent);
                    m_target->DrawRoundedRectangle({{r.left + 1, r.top + 1, r.right - 1, r.bottom - 1}, 8, 8}, m_brush.get(), 2);
                }
                Rect off{r.right - 22, r.top + 3, r.right - 3, r.top + 22};
                fill(off, hot(off) ? 0xC42B1C : m_p.bg < 0x808080 ? 0x484848 : 0xD0D0D0, 9.5f);
                glyph(0xE711, off, 8, hot(off) || m_p.bg < 0x808080 ? 0xFFFFFF : m_p.text2);
                spot(off, Do::HideCard, key + L"|" + c.name);
            });
        };
        auto drives = [&](const std::vector<const Place*>& all, size_t n) {
            std::vector<Card> out;
            for (size_t i = 0; i < n; i++)
                if (i < all.size()) out.push_back({all[i]->path, all[i]->name, [this, p = all[i]](Rect r) { card(r, *p); }});
                else out.push_back({L"?" + std::to_wstring(i), L"", [this](Rect r) { fill(r, m_p.card, 8), outline(r, m_p.edge, 8); }});
            return out;
        };
        static constexpr struct { const wchar_t *name, *query; int kind; } Kinds[] = {
            {L"Photos", L"type:image", 1}, {L"Videos", L"type:video", 2}, {L"Audio", L"type:audio", 3},
            {L"Documents", L"type:document", 4}, {L"Archives", L"type:archive", 5}, {L"Apps", L"type:app", 6}};
        auto categories = [&] {
            std::vector<Card> out;
            for (auto& k : Kinds)
                out.push_back({std::to_wstring(k.kind), k.name, [this, &k, h](Rect r) {
                    spot(r, Do::Query, k.query);
                    r = ground(r);
                    small_(r, [&](Rect i) { categoryIcon(i, k.kind); }, k.name, h && h->counted && m_only.empty() ? (m_data.status().ready ? grouped(h->counts[k.kind]) : L"counting\u2026") : L"");
                }});
            if (m_only.empty())
                out.push_back({L"bin", L"Recycle Bin", [this, h](Rect r) {
                    spot(r, Do::Go, Bin);
                    r = ground(r, m_opening == Bin);
                    const bool some = h && h->binned;
                    small_(r, [&](Rect i) { categoryIcon(i, some ? 21 : 20); }, L"Recycle Bin", !h ? L"" : some ? grouped(h->binned) + L" \u00B7 " + bytes(h->binSize) : L"Empty");
                }});
            return out;
        };
        auto pins = [&] {
            std::vector<Card> out;
            for (auto& p : lay.pins) {
                const std::wstring path = p.substr(1);
                const size_t cut = path.find_last_of(L'\\', path.size() - 2);
                const std::wstring name = cut == std::wstring::npos ? path : path.substr(cut + 1), in = cut == std::wstring::npos ? L"" : path.substr(0, std::max<size_t>(cut, 3));
                out.push_back({p, name, [this, p, path, name, in](Rect r) {
                    spot(r, Do::Pin, p);
                    r = ground(r, m_opening == path);
                    small_(r, [&](Rect i) {
                        Row f;
                        f.path = path, f.name = name;
                        if (p[0] == L'd' || !appIcon(i, f)) categoryIcon(i, p[0] == L'd' ? 22 : 4);
                    }, name, in);
                }});
            }
            out.push_back({L"+", L"", [this, ed](Rect r) {
                m_inert = false;
                spot(r, Do::AddPin, L"");
                if (hot(r)) fill(r, m_p.hover, 8);
                dashed(r, m_p.text3, 8);
                small_(r, [&](Rect i) { glyph(0xE710, i, 15, m_p.text2); }, L"Pin a folder", L"or drop one here");
            }});
            return out;
        };
        auto st = m_data.status();
        const wchar_t* waiting = st.running ? (m_off ? L"These need the index, which is deleted" : L"Nothing new in the last 7 days") : L"Shown when the index is running";
        auto rows = [&](const std::wstring& id, float lx, float ly, float lr) {
            const bool fresh = id == L"new";
            const std::vector<Row>* all = !h ? nullptr : fresh ? &h->fresh : &h->opened;
            if (all && all->empty()) {
                text(fresh ? waiting : L"Nothing opened lately", {lx + 8, ly, lr, ly + 36}, {.size = 12, .color = m_p.text3});
                return ly + 36;
            }
            for (int i = 0, n = mine ? lay.rowsOf(id) : 8; all && i < (int)all->size() && i < n; i++, ly += 42) {
                m_inert = ed;
                line({lx, ly, lr, ly + 42}, (*all)[i], false, -1);
                m_inert = false;
            }
            return ly;
        };
        auto nameOf = [](const std::wstring& id) {
            return id == L"dev" ? L"Devices and drives" : id == L"net" ? L"Network locations" : id == L"cat" ? L"Categories" : id == L"pin" ? L"Pinned" : id == L"new" ? L"New files" : L"Recently opened";
        };
        const size_t nears = known ? near_.size() : before / 100, fars = known ? far_.size() : before % 100;
        auto body = [&](const std::wstring& id, float sx, float sy, float sr) {
            if (id == L"dev") return cardsOf(id, drives(near_, nears), sx, sy, sr);
            if (id == L"net") return cardsOf(id, drives(far_, fars), sx, sy, sr);
            if (id == L"cat") return cardsOf(id, categories(), sx, sy, sr);
            if (id == L"pin") return cardsOf(id, pins(), sx, sy, sr);
            return rows(id, sx, sy, sr);
        };
        std::vector<std::wstring> show;
        for (auto& id : lay.order) {
            if (m_drivesOnly && id != L"dev" && id != L"net") continue;
            if (mine && lay.hidden.count(id)) continue;
            if (id == L"net" && !fars) continue;
            if (id == L"cat" && (folders || (!m_host.choose && !settings::get(settings::Categories)))) continue;
            if (id == L"pin" && (!mine || (lay.pins.empty() && !ed))) continue;
            if (id == L"new" && folders) continue;
            show.push_back(id);
        }
        auto plainSection = [&](const std::wstring& id, float sx, float sy, float sr, bool top) {
            const bool list = id == L"new" || id == L"rec";
            const float from = sy;
            const bool open = title(sx, sy, sr, id.c_str(), nameOf(id), id == L"dev" ? std::to_wstring(nears) : id == L"net" ? std::to_wstring(fars) : L"", list && !top ? (id == L"new" ? L"new:7d" : L"opened:recently") : id == L"net" && !top && !ed && online() && m_tool.there && !m_off ? (m_paused && !networkLine().empty() ? L"go" : reading() ? L"pause" : L"all") : nullptr);
            if (top) sy += 9;
            if (open) sy = body(id, sx, sy, sr);
            m_sections.push_back({id, {sx, from, sr, sy}});
            return sy + (list ? 4 : 2);
        };
        auto over = [&](float top) {
            float at = right;
            if (m_height > m_shown + 1) at -= 0;
            at = push(at, top + 15, L"Original view", 0, Do::Original, L"") - 6;
            at = push(at, top + 15, L"", 0xE713, Do::Gear, L"") - 6;
            if (mine) push(at, top + 15, L"Edit", 0, Do::EditHome, L"");
        };
        if (!ed) {
            if (buttons) y += 3;
            const float top = y;
            if (show.empty() && buttons) y += 44;
            for (size_t i = 0; i < show.size(); i++) {
                const bool lead = buttons && first;
                first = false;
                auto isList = [&](size_t k) { return k < show.size() && (show[k] == L"new" || show[k] == L"rec"); };
                if (isList(i) && isList(i + 1) && right - x >= 640) {
                    const float half = (right - x - 18) / 2;
                    const float a = plainSection(show[i], x, y, x + half, lead), b = plainSection(show[i + 1], x + half + 18, y, right, lead);
                    y = std::max(a, b);
                    i++;
                } else y = plainSection(show[i], x, y, right, lead);
            }
            if (buttons) over(top);
            return y + m_scroll + 16;
        }

        // Each in its frame, under a strip that moves it, sets it or hides it.
        for (auto& id : show) {
            const bool list = id == L"new" || id == L"rec", options = m_options == id, held = !m_grabCard && m_grab == id;
            const float from = y;
            auto& tall = m_framed[id];  // As it came out last time; right from the second frame on.
            Rect box{x, from, right, from + std::max(60.0f, tall)};
            fill(box, m_p.bg < 0x808080 ? 0x1B1F22 : 0xF3F7FA, 9);
            if (held) outline(box, m_p.accent, 9);
            else dashed(box, m_p.bg < 0x808080 ? 0x2F7396 : 0x7FB2D0, 9);
            const float mid = from + 19;
            spot({x, from, right, from + 36}, Do::GrabSection, id);
            glyph(0xE76F, {x + 8, from + 4, x + 34, from + 34}, 14, m_p.accent);
            text(nameOf(id), {x + 42, from + 4, right - 170, from + 34}, {.size = 12.5f, .weight = 600, .color = m_p.text});
            float at = push(right - 8, mid, L"", 0xE7B3, Do::HideSection, id, false, true) - 2;
            at = push(at, mid, L"", 0xE70D, Do::MoveDown, id, false, true) - 2;
            at = push(at, mid, L"", 0xE70E, Do::MoveUp, id, false, true) - 4;
            push(at, mid, L"Options", 0, Do::Options, id, false, !options);
            y += 38;
            if (options) {
                Rect o{x + 10, y, right - 10, y + 40};
                fill(o, m_p.bg < 0x808080 ? 0x22282C : 0xE7EEF3, 7);
                text(list ? L"Files shown" : L"Card size", {o.left + 12, o.top, o.right, o.bottom}, {.size = 12, .color = m_p.text});
                float end = o.right - 10;
                auto pick = [&](const std::wstring& name, bool on, Do what, const std::wstring& arg) {
                    const float w = std::max(32.0f, text(name, {0, 0, 200, 20}, {.size = 11.5f, .draw = false}).width + 20);
                    Rect r{end - w, y + 7, end, y + 33};
                    fill(r, on ? m_p.chip : hot(r) ? m_p.hover : m_p.token, 4);
                    outline(r, on ? m_p.accent : m_p.line, 4);
                    text(name, r, {.size = 11.5f, .color = on ? m_p.chipText : m_p.text2, .align = 1});
                    spot(r, what, arg);
                    end -= w - 1;
                };
                if (list) for (int n = 8; n >= 2; n -= 2) pick(std::to_wstring(n), lay.rowsOf(id) == n, Do::Rows, std::to_wstring(n) + id);
                else for (int n = 2; n >= 0; n--) pick(n == 0 ? L"Small" : n == 1 ? L"Normal" : L"Large", lay.sizeOf(id) == n, Do::Size, std::to_wstring(n) + id);
                y += 48;
            }
            y = body(id, x + 10, y, right - 10) + 4;
            if (tall != y - from) tall = y - from, InvalidateRect(m_hwnd, nullptr, FALSE);
            m_sections.push_back({id, {x, from, right, y}});
            y += 12;
        }
        if (!lay.hidden.empty() || !lay.hiddenCards.empty()) {
            const float from = y, tall = 38 + 32.0f * (lay.hidden.size() + lay.hiddenCards.size());
            dashed({x, from, right, from + tall}, m_p.text3, 9);
            text(L"Hidden", {x + 14, from + 4, right, from + 34}, {.size = 12.5f, .weight = 600, .color = m_p.text});
            y += 34;
            auto one = [&](const std::wstring& name, Do what, const std::wstring& arg) {
                text(name, {x + 14, y, right - 80, y + 32}, {.size = 12, .color = m_p.text2});
                push(right - 10, y + 16, L"Show", 0, what, arg);
                y += 32;
            };
            for (auto& id : lay.hidden) one(nameOf(id), Do::ShowSection, id);
            for (auto& [id, name] : lay.hiddenCards) one(name, Do::ShowCard, id);
            y = from + tall + 8;
        }
        m_target->PopAxisAlignedClip();
        m_clipTop = 0;
        fill({0, 0, width, bar}, m_p.chip);
        fill({0, bar - 1, width, bar}, m_p.accent);
        spot({0, 0, width, bar}, Do::None, L"");
        float at = push(width - 14, bar / 2, L"Done", 0, Do::EditHome, L"0", true) - 7;
        at = push(at, bar / 2, m_undo ? L"Undo reset" : L"Reset", 0, Do::ResetHome, L"");
        text(L"Drag a section by its strip, or drag cards into any order. The X hides a card.", {16, 0, at - 10, bar}, {.size = 12, .color = m_p.chipText});
        return y + m_scroll + 16;
    }

    enum Look { Tiles, Natural, List };
    struct Style2 {
        int size = 150, look = Tiles, sort = 0;  // Newest, name, largest.
        int row = 42;                            // How tall a row of the list is.
        wchar_t drive = 0;
    };
    struct Band {
        float y, h;
        int first, count;
        std::wstring title;  // Of a heading, which has no files.
        bool bad;
    };

    // ---- A category, or a "See all": a page of its own.

    struct Kind2 { const wchar_t *query, *name; int size, look; float tall; };
    const Kind2& about() const {
        static constexpr Kind2 search{L"", L"Search", 150, List, 1};
        if (!m_own) return search;
        static constexpr Kind2 all[] = {
            {L"type:image", L"Photos", 178, Tiles, 1},         {L"type:video", L"Videos", 220, Tiles, .5625f},
            {L"type:audio", L"Audio", 120, List, 1},           {L"type:document", L"Documents", 150, Tiles, 1.333f},
            {L"type:archive", L"Archives", 120, List, 1},      {L"type:app", L"Apps", 120, List, 1},
            {L"bin:", L"Recycle Bin", 150, Tiles, 1},
            {L"opened:", L"Recently opened", 150, List, 1},    {L"new:", L"New files", 150, List, 1}};
        for (auto& k : all)
            if (m_query.rfind(k.query, 0) == 0) return k;
        return all[8];
    }
    // How this category was last left. Kept in the registry, one value each.
    Style2& style() {
        auto& k = about();
        auto it = m_styles.find(k.name);
        if (it != m_styles.end()) return it->second;
        Style2 s{k.size, k.look};
        wchar_t v[64];
        DWORD n = sizeof v;
        int size, look, sort, drive, row = 42;
        if (!RegGetValueW(HKEY_CURRENT_USER, L"Software\\Filet-Explorer\\Pages", k.name, RRF_RT_REG_SZ, nullptr, v, &n) &&
            swscanf_s(v, L"%d %d %d %d %d", &size, &look, &sort, &drive, &row) >= 4) {
            s.row = std::clamp(row, 34, 120);
            s.size = std::clamp(size, 80, 360);
            s.look = std::clamp(look, 0, 2);
            s.sort = std::clamp(sort, 0, 2);
            if (drive >= L'A' && drive <= L'Z' && GetLogicalDrives() >> (drive - L'A') & 1) s.drive = (wchar_t)drive;
        }
        return m_styles[k.name] = s;
    }
    void keep() {
        auto& s = style();
        auto v = std::to_wstring(s.size) + L" " + std::to_wstring(s.look) + L" " + std::to_wstring(s.sort) + L" " + std::to_wstring((int)s.drive) + L" " + std::to_wstring(s.row);
        RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Filet-Explorer\\Pages", about().name, REG_SZ, v.c_str(), (DWORD)(v.size() + 1) * 2);
    }
    // The slider and Ctrl + wheel change the tiles, or the rows of a list.
    int extent() { return style().look == List ? style().row : style().size; }
    std::pair<int, int> extents() { return style().look == List ? std::pair{34, 120} : std::pair{80, 360}; }
    void resize(int to) {
        auto [low, high] = extents();
        (style().look == List ? style().row : style().size) = std::clamp(to, low, high);
        m_laid = nullptr;
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    void slide(float x) {
        auto [low, high] = extents();
        resize(low + (int)std::lround((x - m_slider.left - 7) / (m_slider.right - m_slider.left - 14) * (high - low)));
    }

    static std::wstring dated(uint32_t when) {
        time_t now = time(nullptr), t = when;
        tm a, b;
        localtime_s(&a, &now);
        localtime_s(&b, &t);
        tm start = a;
        start.tm_hour = start.tm_min = start.tm_sec = 0;
        time_t today = mktime(&start);
        if (t >= today) return L"Today";
        if (t >= today - 86400) return L"Yesterday";
        if (t >= today - 6 * 86400) return L"This week";
        wchar_t m[64];
        wcsftime(m, 64, a.tm_year == b.tm_year && a.tm_mon == b.tm_mon ? L"Earlier in %B" : L"%B %Y", &b);
        return m;
    }
    int bandOf(int row) const {
        for (size_t i = 0; i < m_bands.size(); i++)
            if (m_bands[i].count && row >= m_bands[i].first && row < m_bands[i].first + m_bands[i].count) return (int)i;
        return -1;
    }
    float shape(const Row& f) const {
        auto it = m_shapes.find(f.path);
        return it == m_shapes.end() ? (f.kind == 2 ? 1.78f : 1.33f) : it->second;
    }

    // Works out where everything goes, keeping the file at the top in place.
    // The words under a tile: how much bigger than usual, and the room they take.
    static float grown(float w) { return 1 + std::clamp((w - 150) / 210, 0.0f, 1.0f) * .35f; }
    static float under(float w) { return w >= 130 ? 40 * grown(w) : 24; }
    struct Head {
        int before;
        std::wstring text;
        bool bad;
    };
    void arrange(const std::shared_ptr<const Found>& found, float width, const std::vector<Head>& heads) {
        int top = -1;
        float inside = 0;
        if (m_scroll > 0) for (auto& b : m_bands)
            if (b.count && b.y + b.h > m_scroll) {
                top = b.first;
                inside = m_scroll - b.y;
                break;
            }
        m_laid = found;
        m_laidWidth = width;
        m_bands.clear();
        auto& s = style();
        auto& rows = found->rows;
        const bool dates = m_own && s.sort == 0;
        float y = dates || !heads.empty() ? 0.0f : 6.0f;
        size_t head = 0;
        for (size_t i = 0; i < rows.size() || head < heads.size();) {
            for (; head < heads.size() && heads[head].before <= (int)i; head++, y += 28) m_bands.push_back({y, 28, (int)i, 0, heads[head].text, heads[head].bad});
            size_t end = head < heads.size() ? std::min<size_t>(rows.size(), heads[head].before) : rows.size();
            if (i >= end) {
                if (head >= heads.size()) break;
                continue;
            }
            if (dates) {
                auto title = dated(rows[i].when);
                end = i + 1;
                while (end < rows.size() && dated(rows[end].when) == title) end++;
                m_bands.push_back({y, 34, (int)i, 0, inBin() ? L"Deleted " + lowered(title) : title, false});
                y += 34;
            }
            if (s.look == List) {
                for (; i < end; i++, y += s.row) m_bands.push_back({y, (float)s.row, (int)i, 1, {}, false});
            } else if (s.look == Natural) {
                while (i < end) {
                    // As many as fit, then stretched to the full width together.
                    float want = s.size * .8f, sum = 0;
                    size_t n = i;
                    while (n < end && (n == i || sum * want + (n - i) * 6 < width)) sum += shape(rows[n++]);
                    float h = (width - (n - i - 1) * 6) / sum;
                    if (n == end) h = std::min(h, want);
                    h = std::min(h, want * 1.6f);
                    m_bands.push_back({y, h + 6, (int)i, (int)(n - i), {}, false});
                    y += h + 6;
                    i = n;
                }
            } else {
                int columns = std::max(1, (int)((width + 8) / (s.size + 8)));
                float w = (width - 8 * (columns - 1)) / columns, h = (w - 8) * about().tall + 8 + under(w) - 4;
                for (; i < end; i += columns, y += h + 8) m_bands.push_back({y, h + 8, (int)i, (int)std::min<size_t>(columns, end - i), {}, false});
                i = end;
            }
        }
        m_tall = y;
        if (top >= 0)
            if (int b = bandOf(top); b >= 0) m_scroll = std::max(0.0f, m_bands[b].y + std::min(inside, m_bands[b].h));
    }

    void item(Rect r, const Row& f, int index, bool names) {
        const bool picked = m_picked.count(f.path) != 0;
        bool over = hot(r), chosen = picked || (m_picked.empty() && (m_keyed || !m_own) && index == m_row);
        if (names && (over || chosen)) fill(r, picked ? m_p.chip : m_p.hover, 6);
        spot(r, f.dir ? Do::Go : Do::Launch, f.path, index, true);
        if (!m_spots.empty() && m_spots.back().arg == f.path) m_spots.back().tile = true;
        Rect p = names ? Rect{r.left + 4, r.top + 4, r.right - 4, r.bottom - under(r.right - r.left)} : r;
        float wide_ = std::max(p.right - p.left, p.bottom - p.top) * GetDpiForWindow(m_hwnd) / 96;
        auto pic = picture(p, f, wide_ <= 96 ? 96 : wide_ <= 256 ? 256 : 512, 5);
        if (!pic) {
            fill(p, m_p.card, 5);
            float s = std::min(56.0f, (p.right - p.left) * .4f), x = (p.left + p.right - s) / 2, y = (p.top + p.bottom - s) / 2;
            if (f.dir) folderIcon({(p.left + p.right - 24) / 2, (p.top + p.bottom - 24) / 2, 0, 0});
            else if (float a = std::min(80.0f, (p.right - p.left) * .46f) / 2, cx = (p.left + p.right) / 2, cy = (p.top + p.bottom) / 2;
                     !(isMedia(f) && soonThere(f, wide_ <= 96 ? 96 : wide_ <= 256 ? 256 : 512)) && !appIcon({cx - a, cy - a, cx + a, cy + a}, f)) {
                glyph(KindGlyph[f.kind], {x, y, x + s, y + s}, s * .6f, m_p.text3);
                // What it is, for the kinds that have no picture of their own.
                size_t dot = f.name.rfind(L'.');
                if (dot != std::wstring::npos && f.name.size() - dot <= 6 && s >= 36) {
                    std::wstring type = f.name.substr(dot + 1);
                    CharUpperBuffW(type.data(), (DWORD)type.size());
                    text(type, {p.left, y + s - 4, p.right, y + s + 14}, {.size = 11, .weight = 600, .color = m_p.text3, .align = 1});
                }
            }
        } else if (hasApp(f)) {
            // Over a page of the document, in the corner, as Explorer has it.
            float a = std::clamp((p.right - p.left) * .2f, 18.0f, 34.0f);
            appIcon({p.right - a - 5, p.bottom - a - 5, p.right - 5, p.bottom - 5}, f);
        } else if (!names) {
            float is = (float)pic->width / pic->height;
            auto& known = m_shapes[f.path];
            if (std::abs(known - is) > .02f) known = is, m_reshape = true;
        }
        if (auto own = f.kind == 2 ? m_thumbs.get(f.path, f.when, wide_ <= 96 ? 96 : wide_ <= 256 ? 256 : 512, true) : nullptr; own && own->seconds) {
            wchar_t t[32];
            uint32_t n = own->seconds;
            if (n >= 3600) swprintf_s(t, L"%u:%02u:%02u", n / 3600, n / 60 % 60, n % 60);
            else swprintf_s(t, L"%u:%02u", n / 60, n % 60);
            float w = text(t, {0, 0, 99, 16}, {.size = 10.5f, .draw = false}).width + 10;
            Rect b{p.right - w - 5, p.bottom - 21, p.right - 5, p.bottom - 5};
            m_brush->SetColor(D2D1::ColorF(0, .66f));
            m_target->FillRoundedRectangle({b, 3, 3}, m_brush.get());
            text(t, b, {.size = 10.5f, .color = 0xFFFFFF, .align = 1});
        }
        if (picked && !names) {
            m_brush->SetColor(D2D1::ColorF(m_p.accent, .28f));
            m_target->FillRoundedRectangle({p, 5, 5}, m_brush.get());
        }
        if (!names && (over || chosen)) {
            color(m_p.accent);
            m_target->DrawRoundedRectangle({{p.left + 1, p.top + 1, p.right - 1, p.bottom - 1}, 5, 5}, m_brush.get(), 2);
            if (over) {
                Rect b{p.left, p.bottom - 22, p.right, p.bottom};
                m_brush->SetColor(D2D1::ColorF(0, .66f));
                m_target->FillRectangle(b, m_brush.get());
                text(f.name, {b.left + 6, b.top, b.right - 6, b.bottom}, {.size = 11, .color = 0xFFFFFF});
            }
        }
        if (names) {
            float w = r.right - r.left, k = grown(w), size = std::round(12 * k * 2) / 2;
            text(f.name, {p.left + 2, p.bottom + 3, p.right, p.bottom + 3 + 18 * k}, {.size = size, .color = m_p.text, .mark = m_marked});
            if (w >= 130) text(bytes(f.size), {p.left + 2, p.bottom + 3 + 17 * k, p.right, p.bottom + 3 + 33 * k}, {.size = size - 1, .color = m_p.text3});
        }
    }

    // The files themselves, below `head`, in the look chosen.
    void files(const std::shared_ptr<const Found>& found, float width, float head, const std::vector<Head>& heads) {
        auto& s = style();
        const float inner = width - 32, room = m_viewHeight - head;
        if (found != m_laid || inner != m_laidWidth || std::exchange(m_reshape, false)) arrange(found, inner, heads);
        if (m_reveal) {
            m_reveal = false;
            if (int b = bandOf(m_row); b >= 0) m_scroll = std::clamp(m_scroll, std::max(0.0f, m_bands[b].y + m_bands[b].h - room + 8), std::max(0.0f, m_bands[b].y - 34));
        }
        m_scroll = std::clamp(m_scroll, 0.0f, std::max(0.0f, m_tall + 12 - room));
        m_clipTop = head;
        m_target->PushAxisAlignedClip({0, head, width, m_viewHeight}, D2D1_ANTIALIAS_MODE_ALIASED);
        auto at = std::upper_bound(m_bands.begin(), m_bands.end(), m_scroll, [](float y, const Band& b) { return y < b.y + b.h; });
        const std::wstring* pinned = nullptr;
        if (m_own)
            for (auto b = at; b != m_bands.begin();)
                if (!(--b)->title.empty()) {
                    pinned = &b->title;
                    break;
                }
        for (; at != m_bands.end(); ++at) {
            float y = head + at->y - m_scroll;
            if (y > m_viewHeight) {
                // The next two screens, ready before they are scrolled to.
                const float dpi = GetDpiForWindow(m_hwnd) / 96.0f;
                for (; at != m_bands.end() && head + at->y - m_scroll < m_viewHeight * 3; ++at)
                    for (int i = at->first; i < at->first + at->count; i++) {
                        auto& f = found->rows[i];
                        if (!isMedia(f)) continue;
                        float px = s.look == List ? (at->h - 12) * dpi : std::max((float)s.size, at->h) * dpi;
                        m_thumbs.get(f.path, f.when, s.look == List ? (px > 96 ? 256 : 96) : px <= 96 ? 96 : px <= 256 ? 256 : 512, f.kind == 2, true);
                    }
                break;
            }
            if (!at->count && m_own) {
                text(at->title, {18, y + 4, width - 20, y + 32}, {.size = 12.5f, .weight = 600, .color = m_p.text});
            } else if (!at->count) {
                float used = text(at->title, {26, y, width - 18, y + 28}, {.size = 11.5f, .color = at->bad ? 0xFCBF49 : m_p.text2}).width;
                fill({36 + used, y + 14, width - 18, y + 15}, m_p.line);
            } else if (s.look == List) {
                line({m_own ? 14.0f : 18.0f, y, width - 18, y + at->h}, found->rows[at->first], true, at->first);
            } else {
                float x = 14, h = at->h - (s.look == Natural ? 6 : 8);
                int columns = std::max(1, (int)((inner + 8) / (s.size + 8)));
                for (int i = at->first; i < at->first + at->count; i++) {
                    float w = s.look == Natural ? shape(found->rows[i]) * h : (inner - 8 * (columns - 1)) / columns;
                    item({x, y, x + w, y + h}, found->rows[i], i, s.look == Tiles);
                    x += w + (s.look == Natural ? 6 : 8);
                }
            }
        }
        if (pinned) {
            fill({0, head, width - 10, head + 30}, m_p.bg);
            text(*pinned, {18, head + 2, width - 20, head + 30}, {.size = 12.5f, .weight = 600, .color = m_p.text});
        }
        m_target->PopAxisAlignedClip();
        m_clipTop = 0;
        if (m_reshape) InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    // Joined buttons, one group after another, and the size slider at the end.
    struct Part {
        std::wstring label, arg;
        bool on;
    };
    float wideOf(const Part& p) { return text(p.label, {0, 0, 200, 20}, {.draw = false}).width + 20; }
    float controlsWidth(const std::vector<std::vector<Part>>& groups) {
        float total = 130;
        for (auto& g : groups) {
            for (auto& p : g) total += wideOf(p);
            total += 8;
        }
        return total;
    }
    void controls(const std::vector<std::vector<Part>>& groups, float x, float y, float tall) {
        for (auto& g : groups) {
            float from = x;
            for (auto& p : g) x += wideOf(p);
            fill({from, y, x, y + tall}, m_p.token, 5);
            outline({from, y, x, y + tall}, m_p.line, 5);
            x = from;
            for (auto& p : g) {
                Rect r{x, y, x + wideOf(p), y + tall};
                if (p.on) fill(r, m_p.chip, 5), outline(r, m_p.accent, 5);
                else if (hot(r)) fill(r, m_p.hover, 5);
                text(p.label, r, {.color = p.on ? m_p.chipText : m_p.text2, .align = 1});
                spot(r, Do::Style, p.arg);
                x = r.right;
            }
            x += 8;
        }
        auto [low, high] = extents();
        m_slider = {x + 4, y, x + 126, y + tall};
        float mid = y + tall / 2, knob = m_slider.left + 7 + (m_slider.right - m_slider.left - 14) * (extent() - low) / (float)(high - low);
        fill({m_slider.left, mid - 2, m_slider.right, mid + 2}, m_p.track, 2);
        fill({m_slider.left, mid - 2, knob, mid + 2}, m_p.accent, 2);
        color(m_p.accent);
        m_target->FillEllipse({{knob, mid}, 7, 7}, m_brush.get());
        spot(m_slider, Do::Slide, L"");
    }

    float page(float width) {
        auto& s = style();
        auto& k = about();
        const bool recent = m_query.rfind(L"opened:", 0) == 0, two = width < 780, bin = inBin();
        const float bar = two ? 84.0f : 47.0f, head = bar + (bin ? 41 : 0);
        auto found = m_data.found();
        if (found && found->query != m_query) found = nullptr;
        m_rows = found ? (int)found->rows.size() : 0;
        if (found) {
            m_marked.clear();
            files(found, width, head, {});
            if (!recent && found->answered && found->rows.size() < found->total && m_want <= found->rows.size() && m_scroll + (m_viewHeight - head) * 3 > m_tall) {
                m_want = (uint32_t)found->rows.size() + 1000;
                ask();
            }
            m_clipTop = head;
            m_target->PushAxisAlignedClip({0, head, width, m_viewHeight}, D2D1_ANTIALIAS_MODE_ALIASED);
            if (!m_rows && !found->busy) text(!bin ? L"Nothing here." : m_query.size() > 4 || m_binKind || s.drive ? L"Nothing in the bin matches." : L"The Recycle Bin is empty.", {18, head + 14, width, head + 40}, {.size = 12, .color = m_p.text3});
            m_target->PopAxisAlignedClip();
            m_clipTop = 0;
        }
        // The bar stays put. It is drawn last and its spots win.
        Rect back{12, 9, 40, 37};
        if (hot(back)) fill(back, m_p.hover, 5);
        glyph(0xE72B, back, 14, m_p.text);
        spot(back, Do::Home, L"");
        float tw = text(k.name, {48, 8, width - 12, 38}, {.size = 16, .weight = 600, .color = m_p.text}).width;
        if (found) text(grouped(found->total) + (bin && found->bytes ? L" \u00B7 " + bytes(found->bytes) : L""), {48 + tw + 8, 10, width - 12, 38}, {.size = 12, .color = m_p.text3});
        std::vector<std::vector<Part>> groups;
        if (!recent) {
            std::vector<Part> drives{{L"All", L"d*", !s.drive}};
            std::wstring there = m_fixed;
            if (!bin && settings::showsPhones(m_query))
                for (auto& d : m_network) if (d.folders || d.done) there += d.letter;
            // One that was chosen and is gone since would show nothing.
            if (s.drive && there.find(s.drive) == std::wstring::npos && !m_network.empty()) s.drive = 0, drives[0].on = true, ask();
            for (wchar_t c : there) drives.push_back({std::wstring{c, L':'}, std::wstring(L"d") + c, s.drive == c});
            groups.push_back(std::move(drives));
            groups.push_back({{bin ? L"Deleted" : L"Newest", L"s0", s.sort == 0}, {L"Name", L"s1", s.sort == 1}, {L"Largest", L"s2", s.sort == 2}});
        }
        std::vector<Part> looks{{L"Tiles", L"l0", s.look == Tiles}};
        if (k.tall < 1.1f && k.look == Tiles) looks.push_back({L"Natural", L"l1", s.look == Natural});
        looks.push_back({L"List", L"l2", s.look == List});
        groups.push_back(std::move(looks));
        controls(groups, two ? 14 : width - 14 - controlsWidth(groups), two ? 46.0f : 10.0f, 27);
        if (bin) {
            fill({0, bar - 1, width, bar}, m_p.edge);
            float x = 14;
            const float y = bar + 7;
            static constexpr struct { const wchar_t *name, *arg; int kind; } Types[] = {{L"All", L"t0", 0}, {L"Photos", L"t1", 1}, {L"Videos", L"t2", 2}, {L"Audio", L"t3", 3}, {L"Documents", L"t4", 4}, {L"Archives", L"t5", 5}, {L"Folders", L"t8", 8}, {L"Other", L"t9", 9}};
            float right = width - 14;
            static constexpr struct { const wchar_t *name, *arg; } Does[] = {{L"Original view", L"O"}, {L"Empty bin", L"E"}, {L"Restore all", L"R"}};
            for (auto& d : Does) {
                if (d.arg[0] != L'O' && !m_rows) continue;
                const float w = text(d.name, {0, 0, 200, 20}, {.size = 11.5f, .draw = false}).width + 20;
                Rect r{right - w, y, right, y + 26};
                fill(r, hot(r) ? m_p.hover : m_p.token, 5);
                outline(r, m_p.line, 5);
                text(d.name, r, {.size = 11.5f, .color = d.arg[0] == L'E' ? (m_p.bg < 0x808080 ? 0xFF99A4 : 0xC42B1C) : m_p.text2, .align = 1});
                spot(r, Do::Bin, d.arg);
                right -= w + 6;
            }
            for (auto& t : Types) {
                const float w = text(t.name, {0, 0, 200, 20}, {.size = 11.5f, .draw = false}).width + 22;
                if (x + w > right - 6) break;
                Rect r{x, y, x + w, y + 26};
                const bool on = m_binKind == t.kind;
                fill(r, on ? m_p.chip : hot(r) ? m_p.hover : m_p.token, 13);
                outline(r, on ? m_p.accent : m_p.line, 13);
                text(t.name, r, {.size = 11.5f, .color = on ? m_p.chipText : m_p.text2, .align = 1});
                spot(r, Do::Style, t.arg);
                x += w + 5;
            }
        }
        fill({0, head - 1, width, head}, m_p.edge);
        return found ? head + m_tall + 12 : head;
    }

    float results(float width) {
        float x = 16, y = 8;
        // The chips stay put while the results move under them.
        struct Chip { std::wstring label, arg; };
        std::vector<Chip> reach;
        if (!m_folder.empty()) {
            size_t cut = m_folder.find_last_not_of(L'\\'), from = m_folder.rfind(L'\\', cut);
            reach.push_back({(from == std::wstring::npos ? m_folder : m_folder.substr(from + 1, cut - from)) + L" and below", L"here"});
        }
        reach.push_back({L"This PC", L"pc"});
        auto places = m_data.places();
        bool phones = places && std::any_of(places->begin(), places->end(), [](auto& p) { return p.network; });
        for (wchar_t c : m_fixed) reach.push_back({std::wstring{c, L':'}, std::wstring{c, L':'}});
        if (phones) reach.push_back({L"Everywhere", L"all"});
        std::vector<std::vector<Part>> looks{{{L"List", L"l2", style().look == List}, {L"Tiles", L"l0", style().look != List}}};
        float chips = 16;
        for (auto& c : reach) chips += text(c.label, {0, 0, 400, 20}, {.size = 11.5f, .draw = false}).width + 30;
        const float need = controlsWidth(looks);
        const bool own_line = chips + need + 14 > width;
        const float bottom = own_line ? 97.0f : 66.0f;
        auto found = m_data.found();
        bool current = found && found->query == m_query;
        m_rows = found ? (int)found->rows.size() : 0;
        m_marked.clear();
        for (size_t i = 0; i < m_query.size();) {
            size_t e = std::min(m_query.find(L' ', i), m_query.size());
            auto word = m_query.substr(i, e - i);
            if (!word.empty() && word.find_first_of(L":*?\"") == std::wstring::npos) { m_marked = word; break; }
            i = e + 1;
        }
        if (found) {
            // Headings sit between the groups, or over a list that has a name.
            std::vector<Head> heads;
            int n = 0;
            for (auto& g : found->groups) {
                heads.push_back({n, g.label + L" \u00B7 " + g.note, g.bad});
                n += g.rows;
            }
            if (heads.empty() && m_rows && m_query.rfind(L"opened:", 0) == 0) heads.push_back({0, L"Recently opened, last opened first \u00B7 " + grouped(found->total), false});
            if (heads.empty() && m_rows && m_query.rfind(L"new:", 0) == 0) heads.push_back({0, L"New files, newest first \u00B7 " + grouped(found->total), false});
            files(found, width, bottom, heads);
            if (!m_rows && current && heads.empty() && !found->busy)
                text(m_reach == L"pc" && phones ? L"No file or folder on this PC matches. Try Everywhere to include your phones." : L"No file or folder here matches.",
                     {x + 8, bottom + 16, width, bottom + 48}, {.size = 12, .color = m_p.text3});
            if (found->busy && current) {
                float at = std::fmod((float)(GetTickCount64() % 1200) / 1200.0f, 1.0f) * width * 1.35f - width * .35f;
                fill({at, bottom, at + width * .35f, bottom + 2}, m_p.accent);
                SetTimer(m_hwnd, BusyTimer, 30, nullptr);
            }
        }
        controls(looks, own_line ? 14 : width - 14 - need, own_line ? 64.0f : 6.0f, 25);
        for (auto& c : reach) {
            float w = text(c.label, {0, 0, 400, 20}, {.size = 11.5f, .draw = false}).width + 24;
            Rect r{x, y, x + w, y + 23};
            bool on = m_reach == c.arg;
            if (on) fill(r, m_p.chip, 11.5f);
            else if (hot(r)) fill(r, m_p.hover, 11.5f);
            outline(r, on ? m_p.accent : m_p.line, 11.5f);
            text(c.label, r, {.size = 11.5f, .color = on ? m_p.chipText : m_p.text2, .align = 1});
            spot(r, Do::Reach, c.arg);
            x += w + 6;
        }
        x = 16;
        y += 29;
        // Finished filters, each with a cross that takes it out again.
        for (size_t i = 0; i < m_query.size();) {
            size_t e = m_query.find(L' ', i);
            bool last = e == std::wstring::npos;
            if (last) e = m_query.size();
            auto word = m_query.substr(i, e - i);
            size_t colon = word.find(L':');
            auto field = word.substr(0, colon);
            bool filter = colon != std::wstring::npos && colon + 1 < word.size() &&
                          (field == L"type" || field == L"ext" || field == L"size" || field == L"modified" || field == L"new" || field == L"opened");
            if (filter && (!last || field == L"new" || field == L"opened" || field == L"type")) {
                std::wstring rest = m_query.substr(0, i) + (last ? L"" : m_query.substr(e + 1));
                while (!rest.empty() && rest.back() == L' ' && last) rest.pop_back();
                float w = text(word, {0, 0, 300, 20}, {.size = 10.5f, .draw = false}).width + 30;
                Rect r{x, y, x + w, y + 20};
                fill(r, m_p.chip, 10);
                outline(r, m_p.accent, 10);
                text(word, {x + 9, y, x + w - 18, y + 20}, {.size = 10.5f, .color = m_p.chipText});
                glyph(0xE711, {x + w - 19, y, x + w - 5, y + 20}, 8, m_p.chipText);
                spot(r, Do::Query, rest);
                x += w + 6;
            }
            i = e + 1;
        }
        // The filter being typed is offered its values.
        std::vector<Chip> tokens;
        size_t cut = m_query.rfind(L' ');
        std::wstring head = cut == std::wstring::npos ? L"" : m_query.substr(0, cut + 1), tail = m_query.substr(head.size());
        auto offer = [&](const wchar_t* label, const wchar_t* add, bool replace) {
            std::wstring base = replace ? head : m_query + (m_query.empty() || m_query.back() == L' ' ? L"" : L" ");
            tokens.push_back({label, base + add});
        };
        if (tail == L"type:")
            for (auto k : {L"image", L"video", L"audio", L"document", L"archive", L"app", L"code", L"folder"}) offer(k, (std::wstring(L"type:") + k + L" ").c_str(), true);
        else if (tail == L"ext:")
            for (auto k : {L"pdf", L"docx", L"png", L"jpg", L"mp4", L"zip"}) offer(k, (std::wstring(L"ext:") + k + L" ").c_str(), true);
        else {
            offer(L"type:", L"type:", false);
            offer(L"ext:", L"ext:", false);
            offer(L"size: over 10 MB", L"size:>10mb ", false);
            offer(L"modified: last 7 days", L"modified:7d ", false);
            tokens.push_back({L"opened: recently", L"opened:recently"});
            tokens.push_back({L"new: last 7 days", L"new:7d"});
        }
        for (auto& c : tokens) {
            float w = text(c.label, {0, 0, 300, 20}, {.size = 11, .draw = false}).width + 16;
            Rect r{x, y, x + w, y + 20};
            fill(r, hot(r) ? m_p.hover : m_p.token, 4);
            text(c.label, r, {.size = 11, .color = m_p.text2, .align = 1});
            spot(r, Do::Query, c.arg);
            x += w + 6;
        }
        fill({0, bottom - 1, width, bottom}, m_p.edge);
        return found ? bottom + m_tall + 12 : bottom;
    }

    void paint() {
        RECT c;
        GetClientRect(m_hwnd, &c);
        float dpi = (float)GetDpiForWindow(m_hwnd);
        auto size = D2D1::SizeU(std::max(1L, c.right), std::max(1L, c.bottom));
        if (!m_target) {
            m_bitmaps.clear();
            m_pictures.clear();
            m_categoryIcons.clear();
            if (FAILED(m_d2d->CreateHwndRenderTarget(D2D1::RenderTargetProperties(), D2D1::HwndRenderTargetProperties(m_hwnd, size, D2D1_PRESENT_OPTIONS_IMMEDIATELY), m_target.put()))) return;
            m_target->CreateSolidColorBrush(D2D1::ColorF(0), m_brush.put());
            m_target->CreateSolidColorBrush(D2D1::ColorF(0), m_mark.put());
        }
        m_target->Resize(size);
        m_target->SetDpi(dpi, dpi);
        if (!m_looked || GetTickCount64() - m_looked > 2000) {
            m_looked = GetTickCount64();
            m_p = m_dark.value_or(appsDark()) ? Dark : Light;
            m_fixed.clear();
            for (DWORD all = GetLogicalDrives(), i = 0; i < 26; i++) {
                wchar_t root[] = {wchar_t(L'A' + i), L':', L'\\', 0};
                if (all >> i & 1 && GetDriveTypeW(root) == DRIVE_FIXED) m_fixed += root[0];
            }
        }
        const float all = c.right * 96 / dpi;
        const bool side = m_side && m_query.empty() && !m_host.choose && m_only.empty();
        m_sideFrom = side ? std::max(0.0f, all - SideWide) : 1e6f;
        // Beside the page when there is room, else over it.
        float width = m_wide = side && all >= 700 ? all - SideWide : all;
        const float whole = c.bottom * 96 / dpi;
        m_viewHeight = whole - 24;
        m_target->BeginDraw();
        m_target->Clear(D2D1::ColorF(m_p.bg));
        m_spots.clear();
        m_clipTop = 0;
        m_shown = m_viewHeight;
        m_target->PushAxisAlignedClip({0, 0, width, m_viewHeight}, D2D1_ANTIALIAS_MODE_ALIASED);
        m_height = m_query.empty() ? home(width) : m_own ? page(width) : results(width);
        if (m_height > m_shown + 1) {
            auto b = bar();
            const bool wide = m_barHot || m_barHeld;
            if (wide) fill({width - 12, 2, width - 2, m_shown - 2}, m_p.card, 5);
            fill({width - (wide ? 10.0f : 8.0f), b.top + 2, width - 4, b.top + b.tall - 2}, m_barHeld ? m_p.text2 : m_p.text3, wide ? 3.0f : 2.0f);
        }
        m_target->PopAxisAlignedClip();
        look(width);
        width = all;
        // The status line.
        fill({0, m_viewHeight, width, whole}, m_p.bg);
        fill({0, m_viewHeight, width, m_viewHeight + 1}, m_p.edge);
        if (side) panel(m_sideFrom, all);
        color(m_dot);
        m_target->FillEllipse({{21.5f, m_viewHeight + 12.5f}, 3.5f, 3.5f}, m_brush.get());
        float end = width - 12;
        if (m_off && !m_host.choose && width > 420) {
            m_onFoot = true;
            const bool over = std::exchange(m_onSide, true);
            const float w = text(L"Build the index", {0, 0, 200, 20}, {.size = 11, .weight = 600, .draw = false}).width + 20;
            Rect r{end - w, m_viewHeight + 3, end, whole - 2};
            const bool night = m_p.bg < 0x808080;
            fill(r, hot(r) ? (night ? 0x75D2FF : 0x1975C5) : m_p.accent, 4);
            text(L"Build the index", r, {.size = 11, .weight = 600, .color = night ? 0x00141Eu : 0xFFFFFFu, .align = 1});
            spot(r, Do::Network, L"build");
            end = r.left - 14;
            m_onSide = over;
            m_onFoot = false;
        } else if (const auto line = m_host.choose ? L"" : networkLine(); !line.empty() && width > 420) {
            m_onFoot = true;
            const bool over = std::exchange(m_onSide, true);
            if (m_paused || reading()) {
                const wchar_t* name = m_paused ? L"Resume" : L"Pause";
                const float w = text(name, {0, 0, 200, 20}, {.size = 11, .draw = false}).width + 18;
                Rect r{end - w, m_viewHeight + 3, end, whole - 2};
                fill(r, hot(r) ? m_p.hover : m_p.token, 4);
                outline(r, m_p.line, 4);
                text(name, r, {.size = 11, .color = m_p.text, .align = 1});
                spot(r, Do::Network, m_paused ? L"go" : L"pause");
                end = r.left - 8;
            }
            const float room = std::min(text(line, {0, 0, 900, 20}, {.size = 11.5f, .draw = false}).width + 2, (end - 32) * .6f);
            text(line, {end - room, m_viewHeight, end, whole}, {.size = 11.5f, .color = m_p.text2, .align = 2});
            end -= room + 14;
            m_onSide = over;
            m_onFoot = false;
        }
        text(m_status + selected(), {32, m_viewHeight, end, whole}, {.size = 11.5f, .color = m_p.text2});
        if (!m_said.empty()) {
            float w = text(m_said, {0, 0, 600, 20}, {.draw = false}).width + 32, l = (width - w) / 2;
            Rect r{l, m_viewHeight - 54, l + w, m_viewHeight - 20};
            fill(r, m_p.hover, 7);
            outline(r, m_p.track, 7);
            text(m_said, r, {.color = m_p.text, .align = 1});
        }
        HRESULT ended = m_target->EndDraw();
        if (ended == D2DERR_RECREATE_TARGET) {
            m_target = nullptr;
            m_brush = nullptr;
            m_mark = nullptr;
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
        if (m_scroll > std::max(0.0f, m_height - m_shown)) scroll(m_scroll);
    }

    HWND m_hwnd;
    FexHost m_host;
    winrt::com_ptr<ID2D1Factory> m_d2d;
    winrt::com_ptr<IDWriteFactory> m_write;
    winrt::com_ptr<ID2D1HwndRenderTarget> m_target;
    winrt::com_ptr<ID2D1SolidColorBrush> m_brush, m_mark;
    winrt::com_ptr<ID2D1PathGeometry> m_arc;
    std::map<std::tuple<int, int, bool>, winrt::com_ptr<IDWriteTextFormat>> m_formats;
    std::map<std::tuple<std::wstring, int, int, int, int, std::wstring>, winrt::com_ptr<IDWriteTextLayout>> m_texts;
    std::map<std::pair<int, int>, winrt::com_ptr<IDWriteInlineObject>> m_dots;
    std::wstring m_fixed;  // The letters of this PC's own drives.
    ULONGLONG m_looked = 0;
    std::map<HBITMAP, winrt::com_ptr<ID2D1Bitmap>> m_bitmaps;
    Palette m_p = Dark;
    std::vector<Spot> m_spots;
    std::set<std::wstring> m_shut;
    std::wstring m_query, m_folder, m_reach = L"pc", m_only, m_chosen, m_marked, m_said, m_status;
    D2D1_POINT_2F m_mouse{-1, -1};
    std::optional<bool> m_dark;  // Asked of the picker; else as Windows is set.
    int m_cards = -1;
    bool m_drivesOnly = false;
    bool m_warmed = false, m_barHot = false, m_barHeld = false;
    float m_barGrip = 0, m_wide = 0;
    UINT32 m_dot = 0x888888;
    static constexpr ULONGLONG OpeningAfter = 350;
    std::wstring m_opening;  // The place being opened, "" when none is.
    ULONGLONG m_openingAt = 0;
    bool m_pressed = false;
    D2D1_POINT_2F m_pressAt{};
    std::set<std::wstring, std::less<>> m_picked;  // Paths.
    std::wstring m_anchor;                          // The last one touched.
    std::shared_ptr<const Found> m_heldFound;       // Kept while rows of theirs are pointed at.
    std::shared_ptr<const Home> m_heldHome;
    bool m_mayDrag = false;
    std::vector<std::wstring> m_cut;
    static constexpr float SideWide = 318;
    bool m_side = false, m_onSide = false, m_onFoot = false, m_unkept = false;
    std::vector<crawl::Drive> m_network;
    uint64_t m_networkAt = 0, m_offAt = 0;
    crawl::Tool m_tool;
    uint64_t m_toolAt = 0;  // When the person last had it looked for.
    bool m_off = false, m_sure = false;  // The index was deleted; about to be.
    bool m_paused = false;
    float m_sideFrom = 1e6f, m_sideScroll = 0, m_sideTall = 0;
    std::set<std::wstring> m_sideShut;
    // Home as arranged, and while it is being arranged.
    Layout m_layout;
    unsigned long long m_layoutSeen = 0;
    bool m_moved = false;
    std::optional<Layout> m_undo;
    bool m_editing = false, m_inert = false, m_grabCard = false;
    std::wstring m_grab, m_options;
    std::vector<std::pair<std::wstring, D2D1_RECT_F>> m_sections;
    std::map<std::wstring, std::vector<std::wstring>> m_cardsNow;
    std::map<std::wstring, float> m_framed;
    std::vector<Row> m_heldNew, m_heldRecent;
    winrt::com_ptr<ID2D1StrokeStyle> m_dash;
    winrt::com_ptr<Drops> m_drops;
    std::wstring m_look;  // Shown large.
    int m_lookAt = 0, m_binKind = 0;
    bool m_onLook = false;
    HWND m_edit = nullptr;
    HFONT m_editFont = nullptr;
    std::wstring m_renaming, m_wasNamed;
    int m_late = 0;  // On letting go: 1 selects only this one, 2 takes it out.
    int m_hot = -1, m_down = -1, m_row = 0, m_rows = 0;
    float m_scroll = 0, m_height = 0, m_shown = 0, m_viewHeight = 0, m_clipTop = 0;
    bool m_tracking = false, m_reveal = false, m_own = false, m_wasOwn = false;
    // The page of a category.
    std::map<std::wstring, Style2> m_styles;
    std::vector<Band> m_bands;
    std::shared_ptr<const Found> m_laid;
    float m_laidWidth = 0, m_tall = 0;
    std::map<std::wstring, float> m_shapes;  // Width over height, as learned from the pictures.
    std::map<const Picture*, std::pair<std::shared_ptr<const Picture>, winrt::com_ptr<ID2D1Bitmap>>> m_pictures;
    std::map<std::pair<int, int>, winrt::com_ptr<ID2D1Bitmap>> m_categoryIcons;  // By kind and size.
    D2D1_RECT_F m_slider{};
    uint32_t m_want = 1000;
    bool m_sliding = false, m_keyed = false, m_reshape = false;
    Thumbs m_thumbs{[h = m_hwnd] { PostMessageW(h, WM_DATA, 0, 0); }};
    Data m_data;  // Last, so that its threads stop before the rest goes.
};

LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) {
        auto* host = (const FexHost*)((CREATESTRUCTW*)l)->lpCreateParams;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR) new View(h, *host));
    }
    auto* v = (View*)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (m == WM_NCDESTROY) {
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        delete v;
        v = nullptr;
    }
    // Nothing thrown here may reach Explorer.
    try {
        return v ? v->handle(m, w, l) : DefWindowProcW(h, m, w, l);
    } catch (...) {
        return DefWindowProcW(h, m, w, l);
    }
}

View* of(HWND h) { return IsWindow(h) ? (View*)GetWindowLongPtrW(h, GWLP_USERDATA) : nullptr; }

}  // namespace
}  // namespace view

FEX_API HWND FexCreate(HWND parent, const FexHost* host) {
    HINSTANCE self;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&view::proc, &self);
    WNDCLASSW c{};
    c.lpfnWndProc = view::proc;
    c.hInstance = self;
    c.style = CS_DBLCLKS;
    c.lpszClassName = view::kClass;
    RegisterClassW(&c);
    RECT r;
    GetClientRect(parent, &r);
    return CreateWindowExW(0, view::kClass, L"Filet-Explorer", WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0, r.right, r.bottom, parent, nullptr, self, (void*)host);
}
FEX_API void FexSetQuery(HWND h, const wchar_t* query, const wchar_t* folder) {
    if (auto* v = view::of(h)) v->query(query, folder);
}
FEX_API BOOL FexKey(HWND h, UINT key) {
    auto* v = view::of(h);
    return v && v->key(key);
}
FEX_API void FexSay(HWND h, const wchar_t* text) {
    if (auto* v = view::of(h)) v->say(text);
}
FEX_API void FexOpenPage(HWND h, const wchar_t* query) {
    if (auto* v = view::of(h)) v->open(query);
}
FEX_API void FexSetDrivesOnly(HWND h, BOOL only) {
    if (auto* v = view::of(h)) v->drivesOnly(only);
}
FEX_API void FexSetPicker(HWND h, const wchar_t* only, BOOL dark) {
    if (auto* v = view::of(h)) v->picker(only, dark);
}
FEX_API BOOL FexGetState(HWND h, wchar_t* query, int size, wchar_t* name, int nameSize, BOOL* own) {
    auto* v = view::of(h);
    return v && v->state(query, size, name, nameSize, own);
}
FEX_API void FexSetHost(HWND h, const FexHost* host) {
    if (auto* v = view::of(h)) v->host(host);
}
FEX_API void FexGone(HWND h, const wchar_t* paths) {
    if (auto* v = view::of(h)) v->gone(paths);
}
FEX_API void FexShowBin(HWND h, const wchar_t* text) {
    if (auto* v = view::of(h)) v->showBin(text);
}
FEX_API void FexQuickLook(HWND h) {
    if (auto* v = view::of(h)) v->quickLook();
}
FEX_API void FexStartRename(HWND h) {
    if (auto* v = view::of(h)) v->rename();
}
FEX_API void FexRefresh(HWND h) {
    if (auto* v = view::of(h)) v->refresh();
}
