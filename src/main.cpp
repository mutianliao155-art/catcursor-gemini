#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif

#include <windows.h>
#include <shellapi.h>
#include <psapi.h>

#include "canvas2d.h"
#include "cat_pose.h"
#include "cat_clips.h"
#include "cat_rig.h"
#include "cat_controller.h"
#include "yarn.h"
#include "laser.h"
#include "sprite_skin.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace {

constexpr UINT IDI_APPICON = 101;
constexpr UINT WM_APP_TRAY  = WM_APP + 1;
constexpr UINT WM_APP_MOUSE = WM_APP + 2;
constexpr UINT WM_APP_GUARD_DEAD = WM_APP + 3;
constexpr UINT WM_APP_WAKE  = WM_APP + 4;

constexpr UINT IDM_COAT_BLACK  = 1001;
constexpr UINT IDM_COAT_ORANGE = 1002;
constexpr UINT IDM_COAT_CALICO = 1003;
constexpr UINT IDM_COAT_JIANZHOU = 1004;
constexpr UINT IDM_COAT_GEMINI = 1005;
constexpr UINT IDM_SIZE_SMALL  = 1010;
constexpr UINT IDM_SIZE_MEDIUM = 1011;
constexpr UINT IDM_SIZE_LARGE  = 1012;
constexpr UINT IDM_FPS_AUTO    = 1015;
constexpr UINT IDM_FPS_60      = 1016;
constexpr UINT IDM_FPS_30      = 1017;
constexpr UINT IDM_CUR_CATNIP        = 1030;
constexpr UINT IDM_CUR_NATIVE        = 1031;
constexpr UINT IDM_CUR_CATNIP_STATIC = 1032;
constexpr UINT IDM_CUR_LASER_DOT     = 1033;
constexpr UINT IDM_AUTO_FS           = 1035;
constexpr UINT IDM_AUTOSTART         = 1036;
constexpr UINT IDM_HIDE_CAPTURE      = 1037;
constexpr UINT IDM_YARN_ALWAYS       = 1040;
constexpr UINT IDM_YARN_HIDE_FILE    = 1041;
constexpr UINT IDM_YARN_OFF          = 1042;
constexpr UINT IDM_TOGGLE            = 1020;
constexpr UINT IDM_EXIT              = 1021;

// Win10 2004+ / Win11 display affinity flag: completely invisible to screenshots & screen capture (no black box)
constexpr DWORD kWdaNone               = 0x00000000u;
constexpr DWORD kWdaExcludeFromCapture = 0x00000011u;
constexpr wchar_t kPrefsRegKey[]       = L"Software\\CatCursor";

enum class YarnMode : int {
    Always         = 0, // 始终显示毛线球
    HideOnFileDrag = 1, // 拖动文件时自动隐藏毛线球（保持光标可见）
    Disabled       = 2  // 全部关闭毛线球
};

constexpr UINT_PTR IDT_FULLSCREEN_CHECK = 1;

struct SpriteBox {
    double dipSize;
    double anchorX;
    double anchorY;
    double yarnDip;
};

SpriteBox spriteBoxForSize(int sizeVal) {
    if (sizeVal <= 55) return {200.0, 100.0, 127.0, 180.0};
    if (sizeVal <= 78) return {240.0, 120.0, 152.0, 220.0};
    return {300.0, 150.0, 190.0, 300.0};
}

// High-resolution monotonic clock in milliseconds
double nowMs() {
    static LARGE_INTEGER freq = []() {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER cnt;
    QueryPerformanceCounter(&cnt);
    return static_cast<double>(cnt.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
}

std::wstring getExePath() {
    wchar_t buf[MAX_PATH * 4]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return std::wstring(buf, n);
}

std::wstring getExeDir() {
    std::wstring p = getExePath();
    size_t pos = p.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : p.substr(0, pos);
}

// ---- Auto-start (per-user HKCU Run key; registry value only, no files written) ----
constexpr wchar_t kRunKey[]   = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"CatCursor";

std::wstring autoStartCommand() { return L"\"" + getExePath() + L"\""; }

// Enabled only if the Run entry exists AND points at this exe (handles moved folders).
bool isAutoStartEnabled() {
    wchar_t buf[MAX_PATH * 4]{};
    DWORD cb = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, &type, buf, &cb) != ERROR_SUCCESS)
        return false;
    return _wcsicmp(buf, autoStartCommand().c_str()) == 0;
}

bool setAutoStart(bool enable) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    LSTATUS st;
    if (enable) {
        std::wstring cmd = autoStartCommand();
        st = RegSetValueExW(key, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        st = RegDeleteValueW(key, kRunValue);
        if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return st == ERROR_SUCCESS;
}

std::wstring activeEventName(DWORD pid) {
    return L"Local\\CatCursor.Active." + std::to_wstring(pid);
}

// Dynamic Per-Monitor DPI lookup without linking shcore.lib statically
double getMonitorDpiScale(HMONITOR hmon) {
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static GetDpiForMonitorFn fn = []() -> GetDpiForMonitorFn {
        HMODULE h = LoadLibraryW(L"shcore.dll");
        if (!h) return nullptr;
        return reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(h, "GetDpiForMonitor"));
    }();
    if (fn && hmon) {
        UINT dx = 96, dy = 96;
        if (SUCCEEDED(fn(hmon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0) {
            return static_cast<double>(dx) / 96.0;
        }
    }
    HDC hdc = GetDC(nullptr);
    int dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(nullptr, hdc);
    return std::max(1.0, static_cast<double>(dpi) / 96.0);
}

int getMonitorRefreshHz(HMONITOR hmon) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (hmon && GetMonitorInfoW(hmon, &mi)) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 30) {
            return static_cast<int>(dm.dmDisplayFrequency);
        }
    }
    return 60;
}

// Minimal zero-dependency uncompressed PNG writer (for --render-samples visual verification)
bool savePremulBgraAsPng(const std::wstring& path, const uint32_t* bgra, int w, int h, bool checkerboardBg) {
    auto writeBE32 = [](std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(v & 0xFF));
    };
    static uint32_t crcTbl[256];
    static bool crcInit = false;
    if (!crcInit) {
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            crcTbl[n] = c;
        }
        crcInit = true;
    }
    auto crc32 = [&](const uint8_t* data, size_t len) {
        uint32_t c = 0xFFFFFFFFu;
        for (size_t i = 0; i < len; ++i) c = crcTbl[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
        return c ^ 0xFFFFFFFFu;
    };
    auto pushChunk = [&](std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& payload) {
        writeBE32(out, static_cast<uint32_t>(payload.size()));
        size_t typePos = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), payload.begin(), payload.end());
        uint32_t c = crc32(out.data() + typePos, 4 + payload.size());
        writeBE32(out, c);
    };

    // Build raw filtered scanlines (filter=0, RGBA)
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(h) * (1 + static_cast<size_t>(w) * 4));
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        for (int x = 0; x < w; ++x) {
            uint32_t p = bgra[static_cast<size_t>(y) * w + x];
            uint32_t pb = p & 0xFFu;
            uint32_t pg = (p >> 8) & 0xFFu;
            uint32_t pr = (p >> 16) & 0xFFu;
            uint32_t pa = (p >> 24) & 0xFFu;
            if (checkerboardBg) {
                uint32_t bg = (((x >> 4) ^ (y >> 4)) & 1) ? 210u : 235u;
                uint32_t inv = 255u - pa;
                uint32_t r = std::min(255u, pr + (bg * inv + 127u) / 255u);
                uint32_t g = std::min(255u, pg + (bg * inv + 127u) / 255u);
                uint32_t b = std::min(255u, pb + (bg * inv + 127u) / 255u);
                raw.push_back(static_cast<uint8_t>(r));
                raw.push_back(static_cast<uint8_t>(g));
                raw.push_back(static_cast<uint8_t>(b));
                raw.push_back(255);
            } else {
                uint32_t r = (pa > 0) ? std::min(255u, (pr * 255u + pa / 2) / pa) : 0u;
                uint32_t g = (pa > 0) ? std::min(255u, (pg * 255u + pa / 2) / pa) : 0u;
                uint32_t b = (pa > 0) ? std::min(255u, (pb * 255u + pa / 2) / pa) : 0u;
                raw.push_back(static_cast<uint8_t>(r));
                raw.push_back(static_cast<uint8_t>(g));
                raw.push_back(static_cast<uint8_t>(b));
                raw.push_back(static_cast<uint8_t>(pa));
            }
        }
    }

    // Wrap raw in zlib stored blocks (no compression, 100% valid PNG)
    std::vector<uint8_t> zdata;
    zdata.push_back(0x78);
    zdata.push_back(0x01);
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t blk = std::min<size_t>(65535, raw.size() - pos);
        bool finalBlk = (pos + blk == raw.size());
        zdata.push_back(finalBlk ? 0x01 : 0x00);
        uint16_t len = static_cast<uint16_t>(blk);
        uint16_t nlen = static_cast<uint16_t>(~len);
        zdata.push_back(static_cast<uint8_t>(len & 0xFF));
        zdata.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        zdata.push_back(static_cast<uint8_t>(nlen & 0xFF));
        zdata.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFF));
        zdata.insert(zdata.end(), raw.begin() + pos, raw.begin() + pos + blk);
        pos += blk;
    }
    // Adler32
    uint32_t s1 = 1, s2 = 0;
    for (uint8_t v : raw) {
        s1 = (s1 + v) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    writeBE32(zdata, (s2 << 16) | s1);

    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> ihdr;
    writeBE32(ihdr, static_cast<uint32_t>(w));
    writeBE32(ihdr, static_cast<uint32_t>(h));
    ihdr.push_back(8); ihdr.push_back(6); ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
    pushChunk(png, "IHDR", ihdr);
    pushChunk(png, "IDAT", zdata);
    pushChunk(png, "IEND", {});

    FILE* fp = nullptr;
    if (_wfopen_s(&fp, path.c_str(), L"wb") != 0 || !fp) return false;
    bool ok = (std::fwrite(png.data(), 1, png.size(), fp) == png.size());
    std::fclose(fp);
    return ok;
}

// Tiny moving click-through layered sprite window (pure CPU DIB + UpdateLayeredWindow, 0 VRAM).
class LayeredSprite {
public:
    ~LayeredSprite() { destroy(); }

    bool create(HINSTANCE hInst, const wchar_t* className) {
        DWORD ex = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
        hwnd_ = CreateWindowExW(ex, className, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, hInst, nullptr);
        return hwnd_ != nullptr;
    }

    void ensureSize(int w, int h) {
        if (w == w_ && h == h_ && bits_ != nullptr) return;
        releaseSurface();
        w_ = w;
        h_ = h;
        HDC scr = GetDC(nullptr);
        memDC_ = CreateCompatibleDC(scr);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h; // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* ptr = nullptr;
        dib_ = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &ptr, nullptr, 0);
        ReleaseDC(nullptr, scr);
        if (memDC_ && dib_ && ptr) {
            oldBmp_ = SelectObject(memDC_, dib_);
            bits_ = static_cast<uint32_t*>(ptr);
            canvas_.resize(w, h, bits_);
        }
    }

    void releaseSurface() {
        if (memDC_ && oldBmp_) {
            SelectObject(memDC_, oldBmp_);
            oldBmp_ = nullptr;
        }
        if (dib_) { DeleteObject(dib_); dib_ = nullptr; }
        if (memDC_) { DeleteDC(memDC_); memDC_ = nullptr; }
        bits_ = nullptr;
        w_ = h_ = 0;
        canvas_.resize(0, 0, nullptr);
    }

    void destroy() {
        releaseSurface();
        if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
    }

    void show() {
        if (hwnd_ && !visible_) {
            ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            visible_ = true;
        }
    }

    void hide(bool freeBuffers = false) {
        if (hwnd_ && visible_) {
            ShowWindow(hwnd_, SW_HIDE);
            visible_ = false;
        }
        if (freeBuffers) releaseSurface();
    }

    bool setExcludeFromCapture(bool exclude) {
        if (!hwnd_) return false;
        DWORD target = exclude ? kWdaExcludeFromCapture : kWdaNone;
        return SetWindowDisplayAffinity(hwnd_, target) != FALSE;
    }

    bool isCoveredByOtherTopmost(HWND ignoreSibling = nullptr) const {
        if (!hwnd_ || !visible_) return false;
        for (HWND prev = GetWindow(hwnd_, GW_HWNDPREV); prev; prev = GetWindow(prev, GW_HWNDPREV)) {
            if (prev == ignoreSibling || !IsWindowVisible(prev)) continue;
            if (GetWindowLongPtrW(prev, GWL_EXSTYLE) & WS_EX_TOPMOST) {
                return true;
            }
        }
        return false;
    }

    void ensureTopmost(HWND ignoreSibling = nullptr) {
        if (isCoveredByOtherTopmost(ignoreSibling)) {
            SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    }

    void placeBehind(HWND frontHwnd) {
        if (hwnd_ && frontHwnd && visible_) {
            SetWindowPos(hwnd_, frontHwnd, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    }

    bool present(int screenX, int screenY, uint8_t alpha = 255) {
        if (!hwnd_ || !memDC_ || !bits_) return false;
        show();
        POINT ptDst{screenX, screenY};
        POINT ptSrc{0, 0};
        SIZE sz{w_, h_};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = alpha;
        bf.AlphaFormat = AC_SRC_ALPHA;
        return UpdateLayeredWindow(hwnd_, nullptr, &ptDst, &sz, memDC_, &ptSrc, 0, &bf, ULW_ALPHA) != FALSE;
    }

    HWND hwnd() const { return hwnd_; }
    int width() const { return w_; }
    int height() const { return h_; }
    uint32_t* bits() const { return bits_; }
    cat::Canvas2D& canvas() { return canvas_; }
    bool visible() const { return visible_; }

private:
    HWND hwnd_ = nullptr;
    HDC memDC_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ oldBmp_ = nullptr;
    uint32_t* bits_ = nullptr;
    int w_ = 0, h_ = 0;
    bool visible_ = false;
    cat::Canvas2D canvas_;
};

// Lock-free SPSC ring for WH_MOUSE_LL events so the mouse hook never allocates or blocks
struct MouseEventItem {
    UINT msg;
    POINT pt;
    int delta;
};

struct MouseRing {
    static constexpr size_t CAP = 64;
    MouseEventItem items[CAP]{};
    std::atomic<size_t> head{0};
    std::atomic<size_t> tail{0};

    bool push(const MouseEventItem& it) {
        size_t h = head.load(std::memory_order_relaxed);
        size_t next = (h + 1) % CAP;
        if (next == tail.load(std::memory_order_acquire)) return false;
        items[h] = it;
        head.store(next, std::memory_order_release);
        return true;
    }

    bool pop(MouseEventItem& out) {
        size_t t = tail.load(std::memory_order_relaxed);
        if (t == head.load(std::memory_order_acquire)) return false;
        out = items[t];
        tail.store((t + 1) % CAP, std::memory_order_release);
        return true;
    }
};

// Detects whether a window is a true fullscreen / borderless-fullscreen app (not desktop/taskbar/normal maximized window).
bool isWindowFullscreen(HWND fg) {
    if (!fg || !IsWindowVisible(fg) || IsIconic(fg)) return false;

    wchar_t cls[128]{};
    int cn = GetClassNameW(fg, cls, static_cast<int>(std::size(cls)));
    if (cn > 0) {
        if (wcscmp(cls, L"Progman") == 0 ||
            wcscmp(cls, L"WorkerW") == 0 ||
            wcscmp(cls, L"Shell_TrayWnd") == 0 ||
            wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
            wcscmp(cls, L"NotifyIconOverflowWindow") == 0 ||
            wcscmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0 ||
            wcscmp(cls, L"CatCursorMsgWnd") == 0 ||
            wcscmp(cls, L"CatCursorSpriteWnd") == 0) {
            return false;
        }
    }

    HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) return false;

    RECT wr{};
    if (!GetWindowRect(fg, &wr)) return false;

    const RECT& m = mi.rcMonitor;
    const RECT& w = mi.rcWork;
    bool coversMonitor = (wr.left <= m.left + 2 && wr.top <= m.top + 2 &&
                          wr.right >= m.right - 2 && wr.bottom >= m.bottom - 2);
    if (!coversMonitor) return false;

    // If taskbar is auto-hidden (rcWork == rcMonitor), exclude regular captioned maximized windows
    bool workEqualsMon = (w.left == m.left && w.top == m.top && w.right == m.right && w.bottom == m.bottom);
    if (workEqualsMon) {
        LONG style = GetWindowLongW(fg, GWL_STYLE);
        if ((style & WS_CAPTION) == WS_CAPTION) return false;
    }
    return true;
}

bool isFullscreenOrGameActive() {
    QUERY_USER_NOTIFICATION_STATE quns = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&quns))) {
        if (quns == QUNS_RUNNING_D3D_FULL_SCREEN || quns == QUNS_NOT_PRESENT) {
            return true;
        }
    }
    return isWindowFullscreen(GetForegroundWindow());
}

// True when Windows is inside a modal window resize/move loop (zero cross-process messages!)
bool isWindowMoveSizeActive() {
    GUITHREADINFO gti{};
    gti.cbSize = sizeof(gti);
    return GetGUIThreadInfo(0, &gti) && ((gti.flags & GUI_INMOVESIZE) != 0);
}

// Fast 12ms-timeout hit-test to recognize grabbing a window resize border right at WM_LBUTTONDOWN
bool isWindowResizeBorderOrigin(POINT pt) {
    HWND hit = WindowFromPoint(pt);
    if (!hit) return false;
    HWND root = GetAncestor(hit, GA_ROOT);
    if (!root) root = hit;
    DWORD_PTR res = 0;
    if (SendMessageTimeoutW(root, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y),
                            SMTO_ABORTIFHUNG | SMTO_BLOCK, 12, &res) != 0) {
        if (res >= HTLEFT && res <= HTBOTTOMRIGHT) return true;
    }
    return false;
}

// True ONLY when Windows is actively performing a real OLE/Shell drag (never triggers on blank-area marquee selection).
bool isActiveFileDrag() {
    HWND h = FindWindowW(L"SysDragImage", nullptr);
    if (h != nullptr && IsWindowVisible(h)) return true;

    GUITHREADINFO gti{};
    gti.cbSize = sizeof(gti);
    if (GetGUIThreadInfo(0, &gti) && gti.hwndCapture) {
        wchar_t cls[128]{};
        if (GetClassNameW(gti.hwndCapture, cls, static_cast<int>(std::size(cls))) > 0) {
            if (wcscmp(cls, L"CLIPBRDWNDCLASS") == 0 ||
                wcscmp(cls, L"OleMainThreadWndClass") == 0) {
                return true;
            }
        }
    }
    return false;
}

// Detects whether a drag started inside Desktop / Explorer / file dialog / common file manager list areas
bool isTextCursorActive() {
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !ci.hCursor) return false;
    HCURSOR ibeam = LoadCursorW(nullptr, IDC_IBEAM);
    return ibeam && ci.hCursor == ibeam;
}

bool isFileDragOrigin(POINT pt) {
    HWND hit = WindowFromPoint(pt);
    if (!hit) return false;
    HWND root = GetAncestor(hit, GA_ROOT);
    wchar_t clsHit[128]{};
    wchar_t clsRoot[128]{};
    GetClassNameW(hit, clsHit, static_cast<int>(std::size(clsHit)));
    if (root) GetClassNameW(root, clsRoot, static_cast<int>(std::size(clsRoot)));

    // Desktop icon surface
    if (wcscmp(clsRoot, L"Progman") == 0 || wcscmp(clsRoot, L"WorkerW") == 0) {
        return true;
    }
    // Windows Explorer (Win10 + Win11 XAML tabs) & standard file open/save dialog file views
    bool explorerRoot = (wcscmp(clsRoot, L"CabinetWClass") == 0 ||
                         wcscmp(clsRoot, L"ExploreWClass") == 0 ||
                         wcscmp(clsRoot, L"#32770") == 0);
    if (explorerRoot) {
        if (wcscmp(clsHit, L"DirectUIHWND") == 0 ||
            wcscmp(clsHit, L"SysListView32") == 0 ||
            wcscmp(clsHit, L"SysTreeView32") == 0 ||
            wcscmp(clsHit, L"UIItemsView") == 0) {
            return true;
        }
        // Win11 Explorer XAML content host (exclude top title/tab bar so window dragging still feels normal)
        if (root && (wcscmp(clsHit, L"Microsoft.UI.Content.DesktopChildSiteBridge") == 0 ||
                     wcscmp(clsHit, L"Windows.UI.Input.InputSite.WindowClass") == 0)) {
            RECT rr{};
            if (GetWindowRect(root, &rr) && pt.y >= rr.top + 60) {
                return true;
            }
        }
    }
    // Popular third-party file managers
    if (wcscmp(clsRoot, L"TTOTAL_CMD") == 0 ||
        wcscmp(clsRoot, L"dopus.lister") == 0 ||
        wcscmp(clsRoot, L"EVERYTHING") == 0) {
        return true;
    }
    return false;
}

struct App* g_app = nullptr;

struct App {
    HINSTANCE hInst = nullptr;
    HWND msgHwnd = nullptr;
    HANDLE hookThread = nullptr;
    DWORD hookThreadId = 0;
    std::atomic<bool> hookActive{false};
    std::atomic<bool> inLowPowerTier{false};
    std::atomic<bool> wakeSignaled{false};
    HANDLE activeEvent = nullptr;
    HANDLE guardProc = nullptr;
    HANDLE guardWaitThread = nullptr;
    HANDLE waitTimer = nullptr;
    UINT taskbarCreatedMsg = 0;

    cat::RasterScratch sharedScratch;
    LayeredSprite catWin;
    LayeredSprite yarnWin;
    cat::CatRig rig;
    cat::SpriteSkin spriteSkin;
    std::unique_ptr<cat::CatController> ctrl;
    cat::YarnBall yarn;

    MouseRing mouseRing;

    // Settings
    cat::CatCoat coat = cat::CatCoat::Gemini;
    int sizeVal = 78; // 55, 78, 116
    int fpsCap = 0;   // 0 = auto (up to monitor Hz, adaptive 30Hz calm), 60, 30
    cat::CursorStyle cursorStyle = cat::CursorStyle::CatnipWand;
    YarnMode yarnMode = YarnMode::HideOnFileDrag;
    bool autoPauseFullscreen = true;
    bool hideFromCapture = false;
    bool userPaused = false;
    bool autoPaused = false;
    bool suspended = false;
    bool closing = false;
    bool drawn = false;
    bool selfTest = false;

    // Monitor state
    HMONITOR curMon = nullptr;
    RECT monRect{};
    double dpiScale = 1.0;
    double viewW = 1920.0, viewH = 1080.0;
    int monHz = 60;

    // Pointer / drag state
    bool hasOrigin = false;
    POINT dragOrigin{};
    double dragDownMs = 0.0;
    bool dragOriginIsFileArea = false;
    bool dragOriginIsResizeBorder = false;
    bool suppressYarnThisDrag = false;
    bool hasPrevPt = false;
    POINT prevPt{};
    bool dragging = false;
    bool fileDragging = false;
    bool filePushGrabbed = false;
    bool resizeDragging = false;
    bool resizeTugGrabbed = false;
    bool textSelecting = false;
    bool dragOriginIsText = false;
    double catOpacity = 1.0;
    bool yarnActive = false;
    bool yarnHeld = false;
    bool yarnGrabbed = false;
    int yarnZState = 0; // 0=unsynced, 1=yarn behind cat, 2=yarn in front of cat
    double yarnReleasedMs = 0.0;
    double yarnGripTime = 0.0;

    // 2D elastic wand bend spring state (sways smoothly with cursor movement!)
    bool wandInited = false;
    double wandLastDipX = 0.0, wandLastDipY = 0.0;
    double wandSmVx = 0.0, wandSmVy = 0.0;
    double wandBx = 0.0, wandBy = 0.0;
    double wandBvx = 0.0, wandBvy = 0.0;
    int wandQx = 0, wandQy = 0;
    double wandLastSwapMs = 0.0;

    // Timing & FPS stats
    double lastTickMs = 0.0;
    double lastMoveMs = 0.0;
    double fpsStartMs = 0.0;
    int fpsFrames = 0;
    double fpsWorstMs = 0.0;
    double avgRenderMs = 2.0;
    double lastTopmostMs = 0.0;
    int lastTargetHz_ = 60;

    // Tray
    NOTIFYICONDATAW nid{};
    bool trayAdded = false;

    std::wstring prefsPath() const { return getExeDir() + L"\\preferences.txt"; }

    static cat::CatCoat parseCoatName(const std::string& raw) {
        std::string c = raw;
        // Strip UTF-8 BOM and surrounding whitespace/CR
        if (c.size() >= 3 && static_cast<unsigned char>(c[0]) == 0xEF &&
            static_cast<unsigned char>(c[1]) == 0xBB && static_cast<unsigned char>(c[2]) == 0xBF) {
            c.erase(0, 3);
        }
        while (!c.empty() && (c.back() == '\r' || c.back() == ' ' || c.back() == '\t')) c.pop_back();
        while (!c.empty() && (c.front() == ' ' || c.front() == '\t')) c.erase(c.begin());
        if (c == "gemini")   return cat::CatCoat::Gemini;
        if (c == "orange")   return cat::CatCoat::Orange;
        if (c == "black")    return cat::CatCoat::Black;
        if (c == "jianzhou") return cat::CatCoat::Jianzhou;
        return cat::CatCoat::Calico;
    }

    const char* coatNameStr() const {
        return (coat == cat::CatCoat::Gemini)   ? "gemini"
             : (coat == cat::CatCoat::Orange)   ? "orange"
             : (coat == cat::CatCoat::Black)    ? "black"
             : (coat == cat::CatCoat::Jianzhou) ? "jianzhou"
                                                : "calico";
    }

    bool loadPrefsFromFile(const std::wstring& path) {
        std::ifstream f(path);
        if (!f) return false;
        std::string c;
        int s = 0;
        if (!std::getline(f, c) || !(f >> s)) return false;
        if (s == 55 || s == 78 || s == 116) {
            coat = parseCoatName(c);
            sizeVal = s;
        }
        int fc = 0;
        if (f >> fc && (fc == 0 || fc == 30 || fc == 60)) {
            fpsCap = fc;
        }
        int cs = 0;
        if (f >> cs && (cs >= 0 && cs <= 3)) {
            cursorStyle = static_cast<cat::CursorStyle>(cs);
        }
        int af = 1;
        if (f >> af && (af == 0 || af == 1)) {
            autoPauseFullscreen = (af != 0);
        }
        int ym = 0;
        if (f >> ym && (ym >= 0 && ym <= 2)) {
            yarnMode = static_cast<YarnMode>(ym);
        }
        int hc = 0;
        if (f >> hc && (hc == 0 || hc == 1)) {
            hideFromCapture = (hc != 0);
        }
        return true;
    }

    bool savePrefsToFile(const std::wstring& path) const {
        std::ofstream f(path, std::ios::trunc);
        if (!f) return false;
        f << coatNameStr() << "\n"
          << sizeVal << "\n" << fpsCap << "\n" << static_cast<int>(cursorStyle) << "\n"
          << (autoPauseFullscreen ? 1 : 0) << "\n"
          << static_cast<int>(yarnMode) << "\n"
          << (hideFromCapture ? 1 : 0) << "\n";
        f.flush();
        return f.good();
    }

    bool loadPrefsFromRegistry(const wchar_t* regKey = kPrefsRegKey, HKEY root = HKEY_CURRENT_USER) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(root, regKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
            return false;
        }
        bool anyLoaded = false;
        wchar_t coatBuf[64]{};
        DWORD cb = sizeof(coatBuf) - sizeof(wchar_t);
        DWORD type = 0;
        if (RegQueryValueExW(key, L"Coat", nullptr, &type, reinterpret_cast<BYTE*>(coatBuf), &cb) == ERROR_SUCCESS && type == REG_SZ) {
            std::string narrow;
            for (wchar_t ch : coatBuf) {
                if (ch == L'\0') break;
                if (ch < 128) narrow.push_back(static_cast<char>(ch));
            }
            coat = parseCoatName(narrow);
            anyLoaded = true;
        }
        auto readDword = [&](const wchar_t* name, DWORD& out) {
            DWORD sz = sizeof(DWORD), tp = 0;
            return RegQueryValueExW(key, name, nullptr, &tp, reinterpret_cast<BYTE*>(&out), &sz) == ERROR_SUCCESS && tp == REG_DWORD;
        };
        DWORD v = 0;
        if (readDword(L"Size", v) && (v == 55 || v == 78 || v == 116)) { sizeVal = static_cast<int>(v); anyLoaded = true; }
        if (readDword(L"FpsCap", v) && (v == 0 || v == 30 || v == 60)) { fpsCap = static_cast<int>(v); anyLoaded = true; }
        if (readDword(L"CursorStyle", v) && v <= 3) { cursorStyle = static_cast<cat::CursorStyle>(v); anyLoaded = true; }
        if (readDword(L"AutoPauseFullscreen", v) && v <= 1) { autoPauseFullscreen = (v != 0); anyLoaded = true; }
        if (readDword(L"YarnMode", v) && v <= 2) { yarnMode = static_cast<YarnMode>(v); anyLoaded = true; }
        if (readDword(L"HideFromCapture", v) && v <= 1) { hideFromCapture = (v != 0); anyLoaded = true; }
        RegCloseKey(key);
        return anyLoaded;
    }

    bool savePrefsToRegistry(const wchar_t* regKey = kPrefsRegKey, HKEY root = HKEY_CURRENT_USER) const {
        HKEY key = nullptr;
        if (RegCreateKeyExW(root, regKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
            return false;
        }
        const wchar_t* wCoat = (coat == cat::CatCoat::Gemini)   ? L"gemini"
                             : (coat == cat::CatCoat::Orange)   ? L"orange"
                             : (coat == cat::CatCoat::Black)    ? L"black"
                             : (coat == cat::CatCoat::Jianzhou) ? L"jianzhou"
                                                                : L"calico";
        bool ok = (RegSetValueExW(key, L"Coat", 0, REG_SZ, reinterpret_cast<const BYTE*>(wCoat),
                                  static_cast<DWORD>((wcslen(wCoat) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS);
        auto writeDword = [&](const wchar_t* name, DWORD val) {
            if (RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(DWORD)) != ERROR_SUCCESS) {
                ok = false;
            }
        };
        writeDword(L"Size", static_cast<DWORD>(sizeVal));
        writeDword(L"FpsCap", static_cast<DWORD>(fpsCap));
        writeDword(L"CursorStyle", static_cast<DWORD>(cursorStyle));
        writeDword(L"AutoPauseFullscreen", autoPauseFullscreen ? 1u : 0u);
        writeDword(L"YarnMode", static_cast<DWORD>(yarnMode));
        writeDword(L"HideFromCapture", hideFromCapture ? 1u : 0u);
        writeDword(L"SkinVersion", 2u);
        RegCloseKey(key);
        return ok;
    }

    // Portable preferences.txt beside the exe always wins; HKCU\Software\CatCursor acts as a zero-file
    // backup so read-only folders, Defender Controlled Folder Access, or running from a zip never loses settings.
    void loadPrefs() {
        if (!loadPrefsFromFile(prefsPath())) {
            bool regLoaded = loadPrefsFromRegistry();
            if (regLoaded) {
                // One-time migration: legacy v1 registry had no Gemini skin; switch default once to Gemini.
                HKEY key = nullptr;
                DWORD skinVer = 0, sz = sizeof(DWORD), tp = 0;
                bool hasV2 = false;
                if (RegOpenKeyExW(HKEY_CURRENT_USER, kPrefsRegKey, 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
                    if (RegQueryValueExW(key, L"SkinVersion", nullptr, &tp, reinterpret_cast<BYTE*>(&skinVer), &sz) == ERROR_SUCCESS &&
                        tp == REG_DWORD && skinVer >= 2) {
                        hasV2 = true;
                    }
                    RegCloseKey(key);
                }
                if (!hasV2 && spriteSkin.ready()) {
                    coat = cat::CatCoat::Gemini;
                    savePrefsToRegistry();
                }
            }
        }
    }

    void savePrefs() const {
        if (selfTest) return;
        savePrefsToFile(prefsPath());
        savePrefsToRegistry();
    }

    void applyCaptureVisibility() {
        catWin.setExcludeFromCapture(hideFromCapture);
        yarnWin.setExcludeFromCapture(hideFromCapture);
    }

    void syncYarnZOrder(bool wantYarnInFront, bool force = false) {
        if (!yarnActive || !yarnWin.visible() || !catWin.visible()) return;
        int wantState = wantYarnInFront ? 2 : 1;
        if (!force && wantState == yarnZState) return;
        yarnZState = wantState;
        if (wantState == 1) {
            // Cat in front, yarn behind cat (keep both inside HWND_TOPMOST band)
            yarnWin.placeBehind(catWin.hwnd());
        } else {
            // Yarn in front, cat behind yarn
            catWin.placeBehind(yarnWin.hwnd());
        }
    }

    void restoreCursor() {
        if (activeEvent && WaitForSingleObject(activeEvent, 0) == WAIT_OBJECT_0) {
            if (cat::LaserCursor::restore()) {
                ResetEvent(activeEvent);
            }
        }
    }

    bool applyCursor(bool hidden, bool fullSync = true) {
        if (selfTest) return true;
        if (cursorStyle == cat::CursorStyle::SystemNative) {
            restoreCursor();
            return true;
        }
        if (!guardProc || WaitForSingleObject(guardProc, 0) == WAIT_OBJECT_0) return false;
        SetEvent(activeEvent);
        return cat::LaserCursor::apply(hidden, cursorStyle, wandQx, wandQy, fullSync);
    }

    bool isWandSettling() const {
        return cursorStyle == cat::CursorStyle::CatnipWand && !dragging &&
               (wandQx != 0 || wandQy != 0 ||
                std::fabs(wandBx) > 0.03 || std::fabs(wandBy) > 0.03 ||
                std::fabs(wandBvx) > 0.08 || std::fabs(wandBvy) > 0.08);
    }

    void updateWandBend(double dipX, double dipY, double dt, double now) {
        if (selfTest || suspended || dragging || cursorStyle != cat::CursorStyle::CatnipWand) {
            wandInited = false;
            return;
        }
        if (!wandInited) {
            wandInited = true;
            wandLastDipX = dipX;
            wandLastDipY = dipY;
            wandSmVx = wandSmVy = 0.0;
            return;
        }
        double invDt = 1.0 / std::max(dt, 0.004);
        double rawVx = std::clamp((dipX - wandLastDipX) * invDt, -4000.0, 4000.0);
        double rawVy = std::clamp((dipY - wandLastDipY) * invDt, -4000.0, 4000.0);
        wandLastDipX = dipX;
        wandLastDipY = dipY;

        // Smooth velocity slightly to prevent micro-jitter while preserving snappy response
        double vf = 1.0 - std::exp(-dt / 0.035);
        wandSmVx += (rawVx - wandSmVx) * vf;
        wandSmVy += (rawVy - wandSmVy) * vf;

        double targetBx = std::tanh(wandSmVx / 620.0);
        double targetBy = std::tanh(wandSmVy / 620.0);
        // Tiny deadzone so steady precision clicking stays completely still
        if (std::fabs(wandSmVx) < 30.0) targetBx = 0.0;
        if (std::fabs(wandSmVy) < 30.0) targetBy = 0.0;

        // Underdamped spring-damper for realistic flexible steel-wire sway + gentle elastic rebound
        constexpr double omega = 24.0;
        constexpr double zeta  = 0.46;
        int sub = std::max(1, static_cast<int>(std::ceil(dt / 0.008)));
        double sdt = dt / sub;
        for (int s = 0; s < sub; ++s) {
            double ax = omega * omega * (targetBx - wandBx) - 2.0 * zeta * omega * wandBvx;
            double ay = omega * omega * (targetBy - wandBy) - 2.0 * zeta * omega * wandBvy;
            wandBvx += ax * sdt;
            wandBvy += ay * sdt;
            wandBx = std::clamp(wandBx + wandBvx * sdt, -1.0, 1.0);
            wandBy = std::clamp(wandBy + wandBvy * sdt, -1.0, 1.0);
        }

        // Snap tiny tail oscillation cleanly to rest so idle CPU & cursor swaps drop to 0
        if (targetBx == 0.0 && std::fabs(wandBx) < 0.025 && std::fabs(wandBvx) < 0.08) {
            wandBx = 0.0; wandBvx = 0.0;
        }
        if (targetBy == 0.0 && std::fabs(wandBy) < 0.025 && std::fabs(wandBvy) < 0.08) {
            wandBy = 0.0; wandBvy = 0.0;
        }

        int nqx = std::clamp(static_cast<int>(std::lround(wandBx * cat::LaserCursor::QX_HALF)),
                             -cat::LaserCursor::QX_HALF, cat::LaserCursor::QX_HALF);
        int nqy = std::clamp(static_cast<int>(std::lround(wandBy * cat::LaserCursor::QY_HALF)),
                             -cat::LaserCursor::QY_HALF, cat::LaserCursor::QY_HALF);
        bool returningToRest = (nqx == 0 && nqy == 0 && (wandQx != 0 || wandQy != 0));
        if ((nqx != wandQx || nqy != wandQy) && (returningToRest || (now - wandLastSwapMs >= 36.0))) {
            wandQx = nqx;
            wandQy = nqy;
            wandLastSwapMs = now;
            if (drawn) applyCursor(false, false);
        }
    }

    void updateTrayTip(const wchar_t* tip) {
        if (!trayAdded) return;
        wcsncpy_s(nid.szTip, tip, _TRUNCATE);
        nid.uFlags = NIF_TIP;
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    void addTrayIcon() {
        nid = {};
        nid.cbSize = sizeof(nid);
        nid.hWnd = msgHwnd;
        nid.uID = 1;
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid.uCallbackMessage = WM_APP_TRAY;
        nid.hIcon = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                                  GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        if (!nid.hIcon) nid.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
        wcsncpy_s(nid.szTip, L"猫猫光标", _TRUNCATE);
        trayAdded = (Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
    }

    void removeTrayIcon() {
        if (trayAdded) {
            Shell_NotifyIconW(NIM_DELETE, &nid);
            trayAdded = false;
        }
        if (nid.hIcon) {
            DestroyIcon(nid.hIcon);
            nid.hIcon = nullptr;
        }
    }

    void showTrayMenu() {
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        auto addChoice = [&](UINT id, const wchar_t* label, bool checked) {
            AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : MF_UNCHECKED), id, label);
        };
        addChoice(IDM_COAT_GEMINI, L"Gemini 猫猫娘", coat == cat::CatCoat::Gemini);
        addChoice(IDM_COAT_BLACK,  L"黑猫", coat == cat::CatCoat::Black);
        addChoice(IDM_COAT_ORANGE, L"橘猫", coat == cat::CatCoat::Orange);
        addChoice(IDM_COAT_CALICO, L"三花猫", coat == cat::CatCoat::Calico);
        addChoice(IDM_COAT_JIANZHOU, L"简州猫", coat == cat::CatCoat::Jianzhou);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        addChoice(IDM_SIZE_SMALL,  L"小", sizeVal == 55);
        addChoice(IDM_SIZE_MEDIUM, L"中", sizeVal == 78);
        addChoice(IDM_SIZE_LARGE,  L"大", sizeVal == 116);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        HMENU curMenu = CreatePopupMenu();
        if (curMenu) {
            AppendMenuW(curMenu, MF_STRING | (cursorStyle == cat::CursorStyle::CatnipWand       ? MF_CHECKED : MF_UNCHECKED), IDM_CUR_CATNIP,        L"绿色逗猫棒 (弹性弯曲)");
            AppendMenuW(curMenu, MF_STRING | (cursorStyle == cat::CursorStyle::CatnipWandStatic ? MF_CHECKED : MF_UNCHECKED), IDM_CUR_CATNIP_STATIC, L"绿色逗猫棒 (静态省资源)");
            AppendMenuW(curMenu, MF_STRING | (cursorStyle == cat::CursorStyle::LaserDot         ? MF_CHECKED : MF_UNCHECKED), IDM_CUR_LASER_DOT,     L"小红点激光笔");
            AppendMenuW(curMenu, MF_STRING | (cursorStyle == cat::CursorStyle::SystemNative     ? MF_CHECKED : MF_UNCHECKED), IDM_CUR_NATIVE,        L"保留系统指针");
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(curMenu), L"指针样式");
        }
        HMENU yarnMenu = CreatePopupMenu();
        if (yarnMenu) {
            AppendMenuW(yarnMenu, MF_STRING | (yarnMode == YarnMode::HideOnFileDrag ? MF_CHECKED : MF_UNCHECKED), IDM_YARN_HIDE_FILE, L"拖动文件时隐藏 (推荐)");
            AppendMenuW(yarnMenu, MF_STRING | (yarnMode == YarnMode::Always         ? MF_CHECKED : MF_UNCHECKED), IDM_YARN_ALWAYS,    L"始终显示");
            AppendMenuW(yarnMenu, MF_STRING | (yarnMode == YarnMode::Disabled       ? MF_CHECKED : MF_UNCHECKED), IDM_YARN_OFF,       L"关闭毛线球 (仅伸爪推动)");
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(yarnMenu), L"拖动毛线球");
        }
        HMENU fpsMenu = CreatePopupMenu();
        if (fpsMenu) {
            AppendMenuW(fpsMenu, MF_STRING | (fpsCap == 0  ? MF_CHECKED : MF_UNCHECKED), IDM_FPS_AUTO, L"自动高刷 (推荐)");
            AppendMenuW(fpsMenu, MF_STRING | (fpsCap == 60 ? MF_CHECKED : MF_UNCHECKED), IDM_FPS_60,   L"60 FPS (低占用)");
            AppendMenuW(fpsMenu, MF_STRING | (fpsCap == 30 ? MF_CHECKED : MF_UNCHECKED), IDM_FPS_30,   L"30 FPS (极省电)");
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(fpsMenu), L"帧率上限");
        }
        AppendMenuW(menu, MF_STRING | (autoPauseFullscreen ? MF_CHECKED : MF_UNCHECKED), IDM_AUTO_FS, L"全屏/游戏自动静默");
        AppendMenuW(menu, MF_STRING | (hideFromCapture ? MF_CHECKED : MF_UNCHECKED), IDM_HIDE_CAPTURE, L"截图/录屏时隐藏");
        AppendMenuW(menu, MF_STRING | (isAutoStartEnabled() ? MF_CHECKED : MF_UNCHECKED), IDM_AUTOSTART, L"开机自启动");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_TOGGLE, userPaused ? L"恢复猫猫光标" : L"暂停并恢复系统指针");
        AppendMenuW(menu, MF_STRING, IDM_EXIT, L"退出");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(msgHwnd);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, msgHwnd, nullptr);
        PostMessageW(msgHwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);
    }

    void updateSpriteSizes() {
        SpriteBox box = spriteBoxForSize(sizeVal);
        int physCat = std::max(64, static_cast<int>(std::lround(box.dipSize * dpiScale)));
        catWin.canvas().setScratch(&sharedScratch);
        yarnWin.canvas().setScratch(&sharedScratch);
        catWin.ensureSize(physCat, physCat);
        if (yarnWin.visible()) {
            int physYarn = std::max(64, static_cast<int>(std::lround(box.yarnDip * dpiScale)));
            yarnWin.ensureSize(physYarn, physYarn);
        }
        sharedScratch.shrinkTo(physCat, physCat);
    }

    void updateMonitorFor(POINT pt) {
        HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        if (mon == curMon && curMon != nullptr) return;
        bool hadPrevMon = (curMon != nullptr);
        RECT oldRect = monRect;
        double oldDpi = dpiScale;

        curMon = mon;
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            monRect = mi.rcMonitor;
        } else {
            monRect = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        }
        dpiScale = getMonitorDpiScale(mon);
        monHz = getMonitorRefreshHz(mon);
        viewW = static_cast<double>(monRect.right - monRect.left) / dpiScale;
        viewH = static_cast<double>(monRect.bottom - monRect.top) / dpiScale;
        updateSpriteSizes();
        if (ctrl) {
            if (hadPrevMon) {
                ctrl->remapMonitor(static_cast<double>(oldRect.left), static_cast<double>(oldRect.top), oldDpi,
                                   static_cast<double>(monRect.left), static_cast<double>(monRect.top), dpiScale,
                                   viewW, viewH);
            } else {
                ctrl->setBounds(viewW, viewH);
            }
        }
        if (yarnActive) {
            if (hadPrevMon && oldDpi > 0.0 && dpiScale > 0.0) {
                double nyDipX = (yarn.x * oldDpi + static_cast<double>(oldRect.left - monRect.left)) / dpiScale;
                double nyDipY = (yarn.z * cat::YarnBall::SE * oldDpi + static_cast<double>(oldRect.top - monRect.top)) / dpiScale;
                yarn.x = nyDipX;
                yarn.z = nyDipY / cat::YarnBall::SE;
            }
            yarn.setBounds(0.0, viewW, 0.0, viewH, sizeVal / 100.0, false);
        }
        wandInited = false;
    }

    void ensureController(double dipX, double dipY, double now) {
        if (!ctrl) {
            ctrl = std::make_unique<cat::CatController>(dipX, dipY, sizeVal / 100.0, false);
            ctrl->setBounds(viewW, viewH);
            lastTickMs = now - 16.0;
        }
    }

    void beginYarn(double dipX, double dipY) {
        double scale = sizeVal / 100.0;
        yarn.beginAt(dipX, dipY, viewW, viewH, scale);
        yarnActive = true;
        yarnHeld = true;
        yarnZState = 0;
        yarnGripTime = 0.0;
        yarnGrabbed = ctrl ? ctrl->grab(yarn.r * 1.45 / scale, yarn.r * cat::YarnBall::CE) : false;
        SpriteBox box = spriteBoxForSize(sizeVal);
        int physYarn = std::max(64, static_cast<int>(std::lround(box.yarnDip * dpiScale)));
        yarnWin.canvas().setScratch(&sharedScratch);
        yarnWin.ensureSize(physYarn, physYarn);
    }

    void releaseYarn(double now) {
        if (!yarnHeld) return;
        if (ctrl) ctrl->drop();
        yarnHeld = false;
        yarnReleasedMs = now;
        yarn.releaseVelocity();
    }

    void beginFilePush() {
        fileDragging = true;
        filePushGrabbed = ctrl ? ctrl->grab(0.0, 0.0) : false;
    }

    void beginResizeTug() {
        resizeDragging = true;
        resizeTugGrabbed = ctrl ? ctrl->setResizeTug(true) : false;
    }

    // Smoothly hide yarn & restore cursor when an OS file drag image appears mid-drag,
    // while keeping the cat's cute front-paw push pose (matching the original web demo!).
    void switchYarnToFilePush() {
        if (dragging) {
            dragging = false;
            if (drawn) applyCursor(false, true);
        }
        yarnHeld = false;
        yarnActive = false;
        yarnGrabbed = false;
        yarnZState = 0;
        yarnWin.hide(true);
        beginFilePush();
    }

    // Smoothly switch from yarn to the playful window-resize helper animation (keeps resize arrow visible!)
    void switchYarnToResizeTug() {
        if (dragging) {
            dragging = false;
            if (drawn) applyCursor(false, true);
        }
        yarnHeld = false;
        yarnActive = false;
        yarnGrabbed = false;
        yarnZState = 0;
        yarnWin.hide(true);
        beginResizeTug();
    }

    void switchYarnToTextSelect() {
        if (yarnHeld && ctrl) ctrl->drop();
        if (dragging) {
            dragging = false;
            if (drawn) applyCursor(false, true);
        }
        yarnHeld = false;
        yarnActive = false;
        yarnGrabbed = false;
        yarnZState = 0;
        yarnWin.hide(true);
        textSelecting = true;
    }

    void cancelYarnImmediately() {
        if (dragging) {
            dragging = false;
            if (drawn) applyCursor(false, true);
        }
        if ((yarnHeld || fileDragging || resizeDragging) && ctrl) ctrl->drop();
        fileDragging = false;
        filePushGrabbed = false;
        resizeDragging = false;
        resizeTugGrabbed = false;
        textSelecting = false;
        dragOriginIsText = false;
        yarnHeld = false;
        yarnActive = false;
        yarnGrabbed = false;
        yarnZState = 0;
        yarnWin.hide(true);
    }

    void releaseBallFromInput(POINT pt, double now) {
        hasOrigin = false;
        dragOriginIsFileArea = false;
        dragOriginIsResizeBorder = false;
        dragOriginIsText = false;
        textSelecting = false;
        suppressYarnThisDrag = false;
        if (resizeDragging) {
            resizeDragging = false;
            resizeTugGrabbed = false;
            if (ctrl) ctrl->setResizeTug(false);
        }
        if (fileDragging) {
            fileDragging = false;
            filePushGrabbed = false;
            if (ctrl) ctrl->drop();
        }
        if (!dragging) return;
        dragging = false;
        applyCursor(false, true);
        updateMonitorFor(pt);
        double dipX = (pt.x - monRect.left) / dpiScale;
        double dipY = (pt.y - monRect.top) / dpiScale;
        ensureController(dipX, dipY, now);
        ctrl->pointerMove(dipX, dipY, now);
        releaseYarn(now);
    }

    void handleMouseEvents(double now) {
        MouseEventItem ev{};
        bool woke = false;
        while (mouseRing.pop(ev)) {
            if (suspended || closing) continue;
            woke = true;
            updateMonitorFor(ev.pt);
            double dipX = (ev.pt.x - monRect.left) / dpiScale;
            double dipY = (ev.pt.y - monRect.top) / dpiScale;
            ensureController(dipX, dipY, now);
            lastMoveMs = now;
            switch (ev.msg) {
                case WM_LBUTTONDOWN:
                    hasOrigin = true;
                    dragOrigin = ev.pt;
                    dragDownMs = now;
                    dragOriginIsResizeBorder = isWindowResizeBorderOrigin(ev.pt);
                    dragOriginIsText = !dragOriginIsResizeBorder && isTextCursorActive();
                    dragOriginIsFileArea = (!dragOriginIsResizeBorder && !dragOriginIsText && yarnMode == YarnMode::HideOnFileDrag)
                                               ? isFileDragOrigin(ev.pt) : false;
                    suppressYarnThisDrag = false;
                    ctrl->press(cat::PawSide::Left, dipX, dipY, now);
                    break;
                case WM_LBUTTONUP:
                    releaseBallFromInput(ev.pt, now);
                    break;
                case WM_RBUTTONDOWN:
                    ctrl->press(cat::PawSide::Right, dipX, dipY, now);
                    break;
                case WM_MBUTTONDOWN:
                    ctrl->press(cat::PawSide::Both, dipX, dipY, now);
                    break;
                case WM_MOUSEWHEEL:
                    ctrl->scroll(0.0, static_cast<double>(-ev.delta), now);
                    break;
                case WM_MOUSEHWHEEL:
                    ctrl->scroll(static_cast<double>(ev.delta), 0.0, now);
                    break;
            }
        }
        if (woke && inLowPowerTier.load(std::memory_order_relaxed)) {
            inLowPowerTier.store(false, std::memory_order_relaxed);
            wakeSignaled.store(false, std::memory_order_relaxed);
            armNextTimer(now);
        }
    }

    bool shouldSuppressYarnDrag(bool activeFileDrag) const {
        if (yarnMode == YarnMode::Disabled) return true;
        if (yarnMode == YarnMode::HideOnFileDrag) {
            return activeFileDrag;
        }
        return false;
    }

    void pollPointer(POINT pt, double now) {
        if (hasOrigin) {
            if (GetAsyncKeyState(VK_LBUTTON) >= 0) {
                releaseBallFromInput(pt, now);
            } else if (dragging) {
                if (isWindowMoveSizeActive()) {
                    // Window resize/move started: hide yarn, keep directional cursor visible & brace paws onto border!
                    suppressYarnThisDrag = true;
                    switchYarnToResizeTug();
                } else if (isTextCursorActive()) {
                    // Text selection detected mid-drag: hide yarn & fade cat semi-transparent so text stays legible.
                    suppressYarnThisDrag = true;
                    switchYarnToTextSelect();
                } else if (yarnMode == YarnMode::HideOnFileDrag && isActiveFileDrag()) {
                    // If an OS file drag starts slightly after yarn appeared, seamlessly switch to cursor-visible file push
                    suppressYarnThisDrag = true;
                    switchYarnToFilePush();
                }
            } else if (!fileDragging && !resizeDragging && !textSelecting && !suppressYarnThisDrag) {
                long long dx = pt.x - dragOrigin.x;
                long long dy = pt.y - dragOrigin.y;
                long long distSq = dx * dx + dy * dy;
                bool activeResize = dragOriginIsResizeBorder || isWindowMoveSizeActive();
                bool activeText = !activeResize && (dragOriginIsText || isTextCursorActive());
                bool activeDrag = (!activeResize && !activeText && yarnMode == YarnMode::HideOnFileDrag) ? isActiveFileDrag() : false;
                if (activeResize && distSq >= 4) {
                    // Grabbing a window border/titlebar: never show yarn, never hide resize arrows, play tug animation!
                    suppressYarnThisDrag = true;
                    updateMonitorFor(pt);
                    double dipX = (pt.x - monRect.left) / dpiScale;
                    double dipY = (pt.y - monRect.top) / dpiScale;
                    ensureController(dipX, dipY, now);
                    ctrl->pointerMove(dipX, dipY, now);
                    beginResizeTug();
                } else if (activeText && distSq >= 9) {
                    // Selecting text with I-beam cursor: suppress yarn ball and fade cat semi-transparent.
                    suppressYarnThisDrag = true;
                    textSelecting = true;
                } else if (activeDrag) {
                    // Real OS file drag confirmed: hide yarn with zero flash & enter Stretch push pose
                    suppressYarnThisDrag = true;
                    updateMonitorFor(pt);
                    double dipX = (pt.x - monRect.left) / dpiScale;
                    double dipY = (pt.y - monRect.top) / dpiScale;
                    ensureController(dipX, dipY, now);
                    ctrl->pointerMove(dipX, dipY, now);
                    beginFilePush();
                } else if (distSq >= 9) {
                    if (shouldSuppressYarnDrag(false)) {
                        // Disabled mode: any drag (sliders/windows/files) plays Stretch push pose without yarn
                        suppressYarnThisDrag = true;
                        updateMonitorFor(pt);
                        double dipX = (pt.x - monRect.left) / dpiScale;
                        double dipY = (pt.y - monRect.top) / dpiScale;
                        ensureController(dipX, dipY, now);
                        ctrl->pointerMove(dipX, dipY, now);
                        beginFilePush();
                    } else {
                        // Inside Desktop/Explorer, wait briefly past the OS drag threshold (~10px or 90ms)
                        // so real icon drags trigger SysDragImage/OLE before showing yarn, while blank-area drags show yarn!
                        int waitPx = std::max({GetSystemMetrics(SM_CXDRAG), GetSystemMetrics(SM_CYDRAG), 4}) + 6;
                        bool pastFileAreaGrace = !dragOriginIsFileArea ||
                                                 distSq >= static_cast<long long>(waitPx) * waitPx ||
                                                 (now - dragDownMs >= 90.0);
                        if (pastFileAreaGrace) {
                            dragging = true;
                            if (drawn) applyCursor(true, true);
                            updateMonitorFor(pt);
                            double dipX = (pt.x - monRect.left) / dpiScale;
                            double dipY = (pt.y - monRect.top) / dpiScale;
                            ensureController(dipX, dipY, now);
                            ctrl->pointerMove(dipX, dipY, now);
                            beginYarn(dipX, dipY);
                        }
                    }
                }
            }
        }
        if (!hasPrevPt || prevPt.x != pt.x || prevPt.y != pt.y) {
            hasPrevPt = true;
            prevPt = pt;
            lastMoveMs = now;
            updateMonitorFor(pt);
            double dipX = (pt.x - monRect.left) / dpiScale;
            double dipY = (pt.y - monRect.top) / dpiScale;
            ensureController(dipX, dipY, now);
            ctrl->setScale(sizeVal / 100.0);
            ctrl->pointerMove(dipX, dipY, now);
        }
    }

    void renderFrame(double now) {
        if (suspended || closing || !ctrl) return;
        if (fpsStartMs == 0.0) fpsStartMs = now;
        if (now > fpsStartMs + 500.0) {
            fpsFrames++;
            fpsWorstMs = std::max(fpsWorstMs, now - lastTickMs);
            if (now > fpsStartMs + 3500.0) {
                double fps = 1000.0 * fpsFrames / (now - fpsStartMs - 500.0);
                wchar_t tip[128];
                swprintf_s(tip, L"猫猫光标 · fps %.1f worstMs %.1f", fps, fpsWorstMs);
                updateTrayTip(tip);
                fpsStartMs = now;
                fpsFrames = 0;
                fpsWorstMs = 0.0;
            }
        }

        double frameStartMs = nowMs();

        double dt = std::clamp((now - lastTickMs) / 1000.0, 0.001, 0.05);
        lastTickMs = now;

        ctrl->setScale(sizeVal / 100.0);
        const auto& p = ctrl->update(dt, now);
        updateWandBend(p.hotX, p.hotY, dt, now);

        // Compute subpixel-exact physical top-left of the size-adaptive DIP cat window
        SpriteBox box = spriteBoxForSize(sizeVal);
        double idealX = std::round(p.x) - box.anchorX;
        double idealY = std::round(p.y) - box.anchorY;
        int physX = monRect.left + static_cast<int>(std::lround(idealX * dpiScale));
        int physY = monRect.top + static_cast<int>(std::lround(idealY * dpiScale));
        double winDipX = (physX - monRect.left) / dpiScale;
        double winDipY = (physY - monRect.top) / dpiScale;

        auto& ctx = catWin.canvas();
        ctx.resetState();
        ctx.clear();
        ctx.save();
        ctx.scale(dpiScale, dpiScale);
        ctx.translate(-winDipX, -winDipY);
        cat::CatRig::DrawOpts opts;
        opts.x = p.x;
        opts.y = p.y;
        opts.scale = p.scale;
        opts.coat = coat;
        opts.hasView = true;
        opts.view[0] = 0.0; opts.view[1] = 0.0; opts.view[2] = viewW; opts.view[3] = viewH;
        if (coat == cat::CatCoat::Gemini && spriteSkin.ready()) {
            rig.drawShadowAndFxPass(ctx, p.pose, opts, -1);
            ctx.restore();
            cat::SpriteSkin::DrawExtra extra;
            extra.cursorDipX = p.hotX - winDipX;
            extra.cursorDipY = p.hotY - winDipY;
            extra.hasCursor = true;
            extra.rollDir = p.rollDir;
            extra.rollProgress = p.rollProgress;
            extra.stateTime = p.stateTime;
            extra.dashWindup = p.dashWindup;
            extra.dashActive = p.dashActive;
            extra.pawCombo = p.pawCombo;
            extra.pawTime = p.pawTime;
            extra.startled = p.startled;
            bool isPushingNow = p.pushing || ((p.grip.valid && p.grip.on) && (yarnHeld || fileDragging || resizeDragging));
            spriteSkin.draw(ctx, p.x - winDipX, p.y - winDipY, p.scale, dpiScale,
                            p.state, p.pose, isPushingNow, now, p.x, p.y, true, extra);
            ctx.save();
            ctx.scale(dpiScale, dpiScale);
            ctx.translate(-winDipX, -winDipY);
            rig.drawShadowAndFxPass(ctx, p.pose, opts, +1);
            ctx.restore();
        } else {
            rig.draw(ctx, p.pose, opts);
            ctx.restore();
        }

        // Smoothly fade cat semi-transparent while selecting text so selected content stays legible.
        double targetCatOp = textSelecting ? 0.32 : 1.0;
        double opRate = textSelecting ? 18.0 : 14.0;
        catOpacity += (targetCatOp - catOpacity) * (1.0 - std::exp(-dt * opRate));
        if (std::fabs(targetCatOp - catOpacity) < 0.01) catOpacity = targetCatOp;
        uint8_t catAlpha = static_cast<uint8_t>(std::lround(std::clamp(catOpacity, 0.0, 1.0) * 255.0));

        // Keep self-test/bench sprite windows fully transparent so automated verification never flashes on screen.
        catWin.present(physX, physY, selfTest ? 0 : catAlpha);

        if (fileDragging && !filePushGrabbed) {
            filePushGrabbed = ctrl->grab(0.0, 0.0);
        }
        if (resizeDragging && !resizeTugGrabbed) {
            resizeTugGrabbed = ctrl->setResizeTug(true);
        }

        // Yarn ball window (only allocated & shown while dragging or fading out)
        if (yarnActive) {
            if (yarnHeld) {
                if (!yarnGrabbed) yarnGrabbed = ctrl->grab(yarn.r * 1.45 / p.scale, yarn.r * cat::YarnBall::CE);
                yarnGripTime += dt;
                double g = p.grip.valid ? p.grip.g : 0.0;
                double angle = p.pose.root.yaw;
                double hx = p.hotX, hy = p.hotY + yarn.r * cat::YarnBall::CE;
                double gx = p.grip.valid ? p.grip.x : 0.0;
                double gy = p.grip.valid ? p.grip.y : 0.0;
                double tx = hx + g * (gx + std::sin(angle) * yarn.r * 0.85 - hx);
                double ty = hy + g * (gy + std::cos(angle) * yarn.r * 0.85 * cat::YarnBall::SE - hy);
                double blend = std::max(1.0 - std::exp(-dt / 0.035), std::min(1.0, yarnGripTime / 0.3));
                yarn.carry(yarn.x + (tx - yarn.x) * blend,
                           yarn.z + (ty / cat::YarnBall::SE - yarn.z) * blend, dt);
            } else if (now - yarnReleasedMs >= 900.0) {
                yarnActive = false;
                yarnZState = 0;
                yarnWin.hide(true); // free DIB & scratch buffers to save RAM when not dragging!
            }
            if (yarnActive) {
                yarn.step(dt, yarnHeld);
                double yarnGroundY = yarn.z * cat::YarnBall::SE;
                double halfY = box.yarnDip * 0.5;
                double yIdealX = std::round(yarn.x) - halfY;
                double yIdealY = std::round(yarnGroundY) - halfY;
                int yPhysX = monRect.left + static_cast<int>(std::lround(yIdealX * dpiScale));
                int yPhysY = monRect.top + static_cast<int>(std::lround(yIdealY * dpiScale));
                double yDipX = (yPhysX - monRect.left) / dpiScale;
                double yDipY = (yPhysY - monRect.top) / dpiScale;

                auto& yctx = yarnWin.canvas();
                yctx.resetState();
                yctx.clear();
                yctx.save();
                yctx.scale(dpiScale, dpiScale);
                yctx.translate(-yDipX, -yDipY);
                yarn.draw(yctx);
                yctx.restore();

                bool wasVisible = yarnWin.visible();
                double op = yarnHeld ? 1.0 : std::clamp((900.0 - (now - yarnReleasedMs)) / 500.0, 0.0, 1.0);
                uint8_t yarnAlpha = static_cast<uint8_t>(std::lround(op * 255.0));
                yarnWin.present(yPhysX, yPhysY, selfTest ? 0 : yarnAlpha);

                // 3D depth-sorted Z-order between cat and yarn ball (with +/-2.5 DIP hysteresis):
                // Cat stays in front when pushing upward/sideways; yarn moves in front only when truly below/ahead of cat.
                double splitY = p.y + yarn.r * 0.35;
                bool wantYarnInFront = (yarnZState == 2) ? (yarnGroundY > splitY - 2.5)
                                                         : (yarnGroundY > splitY + 2.5);
                syncYarnZOrder(wantYarnInFront, !wasVisible);
            }
        }

        // Periodically reaffirm topmost Z-order only if another topmost window actually covers us
        if (now - lastTopmostMs > 2500.0) {
            lastTopmostMs = now;
            if (yarnActive && yarnWin.visible()) {
                LayeredSprite& frontWin = (yarnZState == 2) ? yarnWin : catWin;
                LayeredSprite& backWin  = (yarnZState == 2) ? catWin  : yarnWin;
                if (frontWin.isCoveredByOtherTopmost(backWin.hwnd())) {
                    SetWindowPos(frontWin.hwnd(), HWND_TOPMOST, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                    backWin.placeBehind(frontWin.hwnd());
                }
            } else {
                catWin.ensureTopmost(nullptr);
            }
        }

        if (!drawn) {
            drawn = true;
            if (!selfTest && !suspended && activeEvent && WaitForSingleObject(activeEvent, 0) != WAIT_OBJECT_0) {
                applyCursor(false, true);
            }
        }

        double renderElapsed = nowMs() - frameStartMs;
        if (renderElapsed >= 0.0 && renderElapsed < 100.0) {
            avgRenderMs = avgRenderMs * 0.9 + renderElapsed * 0.1;
        }
    }

    bool installMouseHook();
    void uninstallMouseHook();

    void syncActiveState() {
        if (selfTest || closing) return;
        bool wantSuspend = userPaused || (autoPauseFullscreen && autoPaused);
        if (wantSuspend == suspended) {
            if (suspended) {
                updateTrayTip(userPaused ? L"猫猫光标 · 已暂停" : L"猫猫光标 · 全屏自动静默中");
            }
            return;
        }
        suspended = wantSuspend;
        dragging = false;
        fileDragging = false;
        filePushGrabbed = false;
        resizeDragging = false;
        resizeTugGrabbed = false;
        hasOrigin = hasPrevPt = false;
        dragOriginIsFileArea = dragOriginIsResizeBorder = suppressYarnThisDrag = false;
        inLowPowerTier.store(false, std::memory_order_relaxed);
        wakeSignaled.store(false, std::memory_order_relaxed);
        yarnHeld = false;
        yarnActive = false;
        yarnZState = 0;
        yarnWin.hide(true);
        wandBx = wandBy = wandBvx = wandBvy = wandSmVx = wandSmVy = 0.0;
        wandQx = wandQy = 0;
        wandInited = false;
        if (suspended) {
            if (waitTimer) CancelWaitableTimer(waitTimer);
            uninstallMouseHook();
            restoreCursor();
            ctrl.reset();
            catWin.hide(false);
            updateTrayTip(userPaused ? L"猫猫光标 · 已暂停" : L"猫猫光标 · 全屏自动静默中");
        } else {
            installMouseHook();
            POINT pt{};
            GetCursorPos(&pt);
            double now = nowMs();
            pollPointer(pt, now);
            renderFrame(now);
            if (drawn && (!activeEvent || WaitForSingleObject(activeEvent, 0) != WAIT_OBJECT_0)) {
                applyCursor(false, true);
            }
            updateTrayTip(L"猫猫光标");
            armNextTimer(now);
        }
    }

    void togglePause() {
        if (selfTest) return;
        userPaused = !userPaused;
        syncActiveState();
    }

    void checkFullscreen() {
        if (selfTest || closing) return;
        bool fs = autoPauseFullscreen ? isFullscreenOrGameActive() : false;
        if (fs != autoPaused) {
            autoPaused = fs;
            syncActiveState();
        }
    }

    void armNextTimer(double now) {
        if (!waitTimer || suspended || closing) return;
        int tier = (ctrl && !yarnActive && !isWandSettling() && (now - lastMoveMs > 350.0)) ? ctrl->motionTier() : 0;
        int monitorCap = std::clamp(monHz, 60, 120);
        // Keep CPU headroom on slower laptops/iGPUs so rendering never saturates a core
        int budgetHz = std::clamp(static_cast<int>(420.0 / std::max(avgRenderMs, 1.0)), 30, monitorCap);
        int activeHz = (fpsCap > 0) ? fpsCap : budgetHz;
        int targetHz = (tier == 2) ? std::min(30, activeHz)
                     : (tier == 1) ? std::min(60, activeHz)
                                   : activeHz;
        lastTargetHz_ = targetHz;
        bool lowPower = (targetHz < activeHz);
        inLowPowerTier.store(lowPower, std::memory_order_relaxed);
        if (!lowPower) wakeSignaled.store(false, std::memory_order_relaxed);
        LARGE_INTEGER due{};
        due.QuadPart = -static_cast<LONGLONG>(10000000.0 / targetHz);
        SetWaitableTimer(waitTimer, &due, 0, nullptr, nullptr, FALSE);
    }
};

// Dedicated lightweight WH_MOUSE_LL thread: never shares the render thread, so mouse input never stutters.
struct HookThreadInit {
    App* app = nullptr;
    HANDLE readyEvent = nullptr;
    bool ok = false;
};

LRESULT CALLBACK mouseHookProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code >= 0 && g_app && g_app->hookActive.load(std::memory_order_acquire)) {
        if (wParam == WM_MOUSEMOVE) {
            if (g_app->inLowPowerTier.load(std::memory_order_relaxed)) {
                if (!g_app->wakeSignaled.exchange(true, std::memory_order_acq_rel)) {
                    PostMessageW(g_app->msgHwnd, WM_APP_WAKE, 0, 0);
                }
            }
        } else {
            const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
            int delta = static_cast<short>(HIWORD(ms->mouseData));
            g_app->mouseRing.push({static_cast<UINT>(wParam), ms->pt, delta});
            PostMessageW(g_app->msgHwnd, WM_APP_MOUSE, 0, 0);
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

DWORD WINAPI mouseHookThreadProc(LPVOID param) {
    auto* init = static_cast<HookThreadInit*>(param);
    App* app = init->app;
    HANDLE readyEv = init->readyEvent;

    // Ensure message queue exists before signaling ready
    MSG msg{};
    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    HHOOK hk = SetWindowsHookExW(WH_MOUSE_LL, mouseHookProc, app->hInst, 0);
    init->ok = (hk != nullptr);
    SetEvent(readyEv);
    if (!hk) return 1;

    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        // Message pump only services WH_MOUSE_LL and WM_QUIT
    }
    UnhookWindowsHookEx(hk);
    return 0;
}

bool App::installMouseHook() {
    if (hookThread) return true;
    HANDLE readyEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!readyEv) return false;

    HookThreadInit init{this, readyEv, false};
    hookActive.store(true, std::memory_order_release);
    hookThread = CreateThread(nullptr, 0, mouseHookThreadProc, &init, 0, &hookThreadId);
    if (!hookThread) {
        hookActive.store(false, std::memory_order_release);
        CloseHandle(readyEv);
        return false;
    }
    DWORD waitRes = WaitForSingleObject(readyEv, 3000);
    CloseHandle(readyEv);
    if (waitRes != WAIT_OBJECT_0 || !init.ok) {
        uninstallMouseHook();
        return false;
    }
    return true;
}

void App::uninstallMouseHook() {
    hookActive.store(false, std::memory_order_release);
    if (hookThread) {
        if (hookThreadId != 0) {
            PostThreadMessageW(hookThreadId, WM_QUIT, 0, 0);
        }
        WaitForSingleObject(hookThread, 2000);
        CloseHandle(hookThread);
        hookThread = nullptr;
        hookThreadId = 0;
    }
}

DWORD WINAPI guardWatcherProc(LPVOID param) {
    auto* app = static_cast<App*>(param);
    if (app && app->guardProc) {
        WaitForSingleObject(app->guardProc, INFINITE);
        if (!app->closing && app->msgHwnd) {
            PostMessageW(app->msgHwnd, WM_APP_GUARD_DEAD, 0, 0);
        }
    }
    return 0;
}

LRESULT CALLBACK spriteWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK msgWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_app && msg == g_app->taskbarCreatedMsg && msg != 0) {
        g_app->addTrayIcon();
        return 0;
    }
    switch (msg) {
        case WM_APP_TRAY:
            if (g_app) {
                if (lp == WM_LBUTTONDBLCLK) g_app->togglePause();
                else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) g_app->showTrayMenu();
            }
            return 0;
        case WM_APP_MOUSE:
            if (g_app) g_app->handleMouseEvents(nowMs());
            return 0;
        case WM_APP_WAKE:
            if (g_app && !g_app->suspended && !g_app->closing) {
                g_app->inLowPowerTier.store(false, std::memory_order_relaxed);
                g_app->wakeSignaled.store(false, std::memory_order_relaxed);
                double now = nowMs();
                POINT pt{};
                GetCursorPos(&pt);
                g_app->pollPointer(pt, now);
                g_app->renderFrame(now);
                g_app->armNextTimer(now);
            }
            return 0;
        case WM_APP_GUARD_DEAD:
            if (g_app && !g_app->closing) {
                g_app->restoreCursor();
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_TIMER:
            if (g_app && wp == IDT_FULLSCREEN_CHECK) {
                g_app->checkFullscreen();
            }
            return 0;
        case WM_COMMAND:
            if (g_app) {
                bool redrawNow = false;
                switch (LOWORD(wp)) {
                    case IDM_COAT_GEMINI: g_app->coat = cat::CatCoat::Gemini; g_app->savePrefs(); redrawNow = true; break;
                    case IDM_COAT_BLACK:  g_app->coat = cat::CatCoat::Black;  g_app->savePrefs(); redrawNow = true; break;
                    case IDM_COAT_ORANGE: g_app->coat = cat::CatCoat::Orange; g_app->savePrefs(); redrawNow = true; break;
                    case IDM_COAT_CALICO: g_app->coat = cat::CatCoat::Calico; g_app->savePrefs(); redrawNow = true; break;
                    case IDM_COAT_JIANZHOU: g_app->coat = cat::CatCoat::Jianzhou; g_app->savePrefs(); redrawNow = true; break;
                    case IDM_SIZE_SMALL:  g_app->sizeVal = 55;  g_app->updateSpriteSizes(); g_app->savePrefs(); redrawNow = true; break;
                    case IDM_SIZE_MEDIUM: g_app->sizeVal = 78;  g_app->updateSpriteSizes(); g_app->savePrefs(); redrawNow = true; break;
                    case IDM_SIZE_LARGE:  g_app->sizeVal = 116; g_app->updateSpriteSizes(); g_app->savePrefs(); redrawNow = true; break;
                    case IDM_FPS_AUTO:    g_app->fpsCap = 0;    g_app->savePrefs(); break;
                    case IDM_FPS_60:      g_app->fpsCap = 60;   g_app->savePrefs(); break;
                    case IDM_FPS_30:      g_app->fpsCap = 30;   g_app->savePrefs(); break;
                    case IDM_CUR_CATNIP:
                        g_app->cursorStyle = cat::CursorStyle::CatnipWand;
                        g_app->wandQx = g_app->wandQy = 0;
                        g_app->wandInited = false;
                        g_app->savePrefs();
                        if (!g_app->suspended && g_app->drawn) g_app->applyCursor(g_app->dragging, true);
                        break;
                    case IDM_CUR_CATNIP_STATIC:
                        g_app->cursorStyle = cat::CursorStyle::CatnipWandStatic;
                        g_app->wandBx = g_app->wandBy = g_app->wandBvx = g_app->wandBvy = 0.0;
                        g_app->wandQx = g_app->wandQy = 0;
                        g_app->wandInited = false;
                        g_app->savePrefs();
                        if (!g_app->suspended && g_app->drawn) g_app->applyCursor(g_app->dragging, true);
                        break;
                    case IDM_CUR_LASER_DOT:
                        g_app->cursorStyle = cat::CursorStyle::LaserDot;
                        g_app->wandBx = g_app->wandBy = g_app->wandBvx = g_app->wandBvy = 0.0;
                        g_app->wandQx = g_app->wandQy = 0;
                        g_app->wandInited = false;
                        g_app->savePrefs();
                        if (!g_app->suspended && g_app->drawn) g_app->applyCursor(g_app->dragging, true);
                        break;
                    case IDM_CUR_NATIVE:
                        g_app->cursorStyle = cat::CursorStyle::SystemNative;
                        g_app->savePrefs();
                        g_app->restoreCursor();
                        break;
                    case IDM_YARN_ALWAYS:
                        g_app->yarnMode = YarnMode::Always;
                        g_app->savePrefs();
                        break;
                    case IDM_YARN_HIDE_FILE:
                        g_app->yarnMode = YarnMode::HideOnFileDrag;
                        g_app->savePrefs();
                        break;
                    case IDM_YARN_OFF:
                        g_app->yarnMode = YarnMode::Disabled;
                        g_app->cancelYarnImmediately();
                        g_app->savePrefs();
                        break;
                    case IDM_AUTO_FS:
                        g_app->autoPauseFullscreen = !g_app->autoPauseFullscreen;
                        g_app->savePrefs();
                        g_app->checkFullscreen();
                        break;
                    case IDM_HIDE_CAPTURE:
                        g_app->hideFromCapture = !g_app->hideFromCapture;
                        g_app->applyCaptureVisibility();
                        g_app->savePrefs();
                        break;
                    case IDM_AUTOSTART:
                        if (!setAutoStart(!isAutoStartEnabled()))
                            MessageBoxW(hwnd, L"设置开机自启动失败（注册表写入被拒绝）。", L"CatCursor", MB_OK | MB_ICONWARNING);
                        break;
                    case IDM_TOGGLE:      g_app->togglePause(); break;
                    case IDM_EXIT:        DestroyWindow(hwnd); break;
                }
                if (redrawNow && !g_app->suspended) {
                    double now = nowMs();
                    g_app->renderFrame(now);
                    g_app->armNextTimer(now);
                }
            }
            return 0;
        case WM_QUERYENDSESSION:
        case WM_ENDSESSION:
            if (g_app) g_app->restoreCursor();
            return TRUE;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int runGuard(DWORD parentPid) {
    std::wstring evName = activeEventName(parentPid);
    std::wstring readyName = evName + L".Ready";
    HANDLE hActive = OpenEventW(SYNCHRONIZE, FALSE, evName.c_str());
    HANDLE hParent = OpenProcess(SYNCHRONIZE, FALSE, parentPid);
    HANDLE hReady  = OpenEventW(EVENT_MODIFY_STATE, FALSE, readyName.c_str());
    if (!hActive || !hParent || !hReady) {
        if (hActive) CloseHandle(hActive);
        if (hParent) CloseHandle(hParent);
        if (hReady) CloseHandle(hReady);
        return 1;
    }
    SetEvent(hReady);
    CloseHandle(hReady);

    // Aggressively trim working set while idle waiting (~0.5 MB RAM!)
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    WaitForSingleObject(hParent, INFINITE);
    if (WaitForSingleObject(hActive, 0) == WAIT_OBJECT_0) {
        cat::LaserCursor::restore();
    }
    CloseHandle(hActive);
    CloseHandle(hParent);
    return 0;
}

int runRenderSamples(const std::wstring& outDir) {
    CreateDirectoryW(outDir.c_str(), nullptr);
    cat::CatRig rig;
    const auto& clips = cat::CatClips::instance();
    cat::Canvas2D canvas;
    constexpr int W = 450, H = 450;
    constexpr double DPI = 1.5;
    canvas.resize(W, H, nullptr);

    struct Sample {
        const wchar_t* filename;
        cat::CatCoat coat;
        cat::ClipId clip;
        double t;
        double yaw;
        bool withYarn;
    };
    const Sample samples[] = {
        {L"01_black_idle.png",    cat::CatCoat::Black,  cat::ClipId::Idle,     0.0,  -45 * cat::DEG, false},
        {L"02_black_run.png",     cat::CatCoat::Black,  cat::ClipId::Run,      0.25, -45 * cat::DEG, false},
        {L"03_black_paw.png",     cat::CatCoat::Black,  cat::ClipId::PawLeft,  0.42, -45 * cat::DEG, false},
        {L"04_black_sleep.png",   cat::CatCoat::Black,  cat::ClipId::Sleep,    0.35, -45 * cat::DEG, false},
        {L"05_black_spin.png",    cat::CatCoat::Black,  cat::ClipId::SpinFall, 0.70, -45 * cat::DEG, false},
        {L"06_black_purr.png",    cat::CatCoat::Black,  cat::ClipId::Purr360,  0.45, -45 * cat::DEG, false},
        {L"07_black_meow.png",    cat::CatCoat::Black,  cat::ClipId::Meow,     0.35, -30 * cat::DEG, false},
        {L"08_orange_idle.png",   cat::CatCoat::Orange, cat::ClipId::Idle,     0.15, -45 * cat::DEG, false},
        {L"09_orange_yarn.png",   cat::CatCoat::Orange, cat::ClipId::Stretch,  0.25, -45 * cat::DEG, true},
        {L"10_calico_frontL.png", cat::CatCoat::Calico, cat::ClipId::Idle,     0.0,  -45 * cat::DEG, false},
        {L"11_calico_frontR.png", cat::CatCoat::Calico, cat::ClipId::Idle,     0.15,  45 * cat::DEG, false},
        {L"12_calico_back.png",   cat::CatCoat::Calico, cat::ClipId::Walk,     0.30, 145 * cat::DEG, false},
        {L"13_calico_sleep.png",  cat::CatCoat::Calico, cat::ClipId::Sleep,    0.35, -45 * cat::DEG, false},
        {L"14_calico_meow.png",   cat::CatCoat::Calico, cat::ClipId::Meow,     0.35, -20 * cat::DEG, false},
        {L"15_calico_yarn.png",   cat::CatCoat::Calico, cat::ClipId::Stretch,  0.25, -45 * cat::DEG, true},
        {L"16_jianzhou_front.png", cat::CatCoat::Jianzhou, cat::ClipId::Idle,     0.0,              0.0, false},
        {L"17_jianzhou_walk.png",  cat::CatCoat::Jianzhou, cat::ClipId::Walk,     0.30,  54 * cat::DEG, false},
        {L"18_jianzhou_back.png",  cat::CatCoat::Jianzhou, cat::ClipId::Idle,     0.40, 158 * cat::DEG, false},
        {L"19_jianzhou_sleep.png", cat::CatCoat::Jianzhou, cat::ClipId::Sleep,    0.40, -22 * cat::DEG, false},
        {L"20_jianzhou_meow.png",  cat::CatCoat::Jianzhou, cat::ClipId::Meow,     0.35, -20 * cat::DEG, false},
        {L"21_jianzhou_yarn.png",  cat::CatCoat::Jianzhou, cat::ClipId::Stretch,  0.25, -45 * cat::DEG, true},
    };

    for (const auto& s : samples) {
        cat::CatPose pose = clips.eval(s.clip, s.t, s.yaw);
        pose.root.yaw += s.yaw;
        canvas.resetState();
        canvas.clear();
        canvas.save();
        canvas.scale(DPI, DPI);

        cat::CatRig::DrawOpts opts;
        opts.x = 150.0;
        opts.y = 190.0;
        opts.scale = 1.0;
        opts.coat = s.coat;
        opts.hasView = true;
        opts.view[0] = 0; opts.view[1] = 0; opts.view[2] = 300; opts.view[3] = 300;
        rig.draw(canvas, pose, opts);

        if (s.withYarn) {
            cat::YarnBall yb;
            yb.beginAt(120.0, 200.0, 300.0, 300.0, 1.0);
            yb.carry(110.0, yb.z + 5.0, 0.016);
            yb.step(0.016, true);
            yb.draw(canvas);
        }
        canvas.restore();
        savePremulBgraAsPng(outDir + L"\\" + s.filename, canvas.pixels(), W, H, true);
    }

    // Also render Gemini sprite skin visual samples if assets\sprites is available.
    cat::SpriteSkin gSkin;
    if (gSkin.loadFromExeDir(getExeDir())) {
        auto renderGeminiSample = [&](const wchar_t* fname, const char* st, cat::ClipId cid, double t, double yaw,
                                      bool gripping = false, const cat::SpriteSkin::DrawExtra& extra = {},
                                      double nowMs = 100.0) {
            gSkin.resetMotionState();
            cat::CatPose pose = clips.eval(cid, t, yaw);
            pose.root.yaw += yaw;
            canvas.resetState();
            canvas.clear();
            canvas.save();
            canvas.scale(DPI, DPI);
            cat::CatRig::DrawOpts opts;
            opts.x = 150.0; opts.y = 190.0; opts.scale = 1.0; opts.coat = cat::CatCoat::Gemini;
            opts.hasView = true; opts.view[0] = 0; opts.view[1] = 0; opts.view[2] = 300; opts.view[3] = 300;
            rig.drawShadowAndFxPass(canvas, pose, opts, -1);
            canvas.restore();
            gSkin.draw(canvas, 150.0, 190.0, 1.0, DPI, st, pose, gripping, nowMs, 0.0, 0.0, false, extra);
            canvas.save();
            canvas.scale(DPI, DPI);
            rig.drawShadowAndFxPass(canvas, pose, opts, +1);
            canvas.restore();
            savePremulBgraAsPng(outDir + L"\\" + fname, canvas.pixels(), W, H, true);
        };
        renderGeminiSample(L"00_gemini_idle.png", "idle", cat::ClipId::Idle, 0.0, 45 * cat::DEG);
        renderGeminiSample(L"00_gemini_run_left.png", "run", cat::ClipId::Run, 0.25, -45 * cat::DEG);

        // v1.1 full action coverage visual samples + contact sheet
        struct V11Case {
            const wchar_t* fname;
            const char* state;
            cat::ClipId clip;
            double t;
            double yaw;
            bool gripping;
            cat::SpriteSkin::DrawExtra extra;
            double nowMs;
        };
        cat::SpriteSkin::DrawExtra exGaze{};
        exGaze.hasCursor = true; exGaze.cursorDipX = 220.0; exGaze.cursorDipY = 120.0;
        cat::SpriteSkin::DrawExtra exRollFwd{};
        exRollFwd.rollDir = 1.0; exRollFwd.rollProgress = 0.36;
        cat::SpriteSkin::DrawExtra exRollBack{};
        exRollBack.rollDir = -1.0; exRollBack.rollProgress = 0.36;
        cat::SpriteSkin::DrawExtra exLie{};
        exLie.stateTime = 0.50;
        cat::SpriteSkin::DrawExtra exWake{};
        exWake.stateTime = 0.52;
        cat::SpriteSkin::DrawExtra exStretch{};
        exStretch.stateTime = 0.50;
        cat::SpriteSkin::DrawExtra exPawL{};
        exPawL.pawTime = 0.45;
        cat::SpriteSkin::DrawExtra exPawR{};
        exPawR.pawTime = 0.45;
        cat::SpriteSkin::DrawExtra exPawCombo{};
        exPawCombo.pawCombo = true; exPawCombo.pawTime = 0.42;
        cat::SpriteSkin::DrawExtra exLoad{};
        exLoad.stateTime = 0.20;
        cat::SpriteSkin::DrawExtra exWindup{};
        exWindup.dashWindup = 0.85;
        cat::SpriteSkin::DrawExtra exPounce{};
        exPounce.dashActive = true;
        cat::SpriteSkin::DrawExtra exStartle{};
        exStartle.startled = true;

        const V11Case v11Cases[] = {
            {L"v11_01_idle.png",        "idle",     cat::ClipId::Idle,     0.0,  45 * cat::DEG, false, {},         100.0},
            {L"v11_02_gaze_tilt.png",   "idle",     cat::ClipId::Idle,     0.0,  45 * cat::DEG, false, exGaze,     100.0},
            {L"v11_03_run.png",         "run",      cat::ClipId::Run,      0.25, 45 * cat::DEG, false, {},         100.0},
            {L"v11_04_brake.png",       "brake",    cat::ClipId::Idle,     0.0,  45 * cat::DEG, false, {},         100.0},
            {L"v11_05_roll_fwd.png",    "roll",     cat::ClipId::Roll,     0.36, 45 * cat::DEG, false, exRollFwd,  100.0},
            {L"v11_06_roll_back.png",   "roll",     cat::ClipId::Roll,     0.36, 45 * cat::DEG, false, exRollBack, 100.0},
            {L"v11_07_sit.png",         "sit",      cat::ClipId::Sit,      0.50, 45 * cat::DEG, false, {},         100.0},
            {L"v11_08_liedown.png",     "lieDown",  cat::ClipId::LieDown,  0.50, 45 * cat::DEG, false, exLie,      100.0},
            {L"v11_09_wake.png",        "wake",     cat::ClipId::Wake,     0.52, 45 * cat::DEG, false, exWake,     100.0},
            {L"v11_10_stretch.png",     "stretch",  cat::ClipId::Stretch,  0.50, 45 * cat::DEG, false, exStretch,  100.0},
            {L"v11_11_paw_left.png",    "pawLeft",  cat::ClipId::PawLeft,  0.45, 45 * cat::DEG, false, exPawL,     100.0},
            {L"v11_12_paw_right.png",   "pawRight", cat::ClipId::PawRight, 0.45, 45 * cat::DEG, false, exPawR,     100.0},
            {L"v11_13_paw_combo.png",   "pawBoth",  cat::ClipId::PawBoth,  0.42, 45 * cat::DEG, false, exPawCombo, 100.0},
            {L"v11_14_loading.png",     "loading",  cat::ClipId::Loading,  0.35, 45 * cat::DEG, false, exLoad,     100.0},
            {L"v11_15_dash_windup.png", "idle",     cat::ClipId::Idle,     0.0,  45 * cat::DEG, false, exWindup,   140.0},
            {L"v11_16_pounce.png",      "pounce",   cat::ClipId::Run,      0.20, 45 * cat::DEG, false, exPounce,   100.0},
            {L"v11_17_startle.png",     "startle",  cat::ClipId::Wake,     0.20, 45 * cat::DEG, false, exStartle,  120.0},
            {L"v11_18_happy.png",       "happy",    cat::ClipId::Idle,     0.0,  45 * cat::DEG, false, {},         100.0},
            {L"v11_19_push_yarn.png",   "run",      cat::ClipId::Run,      0.22, 45 * cat::DEG, true,  {},         100.0},
            {L"v11_20_sleep.png",       "sleep",    cat::ClipId::Sleep,    0.35, 45 * cat::DEG, false, {},         100.0},
        };

        // Compose a 5x4 contact sheet (1125x900) for fast visual inspection alongside individual PNGs
        constexpr int COLS = 5, ROWS = 4, CELL = 225;
        cat::Canvas2D sheet;
        sheet.resize(COLS * CELL, ROWS * CELL, nullptr);
        sheet.clear();
        for (int idx = 0; idx < 20; ++idx) {
            const auto& vc = v11Cases[idx];
            renderGeminiSample(vc.fname, vc.state, vc.clip, vc.t, vc.yaw, vc.gripping, vc.extra, vc.nowMs);
            int col = idx % COLS, row = idx / COLS;
            uint32_t bg = ((col + row) & 1) ? 0xFFEAE7F3u : 0xFFF7F5FCu;
            for (int sy = 0; sy < CELL; ++sy) {
                int srcY = sy * 2;
                uint32_t* dstRow = sheet.pixels() + static_cast<size_t>(row * CELL + sy) * (COLS * CELL) + col * CELL;
                const uint32_t* srcRow = canvas.pixels() + static_cast<size_t>(srcY) * W;
                for (int sx = 0; sx < CELL; ++sx) {
                    uint32_t sp = srcRow[sx * 2];
                    uint32_t sa = sp >> 24;
                    if (sa == 0) {
                        dstRow[sx] = bg;
                    } else if (sa == 255) {
                        dstRow[sx] = sp;
                    } else {
                        uint32_t inv = 255 - sa;
                        uint32_t ob = std::min<uint32_t>(255, (sp & 0xFF) + (((bg & 0xFF) * inv + 127) / 255));
                        uint32_t og = std::min<uint32_t>(255, ((sp >> 8) & 0xFF) + ((((bg >> 8) & 0xFF) * inv + 127) / 255));
                        uint32_t or_ = std::min<uint32_t>(255, ((sp >> 16) & 0xFF) + ((((bg >> 16) & 0xFF) * inv + 127) / 255));
                        dstRow[sx] = ob | (og << 8) | (or_ << 16) | 0xFF000000u;
                    }
                }
            }
        }
        savePremulBgraAsPng(outDir + L"\\v11_gemini_sheet.png", sheet.pixels(), COLS * CELL, ROWS * CELL, false);

        // 1) Controller-driven Roll continuity strip (2x6): Row 0 = single forward notch 0->360->land, Row 1 = single reverse notch 0->-360->land
        {
            constexpr int RCOLS = 6, RROWS = 2, RCELL = 225;
            cat::Canvas2D rSheet;
            rSheet.resize(RCOLS * RCELL, RROWS * RCELL, nullptr);
            rSheet.clear();

            auto blitCell = [&](int col, int row) {
                uint32_t bg = ((col + row) & 1) ? 0xFFEAE7F3u : 0xFFF7F5FCu;
                for (int sy = 0; sy < RCELL; ++sy) {
                    int srcY = sy * 2;
                    uint32_t* dstRow = rSheet.pixels() + static_cast<size_t>(row * RCELL + sy) * (RCOLS * RCELL) + col * RCELL;
                    const uint32_t* srcRow = canvas.pixels() + static_cast<size_t>(srcY) * W;
                    for (int sx = 0; sx < RCELL; ++sx) {
                        uint32_t sp = srcRow[sx * 2];
                        uint32_t sa = sp >> 24;
                        if (sa == 0) dstRow[sx] = bg;
                        else if (sa == 255) dstRow[sx] = sp;
                        else {
                            uint32_t inv = 255 - sa;
                            uint32_t ob = std::min<uint32_t>(255, (sp & 0xFF) + (((bg & 0xFF) * inv + 127) / 255));
                            uint32_t og = std::min<uint32_t>(255, ((sp >> 8) & 0xFF) + ((((bg >> 8) & 0xFF) * inv + 127) / 255));
                            uint32_t or_ = std::min<uint32_t>(255, ((sp >> 16) & 0xFF) + ((((bg >> 16) & 0xFF) * inv + 127) / 255));
                            dstRow[sx] = ob | (og << 8) | (or_ << 16) | 0xFF000000u;
                        }
                    }
                }
            };

            auto captureRollRow = [&](int row, double scrollDelta) {
                cat::CatController rc(150.0, 190.0, 1.0, false);
                rc.setBounds(600.0, 600.0);
                gSkin.resetMotionState();
                double tm = 100.0;
                rc.update(0.016, tm);
                rc.scroll(0.0, scrollDelta, tm);
                const double targets[5] = {0.10, 0.30, 0.52, 0.78, 0.995};
                bool captured[6] = {};
                bool sawRoll = false;
                for (int f = 0; f < 90; ++f) {
                    tm += 16.0;
                    auto out = rc.update(0.016, tm);
                    canvas.resetState();
                    canvas.clear();
                    canvas.save();
                    canvas.scale(DPI, DPI);
                    cat::CatRig::DrawOpts opts;
                    opts.x = 150.0; opts.y = 190.0; opts.scale = 1.0; opts.coat = cat::CatCoat::Gemini;
                    opts.hasView = true; opts.view[0] = 0; opts.view[1] = 0; opts.view[2] = 300; opts.view[3] = 300;
                    rig.drawShadowAndFxPass(canvas, out.pose, opts, -1);
                    canvas.restore();
                    cat::SpriteSkin::DrawExtra ex{};
                    ex.rollDir = out.rollDir;
                    ex.rollProgress = out.rollProgress;
                    ex.stateTime = out.stateTime;
                    gSkin.draw(canvas, 150.0, 190.0, 1.0, DPI, out.state, out.pose, false, tm, out.x, out.y, true, ex);
                    canvas.save();
                    canvas.scale(DPI, DPI);
                    rig.drawShadowAndFxPass(canvas, out.pose, opts, +1);
                    canvas.restore();

                    if (std::strcmp(out.state, "roll") == 0) {
                        sawRoll = true;
                        double ap = std::fabs(out.rollProgress);
                        for (int k = 0; k < 5; ++k) {
                            if (!captured[k] && ap >= targets[k]) {
                                captured[k] = true;
                                blitCell(k, row);
                            }
                        }
                    } else if (sawRoll && !captured[5]) {
                        captured[5] = true;
                        blitCell(5, row);
                        break;
                    }
                }
            };
            captureRollRow(0, 120.0);
            captureRollRow(1, -120.0);
            savePremulBgraAsPng(outDir + L"\\v11_roll_seq.png", rSheet.pixels(), RCOLS * RCELL, RROWS * RCELL, false);
        }

        // 2) LieDown -> Sleep smooth crossfade sequence strip (1x6)
        {
            constexpr int LCOLS = 6, LCELL = 225;
            cat::Canvas2D lSheet;
            lSheet.resize(LCOLS * LCELL, LCELL, nullptr);
            lSheet.clear();
            struct LieStep { const char* st; cat::ClipId cid; double t; };
            const LieStep steps[LCOLS] = {
                {"sit",     cat::ClipId::Sit,     0.50},
                {"lieDown", cat::ClipId::LieDown, 0.35},
                {"lieDown", cat::ClipId::LieDown, 0.62},
                {"lieDown", cat::ClipId::LieDown, 0.76},
                {"lieDown", cat::ClipId::LieDown, 0.88},
                {"sleep",   cat::ClipId::Sleep,   0.35},
            };
            for (int k = 0; k < LCOLS; ++k) {
                cat::SpriteSkin::DrawExtra ex{};
                ex.stateTime = steps[k].t;
                gSkin.resetMotionState();
                cat::CatPose pose = clips.eval(steps[k].cid, steps[k].t, 45 * cat::DEG);
                pose.root.yaw += 45 * cat::DEG;
                canvas.resetState();
                canvas.clear();
                canvas.save();
                canvas.scale(DPI, DPI);
                cat::CatRig::DrawOpts opts;
                opts.x = 150.0; opts.y = 190.0; opts.scale = 1.0; opts.coat = cat::CatCoat::Gemini;
                opts.hasView = true; opts.view[0] = 0; opts.view[1] = 0; opts.view[2] = 300; opts.view[3] = 300;
                rig.drawShadowAndFxPass(canvas, pose, opts, -1);
                canvas.restore();
                gSkin.draw(canvas, 150.0, 190.0, 1.0, DPI, steps[k].st, pose, false, 100.0, 0.0, 0.0, false, ex);
                canvas.save();
                canvas.scale(DPI, DPI);
                rig.drawShadowAndFxPass(canvas, pose, opts, +1);
                canvas.restore();

                uint32_t bg = (k & 1) ? 0xFFEAE7F3u : 0xFFF7F5FCu;
                for (int sy = 0; sy < LCELL; ++sy) {
                    int srcY = sy * 2;
                    uint32_t* dstRow = lSheet.pixels() + static_cast<size_t>(sy) * (LCOLS * LCELL) + k * LCELL;
                    const uint32_t* srcRow = canvas.pixels() + static_cast<size_t>(srcY) * W;
                    for (int sx = 0; sx < LCELL; ++sx) {
                        uint32_t sp = srcRow[sx * 2];
                        uint32_t sa = sp >> 24;
                        if (sa == 0) dstRow[sx] = bg;
                        else if (sa == 255) dstRow[sx] = sp;
                        else {
                            uint32_t inv = 255 - sa;
                            uint32_t ob = std::min<uint32_t>(255, (sp & 0xFF) + (((bg & 0xFF) * inv + 127) / 255));
                            uint32_t og = std::min<uint32_t>(255, ((sp >> 8) & 0xFF) + ((((bg >> 8) & 0xFF) * inv + 127) / 255));
                            uint32_t or_ = std::min<uint32_t>(255, ((sp >> 16) & 0xFF) + ((((bg >> 16) & 0xFF) * inv + 127) / 255));
                            dstRow[sx] = ob | (og << 8) | (or_ << 16) | 0xFF000000u;
                        }
                    }
                }
            }
            savePremulBgraAsPng(outDir + L"\\v11_liedown_sleep_seq.png", lSheet.pixels(), LCOLS * LCELL, LCELL, false);
        }
    }
    return 0;
}

int runRenderCursors(const std::wstring& outPath) {
    // 3x3 directional bend matrix (Left/Center/Right x Up/Center/Down) inside 32x32 logical box (4x zoom = 128x128 cell)
    constexpr int CELL = 128;
    constexpr int W = CELL * 3, H = CELL * 3;
    cat::Canvas2D c;
    c.resize(W, H, nullptr);
    c.clear();

    const double bVals[3] = {-1.0, 0.0, 1.0};
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            double x0 = col * CELL, y0 = row * CELL;
            bool dark = ((row + col) & 1) == 1;
            c.setFillStyle(dark ? cat::RGBA::fromHex(0x2B2D30) : cat::RGBA::fromHex(0xF3F4F6));
            c.beginPath();
            c.moveTo(x0, y0); c.lineTo(x0 + CELL, y0); c.lineTo(x0 + CELL, y0 + CELL); c.lineTo(x0, y0 + CELL);
            c.closePath(); c.fill();

            // Subtle crosshair at the fixed click hotspot so we can visually confirm 0-px hotspot drift!
            double sc = 4.0;
            double hx = x0 + cat::LaserCursor::HOT_X * sc;
            double hy = y0 + cat::LaserCursor::HOT_Y * sc;
            c.setStrokeStyle(dark ? cat::RGBA{220, 225, 235, 110} : cat::RGBA{70, 75, 85, 110});
            c.setLineWidth(1.5);
            c.beginPath();
            c.moveTo(hx - 8, hy - 8); c.lineTo(hx + 8, hy + 8);
            c.moveTo(hx + 8, hy - 8); c.lineTo(hx - 8, hy + 8);
            c.stroke();

            cat::LaserCursor::drawCatnipWand(c, x0, y0, sc, bVals[col], bVals[row]);
        }
    }

    // Verify 48x48 bounding box at neutral AND extreme bend states (confirm zero clipping inside 48x48!)
    std::ofstream f(getExeDir() + L"\\build\\wand_bbox.txt", std::ios::trunc);
    for (double by : {-1.0, 0.0, 1.0}) {
        for (double bx : {-1.0, 0.0, 1.0}) {
            cat::Canvas2D c48;
            c48.resize(48, 48, nullptr);
            c48.clear();
            cat::LaserCursor::drawCatnipWand(c48, 0.0, 0.0, 48.0 / 32.0, bx, by);
            int minX = 48, minY = 48, maxX = -1, maxY = -1;
            for (int y = 0; y < 48; ++y) {
                for (int x = 0; x < 48; ++x) {
                    if ((c48.pixels()[y * 48 + x] >> 24) > 20) {
                        minX = std::min(minX, x); minY = std::min(minY, y);
                        maxX = std::max(maxX, x); maxY = std::max(maxY, y);
                    }
                }
            }
            bool clipped = (minX == 0 || minY == 0 || maxX == 47 || maxY == 47);
            f << "b=(" << bx << "," << by << ") bbox=(" << minX << "," << minY << ")..(" << maxX << "," << maxY
              << ") W=" << (maxX - minX + 1) << " H=" << (maxY - minY + 1)
              << (clipped ? " CLIPPED!" : " ok") << "\n";
        }
    }
    // Also render extra cursor sheet (LaserDot + 5 green resize arrows + 5 red resize arrows) alongside outPath
    {
        constexpr int COLS = 6, ROWS = 2;
        cat::Canvas2D ex;
        ex.resize(CELL * COLS, CELL * ROWS, nullptr);
        ex.clear();
        for (int row = 0; row < ROWS; ++row) {
            for (int col = 0; col < COLS; ++col) {
                double x0 = col * CELL, y0 = row * CELL;
                bool dark = ((row + col) & 1) == 1;
                ex.setFillStyle(dark ? cat::RGBA::fromHex(0x2B2D30) : cat::RGBA::fromHex(0xF3F4F6));
                ex.beginPath();
                ex.moveTo(x0, y0); ex.lineTo(x0 + CELL, y0); ex.lineTo(x0 + CELL, y0 + CELL); ex.lineTo(x0, y0 + CELL);
                ex.closePath(); ex.fill();
                double sc = 4.0;
                if (col == 0) {
                    if (row == 0) cat::LaserCursor::drawCatnipWand(ex, x0, y0, sc, 0.0, 0.0);
                    else cat::LaserCursor::drawLaserDot(ex, x0, y0, sc);
                } else {
                    cat::LaserCursor::drawResizeArrow(ex, x0, y0, sc, col - 1, row == 1);
                }
            }
        }
        savePremulBgraAsPng(getExeDir() + L"\\build\\cursors_extra.png", ex.pixels(), CELL * COLS, CELL * ROWS, false);
    }
    return savePremulBgraAsPng(outPath, c.pixels(), W, H, false) ? 0 : 1;
}

struct V11VerifyResult {
    bool ok = true;
    bool rollFwdOk = true;
    bool rollBackOk = true;
    bool rollReverseOk = true;
    bool restChainOk = true;
    bool lieCrossfadeOk = true;
    bool stretchPushOk = true;
    bool pawOk = true;
    bool loadingOk = true;
    bool dashWindupOk = true;
    bool skinRenderOk = true;
    bool handleDeltaZero = true;
    double rollFwdEnd = 0.0;
    double rollFwdMaxStep = 0.0;
    int rollFwdFrames = 0;
    double rollBackEnd = 0.0;
    double rollBackMaxStep = 0.0;
    int rollBackFrames = 0;
    double rollRevEnd = 0.0;
    double rollRevMaxStep = 0.0;
    int rollRevFrames = 0;
    long skinGdiDelta = 0;
    long skinUserDelta = 0;
};

// Pure offscreen, zero-side-effect v1.1 verification (no Win32 windows, no HKCU writes, no cursor changes)
V11VerifyResult runV11OffscreenVerify() {
    V11VerifyResult res{};

    auto simRollNotch = [](double delta, double& outEnd, double& outMaxStep, int& outFrames, bool& outExited) {
        cat::CatController c(500.0, 400.0, 0.78, false);
        c.setBounds(2560.0, 1440.0);
        double t = 100.0;
        c.update(0.016, t);
        c.scroll(0.0, delta, t);
        bool entered = false;
        outExited = false;
        outEnd = 0.0;
        outMaxStep = 0.0;
        outFrames = 0;
        double prevP = 0.0;
        for (int i = 0; i < 120; ++i) {
            t += 16.0;
            auto out = c.update(0.016, t);
            if (std::strcmp(out.state, "roll") == 0) {
                if (entered) outMaxStep = std::max(outMaxStep, std::fabs(out.rollProgress - prevP));
                entered = true;
                prevP = out.rollProgress;
                outEnd = out.rollProgress;
                ++outFrames;
            } else if (entered) {
                outExited = true;
                break;
            }
        }
        return entered;
    };

    // 1a) Single forward scroll notch: must reach exact +1.0 turn (360 deg) cleanly without early 311-deg truncation
    bool fwdExit = false;
    bool fwdEnter = simRollNotch(120.0, res.rollFwdEnd, res.rollFwdMaxStep, res.rollFwdFrames, fwdExit);
    if (!fwdEnter || !fwdExit || std::fabs(res.rollFwdEnd - 1.0) > 1e-4 || res.rollFwdMaxStep > 0.12) {
        res.rollFwdOk = false;
    }

    // 1b) Single reverse scroll notch: must reach exact -1.0 turn (-360 deg) cleanly without overshooting past -1.0
    bool backExit = false;
    bool backEnter = simRollNotch(-120.0, res.rollBackEnd, res.rollBackMaxStep, res.rollBackFrames, backExit);
    if (!backEnter || !backExit || std::fabs(res.rollBackEnd + 1.0) > 1e-4 || res.rollBackMaxStep > 0.12) {
        res.rollBackOk = false;
    }

    // 1c) Mid-roll direction reversal: forward scroll -> reverse scroll mid-tumble -> continuous settle on exact integer turn
    {
        cat::CatController cr(500.0, 400.0, 0.78, false);
        cr.setBounds(2560.0, 1440.0);
        double t = 100.0;
        cr.update(0.016, t);
        cr.scroll(0.0, 120.0, t);
        bool entered = false, reversedSent = false, sawNegVel = false, exited = false;
        double prevP = 0.0;
        for (int i = 0; i < 160; ++i) {
            t += 16.0;
            auto out = cr.update(0.016, t);
            if (std::strcmp(out.state, "roll") == 0) {
                if (entered) {
                    double dp = out.rollProgress - prevP;
                    res.rollRevMaxStep = std::max(res.rollRevMaxStep, std::fabs(dp));
                    if (reversedSent && dp < -1e-4) sawNegVel = true;
                }
                entered = true;
                prevP = out.rollProgress;
                res.rollRevEnd = out.rollProgress;
                ++res.rollRevFrames;
                if (!reversedSent && out.rollProgress >= 0.30) {
                    cr.scroll(0.0, -180.0, t);
                    reversedSent = true;
                } else if (reversedSent && i < 26) {
                    cr.scroll(0.0, -180.0, t);
                }
            } else if (entered) {
                exited = true;
                break;
            }
        }
        double distInt = std::fabs(res.rollRevEnd - std::round(res.rollRevEnd));
        if (!entered || !reversedSent || !sawNegVel || !exited || distInt > 1e-4 || res.rollRevMaxStep > 0.12) {
            res.rollReverseOk = false;
        }
    }

    // 2) Sit -> LieDown -> Sleep -> Wake chain
    {
        cat::CatController c2(500.0, 400.0, 0.78, false);
        c2.setBounds(2560.0, 1440.0);
        c2.trigger(cat::ClipId::Sit);
        if (std::strcmp(c2.update(0.016, 100.0).state, "sit") != 0) res.restChainOk = false;
        c2.trigger(cat::ClipId::LieDown);
        if (std::strcmp(c2.update(0.016, 116.0).state, "lieDown") != 0) res.restChainOk = false;
        c2.trigger(cat::ClipId::Wake);
        if (std::strcmp(c2.update(0.016, 132.0).state, "wake") != 0) res.restChainOk = false;
    }

    // 3) Stretch standalone (pushing==false) vs Push/Grab (pushing==true)
    {
        cat::CatController c3(500.0, 400.0, 0.78, false);
        c3.setBounds(2560.0, 1440.0);
        c3.trigger(cat::ClipId::Stretch);
        auto stOut = c3.update(0.016, 100.0);
        if (std::strcmp(stOut.state, "stretch") != 0 || stOut.pushing) res.stretchPushOk = false;
        c3.grab(10.0, 0.0);
        auto grOut = c3.update(0.016, 116.0);
        if (std::strcmp(grOut.state, "stretch") != 0 || !grOut.pushing) res.stretchPushOk = false;
    }

    // 4) PawLeft / PawRight single vs double-click combo / PawBoth
    {
        cat::CatController c4(500.0, 400.0, 0.78, false);
        c4.setBounds(2560.0, 1440.0);
        c4.press(cat::PawSide::Left, 500.0, 400.0, 1000.0);
        auto pl = c4.update(0.016, 1016.0);
        if (std::strcmp(pl.state, "pawLeft") != 0 || pl.pawCombo) res.pawOk = false;
        c4.press(cat::PawSide::Left, 500.0, 400.0, 1150.0);
        auto pc = c4.update(0.016, 1166.0);
        if (!pc.pawCombo) res.pawOk = false;

        cat::CatController c4r(500.0, 400.0, 0.78, false);
        c4r.setBounds(2560.0, 1440.0);
        c4r.press(cat::PawSide::Right, 500.0, 400.0, 2000.0);
        auto pr = c4r.update(0.016, 2016.0);
        if (std::strcmp(pr.state, "pawRight") != 0 || pr.pawCombo) res.pawOk = false;
    }

    // 5) Loading state
    {
        cat::CatController c5(500.0, 400.0, 0.78, false);
        c5.setBounds(2560.0, 1440.0);
        c5.trigger(cat::ClipId::Loading);
        if (std::strcmp(c5.update(0.016, 100.0).state, "loading") != 0) res.loadingOk = false;
    }

    // 6) Dash 0.12s anticipation windup -> active launch
    {
        cat::CatController c6(300.0, 400.0, 0.78, false);
        c6.setBounds(2560.0, 1440.0);
        c6.pointerMove(300.0, 400.0, 1000.0);
        c6.update(0.016, 1016.0);
        c6.pointerMove(1100.0, 400.0, 1120.0);
        bool sawWindup = false, sawLaunch = false;
        double dtT = 1120.0;
        for (int i = 0; i < 25; ++i) {
            dtT += 16.0;
            auto dOut = c6.update(0.016, dtT);
            if (dOut.dashWindup > 0.0) sawWindup = true;
            if (dOut.dashActive) sawLaunch = true;
        }
        if (!sawWindup || !sawLaunch) res.dashWindupOk = false;
    }

    // 7) 8-layer SpriteSkin rendering across all states + LieDown->Sleep crossfade continuity + GDI/USER handle audit
    DWORD skinGdiBefore = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD skinUsrBefore = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    {
        cat::SpriteSkin skinTest;
        if (!skinTest.loadFromExeDir(getExeDir()) || !skinTest.rigReady() || skinTest.rigLayerCount() != 8) {
            res.skinRenderOk = false;
            res.lieCrossfadeOk = false;
        } else {
            cat::Canvas2D cTest;
            cTest.resize(300, 300, nullptr);
            const char* statesToRender[] = {
                "idle", "run", "roll", "sit", "lieDown", "wake", "stretch",
                "pawLeft", "pawRight", "pawBoth", "loading", "brake", "pounce", "startle", "happy", "sleep", "dizzy", "purr360"
            };
            cat::CatPose restPose = cat::CatPose::rest();
            for (const char* stName : statesToRender) {
                skinTest.resetMotionState();
                cTest.resetState();
                cTest.clear();
                cat::SpriteSkin::DrawExtra ex{};
                ex.hasCursor = true; ex.cursorDipX = 210.0; ex.cursorDipY = 95.0;
                ex.rollDir = 1.0; ex.rollProgress = 0.35; ex.stateTime = 0.45;
                ex.pawCombo = (std::strcmp(stName, "pawBoth") == 0);
                ex.pawTime = 0.45;
                ex.dashActive = (std::strcmp(stName, "pounce") == 0);
                ex.startled = (std::strcmp(stName, "startle") == 0);
                skinTest.draw(cTest, 150.0, 175.0, 1.0, 1.0, stName, restPose, false, 120.0, 0.0, 0.0, false, ex);
                int nonZero = 0, opaqueBlackBox = 0;
                const uint32_t* p = cTest.pixels();
                for (int i = 0; i < 300 * 300; ++i) {
                    uint32_t a = p[i] >> 24;
                    if (a > 0) {
                        ++nonZero;
                        if (a == 255 && (p[i] & 0x00FFFFFFu) == 0) ++opaqueBlackBox;
                    }
                }
                if (nonZero < 300 || opaqueBlackBox > nonZero / 2) {
                    res.skinRenderOk = false;
                }
            }

            // Verify LieDown -> Sleep crossfade produces smooth intermediate blended frames (not abrupt cut)
            const double lieTs[] = {0.55, 0.70, 0.80, 0.90, 0.98};
            std::vector<uint32_t> prevBuf;
            for (double lt : lieTs) {
                skinTest.resetMotionState();
                cTest.resetState();
                cTest.clear();
                cat::SpriteSkin::DrawExtra ex{};
                ex.stateTime = lt;
                skinTest.draw(cTest, 150.0, 175.0, 1.0, 1.0, "lieDown", restPose, false, 120.0, 0.0, 0.0, false, ex);
                int nonZero = 0;
                for (int i = 0; i < 300 * 300; ++i) {
                    if ((cTest.pixels()[i] >> 24) > 0) ++nonZero;
                }
                if (nonZero < 300) res.lieCrossfadeOk = false;
                if (!prevBuf.empty()) {
                    long long diffPixels = 0;
                    for (int i = 0; i < 300 * 300; ++i) {
                        if (cTest.pixels()[i] != prevBuf[i]) ++diffPixels;
                    }
                    // Adjacent frames across the crossfade band must actually evolve smoothly (non-zero delta)
                    if (lt >= 0.70 && lt <= 0.90 && diffPixels == 0) res.lieCrossfadeOk = false;
                }
                prevBuf.assign(cTest.pixels(), cTest.pixels() + 300 * 300);
            }
        }
    }
    DWORD skinGdiAfter = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD skinUsrAfter = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    res.skinGdiDelta = static_cast<long>(skinGdiAfter) - static_cast<long>(skinGdiBefore);
    res.skinUserDelta = static_cast<long>(skinUsrAfter) - static_cast<long>(skinUsrBefore);
    if (res.skinGdiDelta != 0 || res.skinUserDelta != 0) res.handleDeltaZero = false;

    res.ok = res.rollFwdOk && res.rollBackOk && res.rollReverseOk && res.restChainOk &&
             res.lieCrossfadeOk && res.stretchPushOk && res.pawOk && res.loadingOk &&
             res.dashWindupOk && res.skinRenderOk && res.handleDeltaZero;
    return res;
}

int runVerifyV11Cli(const std::wstring& reportPath) {
    V11VerifyResult r = runV11OffscreenVerify();
    if (!reportPath.empty()) {
        std::ofstream f(reportPath, std::ios::trunc);
        f << "status=" << (r.ok ? "ok" : "fail")
          << " roll_fwd_ok=" << (r.rollFwdOk ? "true" : "false")
          << " roll_fwd_end=" << r.rollFwdEnd
          << " roll_fwd_max_step=" << r.rollFwdMaxStep
          << " roll_fwd_frames=" << r.rollFwdFrames
          << " roll_back_ok=" << (r.rollBackOk ? "true" : "false")
          << " roll_back_end=" << r.rollBackEnd
          << " roll_back_max_step=" << r.rollBackMaxStep
          << " roll_back_frames=" << r.rollBackFrames
          << " roll_rev_ok=" << (r.rollReverseOk ? "true" : "false")
          << " roll_rev_end=" << r.rollRevEnd
          << " roll_rev_max_step=" << r.rollRevMaxStep
          << " roll_rev_frames=" << r.rollRevFrames
          << " rest_chain_ok=" << (r.restChainOk ? "true" : "false")
          << " lie_crossfade_ok=" << (r.lieCrossfadeOk ? "true" : "false")
          << " stretch_push_ok=" << (r.stretchPushOk ? "true" : "false")
          << " paw_ok=" << (r.pawOk ? "true" : "false")
          << " loading_ok=" << (r.loadingOk ? "true" : "false")
          << " dash_windup_ok=" << (r.dashWindupOk ? "true" : "false")
          << " skin_render_ok=" << (r.skinRenderOk ? "true" : "false")
          << " gdi_delta=" << r.skinGdiDelta
          << " user_delta=" << r.skinUserDelta
          << "\n";
    }
    return r.ok ? 0 : 4;
}

int runSelfTest(HINSTANCE hInst) {
    App app;
    app.hInst = hInst;
    app.selfTest = true;

    WNDCLASSW sc{};
    sc.lpfnWndProc = spriteWndProc;
    sc.hInstance = hInst;
    const bool loadedSkin = app.spriteSkin.loadFromExeDir(getExeDir());
    sc.lpszClassName = L"CatCursorSpriteTest";
    RegisterClassW(&sc);

    if (!app.catWin.create(hInst, sc.lpszClassName) || !app.yarnWin.create(hInst, sc.lpszClassName)) {
        return 1;
    }

    POINT center{GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2};
    app.updateMonitorFor(center);
    double t = nowMs();

    auto stepAt = [&](POINT p, const char* act, int dx = 0, int dy = 0) {
        app.updateMonitorFor(p);
        double dipX = (p.x - app.monRect.left) / app.dpiScale;
        double dipY = (p.y - app.monRect.top) / app.dpiScale;
        app.ensureController(dipX, dipY, t);
        app.ctrl->pointerMove(dipX, dipY, t);
        if (std::strcmp(act, "left") == 0) app.ctrl->press(cat::PawSide::Left, dipX, dipY, t);
        else if (std::strcmp(act, "right") == 0) app.ctrl->press(cat::PawSide::Right, dipX, dipY, t);
        else if (std::strcmp(act, "both") == 0) app.ctrl->press(cat::PawSide::Both, dipX, dipY, t);
        else if (std::strcmp(act, "scroll") == 0) app.ctrl->scroll(dx, dy, t);
        else if (std::strcmp(act, "drag") == 0) app.beginYarn(dipX, dipY);
        else if (std::strcmp(act, "drop") == 0) app.releaseYarn(t);
        else if (std::strcmp(act, "meow") == 0) app.ctrl->meow(1.0);

        for (int f = 0; f < 10; ++f) {
            t += 16.0;
            app.renderFrame(t);
        }
    };

    POINT p = center;
    const char* actions[] = {"", "left", "right", "both", "scroll", "drag", "", "drop", "meow"};
    for (const char* act : actions) {
        p.x += 12; p.y += 6;
        stepAt(p, act, 0, 120);
        if (std::strcmp(act, "drag") == 0 && !(app.yarnHeld && app.yarnActive)) return 2;
    }
    // Exercise the actual selection fade on the real layered test window.
    stepAt(p, "drag");
    app.switchYarnToTextSelect();
    for (int i=0; i<3; ++i) stepAt(p, "");
    const bool faded = app.textSelecting && !app.yarnHeld && !app.yarnActive
        && std::abs(app.catOpacity - 0.32) < 0.02;
    app.cancelYarnImmediately();
    for (int i=0; i<3; ++i) stepAt(p, "");
    const bool textFadeOk = faded && !app.textSelecting && app.catOpacity > 0.98;
    // Exercise the other coats, including Jianzhou's sleeping expression.
    app.coat = cat::CatCoat::Orange;
    stepAt(p, "");
    app.coat = cat::CatCoat::Calico;
    stepAt(p, "");
    app.coat = cat::CatCoat::Jianzhou;
    stepAt(p, "");

    // Also verify calm/sleep state progression and motionTier() == 2
    for (int f = 0; f < 260; ++f) {
        t += 20.0;
        app.renderFrame(t);
    }
    int sleepTier = app.ctrl ? app.ctrl->motionTier() : -1;

    // Verify visible alpha pixels in layered cat buffer
    int visible = 0;
    const uint32_t* px = app.catWin.bits();
    int total = app.catWin.width() * app.catWin.height();
    for (int i = 0; i < total; ++i) {
        if ((px[i] >> 24) > 0) ++visible;
    }
    LONG_PTR ex = GetWindowLongPtrW(app.catWin.hwnd(), GWL_EXSTYLE);
    bool clickThrough = ((ex & (WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) ==
                         (WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE));

    // Verify 2D bend cursor template bank builds cleanly with zero handle leaks (without touching user's desktop cursor)
    DWORD gdiBefore = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD usrBefore = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    {
        cat::Canvas2D c48;
        c48.resize(48, 48, nullptr);
        for (int qy = -cat::LaserCursor::QY_HALF; qy <= cat::LaserCursor::QY_HALF; ++qy) {
            for (int qx = -cat::LaserCursor::QX_HALF; qx <= cat::LaserCursor::QX_HALF; ++qx) {
                c48.clear();
                cat::LaserCursor::drawCatnipWand(c48, 0.0, 0.0, 48.0 / 32.0,
                    static_cast<double>(qx) / cat::LaserCursor::QX_HALF,
                    static_cast<double>(qy) / cat::LaserCursor::QY_HALF);
            }
        }
    }
    DWORD gdiAfter = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD usrAfter = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);

    // Verify fullscreen detection (borderless fullscreen -> true, normal window & sprite window -> false)
    bool fsTestOk = !isWindowFullscreen(app.catWin.hwnd());
    {
        WNDCLASSW fc{};
        fc.lpfnWndProc = DefWindowProcW;
        fc.hInstance = hInst;
        fc.lpszClassName = L"CatCursorFsTestWnd";
        ATOM fcAtom = RegisterClassW(&fc);
        if (!fcAtom && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) fsTestOk = false;
        const RECT& m = app.monRect;
        HWND hSmall = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED, fc.lpszClassName, L"",
            WS_OVERLAPPEDWINDOW, m.left + 100, m.top + 100, 400, 300, nullptr, nullptr, hInst, nullptr);
        if (!hSmall) {
            fsTestOk = false; // Explicit failure: window creation must not silently skip this check.
        } else {
            SetLayeredWindowAttributes(hSmall, 0, 0, LWA_ALPHA); // invisible during self-test
            ShowWindow(hSmall, SW_SHOWNOACTIVATE);
            if (isWindowFullscreen(hSmall)) fsTestOk = false;
            DestroyWindow(hSmall);
        }
        HWND hFull = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED, fc.lpszClassName, L"",
            WS_POPUP, m.left, m.top, m.right - m.left, m.bottom - m.top, nullptr, nullptr, hInst, nullptr);
        if (!hFull) {
            fsTestOk = false; // Explicit failure: window creation must not silently skip this check.
        } else {
            SetLayeredWindowAttributes(hFull, 0, 0, LWA_ALPHA); // invisible during self-test so user sees no flash!
            ShowWindow(hFull, SW_SHOWNOACTIVATE);
            if (!isWindowFullscreen(hFull)) fsTestOk = false;
            DestroyWindow(hFull);
        }
    }

    // Verify sharp 180-deg turn & large flick has ZERO single-frame teleport and catches up smoothly
    bool noTeleportOk = true;
    double maxStepDip = 0.0;
    {
        cat::CatController tc(600.0, 400.0, 0.78, false);
        tc.setBounds(2560.0, 1440.0);
        double st = 1000.0;
        // Move right steadily first
        for (int i = 0; i < 15; ++i) {
            st += 16.0;
            tc.pointerMove(600.0 + i * 16.0, 400.0, st);
            tc.update(0.016, st);
        }
        // Sudden 180-degree reversal & large flick 520 DIP to the left
        auto prevOut = tc.update(0.016, st + 16.0);
        st += 16.0;
        tc.pointerMove(320.0, 400.0, st);
        for (int i = 0; i < 45; ++i) {
            st += 16.0;
            auto cur = tc.update(0.016, st);
            double stepD = std::hypot(cur.x - prevOut.x, cur.y - prevOut.y);
            maxStepDip = std::max(maxStepDip, stepD);
            prevOut = cur;
        }
        // Must never teleport (> 60 DIP in one 16ms frame) and must smoothly catch up close to pointer
        if (maxStepDip > 60.0 || prevOut.away > 25.0) noTeleportOk = false;
    }

    // Verify cross-monitor coordinate remapping preserves exact physical desktop coordinates (zero monitor-switch jump)
    bool remapOk = true;
    {
        cat::CatController mc(2500.0, 500.0, 0.78, false);
        mc.setBounds(2560.0, 1440.0);
        auto before = mc.update(0.016, 100.0);
        double oldPhysX = 0.0 + before.x * 1.5;
        double oldPhysY = 0.0 + before.y * 1.5;
        mc.remapMonitor(0.0, 0.0, 1.5, 3840.0, 0.0, 1.0, 1920.0, 1080.0);
        auto after = mc.update(0.0002, 100.2);
        double newPhysX = 3840.0 + after.x * 1.0;
        double newPhysY = 0.0 + after.y * 1.0;
        if (std::hypot(newPhysX - oldPhysX, newPhysY - oldPhysY) > 1.0) remapOk = false;
    }

    // Verify YarnMode suppression + Stretch front-paw push animation for both HideOnFileDrag & Disabled (Issues #5, #6)
    bool yarnModeOk = true;
    {
        if (app.yarnMode != YarnMode::HideOnFileDrag) yarnModeOk = false; // default must be HideOnFileDrag

        auto verifyPushOnly = [&](bool simActiveDrag) {
            if (!app.shouldSuppressYarnDrag(simActiveDrag)) { yarnModeOk = false; return; }
            app.beginFilePush();
            t += 16.0;
            app.renderFrame(t);
            if (app.yarnActive || !app.fileDragging || !app.filePushGrabbed) yarnModeOk = false;
            if (std::strcmp(app.ctrl->update(0.016, t + 16.0).state, "stretch") != 0) yarnModeOk = false;
            app.releaseBallFromInput(center, t + 32.0);
            if (app.fileDragging) yarnModeOk = false;
        };

        // 1) Disabled mode: any drag (sliders/windows/files) suppresses yarn and plays Stretch push pose
        app.yarnMode = YarnMode::Disabled;
        verifyPushOnly(false);

        // 2) HideOnFileDrag mode: real file drag suppresses yarn & plays Stretch; blank desktop drag does NOT suppress yarn!
        app.yarnMode = YarnMode::HideOnFileDrag;
        if (app.shouldSuppressYarnDrag(false)) yarnModeOk = false;
        verifyPushOnly(true);

        // 3) Always mode: does not suppress yarn even during file drag
        app.yarnMode = YarnMode::Always;
        if (app.shouldSuppressYarnDrag(true)) yarnModeOk = false;
    }

    // Verify 3D depth Z-order between catWin and yarnWin (Issue #4)
    bool yarnZOk = true;
    {
        auto isAbove = [](HWND topW, HWND botW) {
            for (HWND cur = GetWindow(topW, GW_HWNDNEXT); cur; cur = GetWindow(cur, GW_HWNDNEXT)) {
                if (cur == botW) return true;
            }
            return false;
        };
        double baseDipX = (center.x - app.monRect.left) / app.dpiScale;
        double baseDipY = (center.y - app.monRect.top) / app.dpiScale;
        app.beginYarn(baseDipX, baseDipY - 80.0);
        app.yarn.x = baseDipX;
        app.yarn.z = (baseDipY - 80.0) / cat::YarnBall::SE;
        app.yarnHeld = false;
        app.yarnReleasedMs = t + 5000.0;
        t += 16.0;
        app.renderFrame(t);
        if (app.yarnZState != 1 || !isAbove(app.catWin.hwnd(), app.yarnWin.hwnd())) yarnZOk = false;

        // Now place yarn clearly below/in front of cat and verify yarn moves above cat
        app.yarn.z = (baseDipY + 120.0) / cat::YarnBall::SE;
        t += 16.0;
        app.renderFrame(t);
        if (app.yarnZState != 2 || !isAbove(app.yarnWin.hwnd(), app.catWin.hwnd())) yarnZOk = false;
        app.cancelYarnImmediately();
    }

    // Verify capture exclusion (WDA_EXCLUDEFROMCAPTURE toggle on both catWin & yarnWin)
    bool captureHideOk = true;
    {
        app.hideFromCapture = true;
        app.applyCaptureVisibility();
        DWORD affCat = 0, affYarn = 0;
        if (!GetWindowDisplayAffinity(app.catWin.hwnd(), &affCat) || affCat != kWdaExcludeFromCapture) captureHideOk = false;
        if (!GetWindowDisplayAffinity(app.yarnWin.hwnd(), &affYarn) || affYarn != kWdaExcludeFromCapture) captureHideOk = false;
        app.hideFromCapture = false;
        app.applyCaptureVisibility();
        if (!GetWindowDisplayAffinity(app.catWin.hwnd(), &affCat) || affCat != kWdaNone) captureHideOk = false;
        if (!GetWindowDisplayAffinity(app.yarnWin.hwnd(), &affYarn) || affYarn != kWdaNone) captureHideOk = false;
    }

    // Verify preferences file (with BOM) + HKCU registry backup persistence (Issue #3) without touching real user prefs
    bool prefsOk = true;
    bool prefsRegSkipped = false;
    const char* prefsRegBackend = "hkcu";
    {
        constexpr wchar_t kTestReg[] = L"Software\\CatCursorSelfTestTmp";
        auto wApp = std::make_unique<App>();
        wApp->coat = cat::CatCoat::Jianzhou;
        wApp->sizeVal = 116;
        wApp->fpsCap = 60;
        wApp->cursorStyle = cat::CursorStyle::CatnipWandStatic;
        wApp->autoPauseFullscreen = false;
        wApp->yarnMode = YarnMode::HideOnFileDrag;
        wApp->hideFromCapture = true;

        std::wstring tmpPref = getExeDir() + L"\\build\\selftest_prefs.txt";
        CreateDirectoryW((getExeDir() + L"\\build").c_str(), nullptr);
        if (!wApp->savePrefsToFile(tmpPref)) prefsOk = false;
        auto rFile = std::make_unique<App>();
        if (!rFile->loadPrefsFromFile(tmpPref) ||
            rFile->coat != wApp->coat || rFile->sizeVal != wApp->sizeVal || rFile->fpsCap != wApp->fpsCap ||
            rFile->cursorStyle != wApp->cursorStyle || rFile->autoPauseFullscreen != wApp->autoPauseFullscreen ||
            rFile->yarnMode != wApp->yarnMode || rFile->hideFromCapture != wApp->hideFromCapture) {
            prefsOk = false;
        }
        DeleteFileW(tmpPref.c_str());

        auto checkReg = [&](HKEY root) {
            if (!wApp->savePrefsToRegistry(kTestReg, root)) return false;
            auto rReg = std::make_unique<App>();
            return rReg->loadPrefsFromRegistry(kTestReg, root) &&
                   rReg->coat == wApp->coat && rReg->sizeVal == wApp->sizeVal && rReg->fpsCap == wApp->fpsCap &&
                   rReg->cursorStyle == wApp->cursorStyle &&
                   rReg->autoPauseFullscreen == wApp->autoPauseFullscreen &&
                   rReg->yarnMode == wApp->yarnMode && rReg->hideFromCapture == wApp->hideFromCapture;
        };

        HKEY probe = nullptr;
        LSTATUS probeSt = RegCreateKeyExW(HKEY_CURRENT_USER, kTestReg, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &probe, nullptr);
        if (probe) RegCloseKey(probe);
        if (probeSt != ERROR_ACCESS_DENIED) {
            if (!checkReg(HKEY_CURRENT_USER)) prefsOk = false;
            RegDeleteKeyW(HKEY_CURRENT_USER, kTestReg);
        } else {
            // Restricted/sandboxed sessions deny real HKCU writes. Verify the same registry code path against a
            // throwaway application hive instead, so no real user registry values are touched.
            std::wstring hivePath = getExeDir() + L"\\build\\selftest_reg.hive";
            DeleteFileW(hivePath.c_str());
            HKEY hive = nullptr;
            LSTATUS ls = RegLoadAppKeyW(hivePath.c_str(), &hive, KEY_ALL_ACCESS, 0, 0);
            if (ls == ERROR_SUCCESS && hive) {
                prefsRegBackend = "appkey_hive";
                if (!checkReg(hive)) prefsOk = false;
                RegCloseKey(hive);
                DeleteFileW(hivePath.c_str());
                for (const wchar_t* suf : {L".LOG1", L".LOG2", L".LOG"}) {
                    DeleteFileW((hivePath + suf).c_str());
                }
            } else {
                if (hive) RegCloseKey(hive);
                DeleteFileW(hivePath.c_str());
                prefsRegBackend = "unavailable";
                prefsRegSkipped = true;
                // Registry persistence was not exercised: never report a skipped check as a pass.
                prefsOk = false;
            }
        }
    }

    // Verify responsive dizzy triggers (both fast circle swirl & relaxed back-and-forth flick) + resize tug (Issue #8)
    bool dizzyOk = true;
    {
        // 1) Fast circular swirl (~2.2 tight circles in 650ms) must trigger SpinFall
        cat::CatController cc(500.0, 400.0, 0.78, false);
        cc.setBounds(2560.0, 1440.0);
        double ct = 2000.0;
        bool gotSpinCircle = false;
        for (int i = 0; i < 42; ++i) {
            ct += 16.0;
            double ang = i * 0.36;
            cc.pointerMove(500.0 + std::cos(ang) * 75.0, 400.0 + std::sin(ang) * 75.0, ct);
            auto out = cc.update(0.016, ct);
            if (std::strcmp(out.state, "spinFall") == 0) { gotSpinCircle = true; break; }
        }
        if (!gotSpinCircle) dizzyOk = false;

        // 2) Fast slightly-curved back-and-forth shake (3.5 cycles in 600ms) must trigger SpinFall
        cat::CatController sc2(500.0, 400.0, 0.78, false);
        sc2.setBounds(2560.0, 1440.0);
        double st2 = 2000.0;
        bool gotSpinShake = false;
        for (int i = 0; i < 40; ++i) {
            st2 += 16.0;
            double ph = i * 0.55;
            sc2.pointerMove(500.0 + std::sin(ph) * 90.0, 400.0 + std::cos(ph * 2.0) * 18.0, st2);
            auto out = sc2.update(0.016, st2);
            if (std::strcmp(out.state, "spinFall") == 0) { gotSpinShake = true; break; }
        }
        if (!gotSpinShake) dizzyOk = false;

        // 3) Window-resize helper tug pose engages and drops cleanly
        if (!sc2.setResizeTug(false)) dizzyOk = false;
        cat::CatController rc(500.0, 400.0, 0.78, false);
        rc.setBounds(2560.0, 1440.0);
        if (!rc.setResizeTug(true)) dizzyOk = false;
        auto rout = rc.update(0.016, 2016.0);
        if (std::strcmp(rout.state, "stretch") != 0 || !rout.pushing) dizzyOk = false;
        rc.setResizeTug(false);
    }

    // Verify v1.1 action coverage: 5 unlocked action groups, Roll 360-deg settle & reversal,
    // LieDown->Sleep smooth crossfade, 0.12s Dash windup, 8-layer rig & graceful fallback
    V11VerifyResult v11Res = runV11OffscreenVerify();
    bool v11ActionsOk = v11Res.ok;

    PROCESS_MEMORY_COUNTERS_EX pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));

    std::ofstream log(getExeDir() + L"\\test.log", std::ios::trunc);
    const bool failed = (!textFadeOk || !app.drawn || visible < 100 || !clickThrough || sleepTier != 2 || !fsTestOk ||
        !noTeleportOk || !remapOk || !yarnModeOk || !yarnZOk || !captureHideOk || !prefsOk ||
        prefsRegSkipped || !dizzyOk || !v11ActionsOk);
    log << (failed ? "status=failed" : "status=ok")
        << " sprite=" << app.catWin.width() << "x" << app.catWin.height()
        << " dpi=" << app.dpiScale
        << " visible_pixels=" << visible
        << " gemini_loaded=" << (loadedSkin ? "true" : "false")
        << " full_v11=" << (app.spriteSkin.completeV11() ? "true" : "false")
        << " text_fade=" << (textFadeOk ? "true" : "false")
        << " click_through=" << (clickThrough ? "true" : "false")
        << " sleep_tier=" << sleepTier
        << " fs_detect=" << (fsTestOk ? "true" : "false")
        << " no_teleport=" << (noTeleportOk ? "true" : "false")
        << " max_step_dip=" << maxStepDip
        << " remap_ok=" << (remapOk ? "true" : "false")
        << " yarn_mode_ok=" << (yarnModeOk ? "true" : "false")
        << " yarn_z_ok=" << (yarnZOk ? "true" : "false")
        << " capture_hide_ok=" << (captureHideOk ? "true" : "false")
        << " prefs_ok=" << (prefsOk ? "true" : "false")
        << " prefs_reg_skipped=" << (prefsRegSkipped ? "true" : "false")
        << " prefs_reg_backend=" << prefsRegBackend
        << " dizzy_ok=" << (dizzyOk ? "true" : "false")
        << " v11_actions_ok=" << (v11ActionsOk ? "true" : "false")
        << " gdi_delta=" << static_cast<long>(gdiAfter - gdiBefore)
        << " user_delta=" << static_cast<long>(usrAfter - usrBefore)
        << " private_kb=" << (pmc.PrivateUsage / 1024)
        << " working_set_kb=" << (pmc.WorkingSetSize / 1024)
        << "\n";

    if (failed) return 3;
    return 0;
}

int runBench(HINSTANCE hInst, int seconds, bool gemini = false) {
    App app;
    app.hInst = hInst;
    app.selfTest = true;

    WNDCLASSW sc{};
    sc.lpfnWndProc = spriteWndProc;
    sc.hInstance = hInst;
    sc.lpszClassName = L"CatCursorSpriteBench";
    RegisterClassW(&sc);

    if (!app.catWin.create(hInst, sc.lpszClassName) || !app.yarnWin.create(hInst, sc.lpszClassName)) return 1;

    POINT center{GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2};
    app.updateMonitorFor(center);

    // Trim once after init
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    double start = nowMs();
    double end = start + seconds * 1000.0;
    std::vector<double> renderTimes;
    renderTimes.reserve(static_cast<size_t>(seconds) * 140);
    int frames = 0;
    double cur = start;

    if (gemini && (!app.spriteSkin.loadFromExeDir(getExeDir()) || !app.spriteSkin.completeV11())) return 5;
    app.coat = gemini ? cat::CatCoat::Gemini : cat::CatCoat::Orange;
    while ((cur = nowMs()) < end) {
        double phase = (cur - start) / 1000.0;
        POINT p{
            center.x + static_cast<LONG>(std::cos(phase * 2.5) * 360.0),
            center.y + static_cast<LONG>(std::sin(phase * 1.9) * 220.0)
        };
        double t0 = nowMs();
        app.pollPointer(p, t0);
        const int cycle = gemini ? frames % 1200 : frames;
        if (gemini && app.ctrl && cycle == 360) app.ctrl->scroll(0,120,t0);
        if (gemini && cycle == 640) app.switchYarnToTextSelect();
        if (gemini && cycle == 700) app.cancelYarnImmediately();
        if (cycle == 60) {
            app.beginYarn((p.x - app.monRect.left) / app.dpiScale, (p.y - app.monRect.top) / app.dpiScale);
        } else if (cycle == 180) {
            app.releaseYarn(t0);
        }
        app.renderFrame(t0);
        double dtRender = nowMs() - t0;
        renderTimes.push_back(dtRender);
        frames++;

        // Pace to 120 Hz
        Sleep(7);
    }

    std::sort(renderTimes.begin(), renderTimes.end());
    double sum = 0;
    for (double v : renderTimes) sum += v;
    double avg = renderTimes.empty() ? 0 : sum / renderTimes.size();
    double p50 = renderTimes.empty() ? 0 : renderTimes[renderTimes.size() / 2];
    double p95 = renderTimes.empty() ? 0 : renderTimes[static_cast<size_t>(renderTimes.size() * 0.95)];
    double mx  = renderTimes.empty() ? 0 : renderTimes.back();

    PROCESS_MEMORY_COUNTERS_EX pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));

    std::ofstream log(getExeDir() + L"\\bench.log", std::ios::trunc);
    log << "frames=" << frames
        << " avg_ms=" << avg
        << " p50_ms=" << p50
        << " p95_ms=" << p95
        << " max_ms=" << mx
        << " private_kb=" << (pmc.PrivateUsage / 1024)
        << " working_set_kb=" << (pmc.WorkingSetSize / 1024)
        << " peak_ws_kb=" << (pmc.PeakWorkingSetSize / 1024)
        << "\n";
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    auto freeArgs = [&]() { if (argv) LocalFree(argv); };

    if (argc >= 2 && wcscmp(argv[1], L"--restore") == 0) {
        freeArgs();
        return cat::LaserCursor::restore() ? 0 : 1;
    }
    if (argc >= 3 && wcscmp(argv[1], L"--guard") == 0) {
        DWORD pid = static_cast<DWORD>(_wtoi(argv[2]));
        freeArgs();
        return runGuard(pid);
    }
    if (argc >= 2 && wcscmp(argv[1], L"--verify-v11") == 0) {
        std::wstring rep = (argc >= 3) ? argv[2] : L"";
        freeArgs();
        return runVerifyV11Cli(rep);
    }
    if (argc >= 2 && wcscmp(argv[1], L"--self-test") == 0) {
        freeArgs();
        return runSelfTest(hInst);
    }
    if (argc >= 3 && wcscmp(argv[1], L"--render-samples") == 0) {
        std::wstring dir = argv[2];
        freeArgs();
        return runRenderSamples(dir);
    }
    if (argc >= 3 && wcscmp(argv[1], L"--render-cursors") == 0) {
        std::wstring outPath = argv[2];
        freeArgs();
        return runRenderCursors(outPath);
    }
    if (argc == 3 && wcscmp(argv[1], L"--export-rig") == 0) {
        std::wstring out = argv[2];
        freeArgs();
        cat::SpriteSkin skin;
        if (!skin.loadFromExeDir(getExeDir()) || !CreateDirectoryW(out.c_str(), nullptr)) return 4;
        return skin.exportRig([&](const wchar_t* name, const uint32_t* data, int w, int h) {
            return savePremulBgraAsPng(out + L"\\" + name,data,w,h,false);
        }) ? 0 : 5;
    }
    if (argc == 3 && wcscmp(argv[1], L"--bench-gemini") == 0) {
        int sec = std::clamp(_wtoi(argv[2]),1,7200);
        freeArgs();
        return runBench(hInst,sec,true);
    }
    if (argc >= 2 && wcscmp(argv[1], L"--bench") == 0) {
        int sec = (argc >= 3) ? std::max(1, _wtoi(argv[2])) : 4;
        freeArgs();
        return runBench(hInst, sec);
    }
    freeArgs();

    // Single-instance mutex
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\CatCursor.Windows");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        return 2;
    }

    App app;
    g_app = &app;
    app.hInst = hInst;
    app.spriteSkin.loadFromExeDir(getExeDir());
    app.loadPrefs();
    app.taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");

    DWORD selfPid = GetCurrentProcessId();
    std::wstring evName = activeEventName(selfPid);
    std::wstring readyName = evName + L".Ready";
    app.activeEvent = CreateEventW(nullptr, TRUE, FALSE, evName.c_str());
    HANDLE hReady = CreateEventW(nullptr, TRUE, FALSE, readyName.c_str());

    // Register window classes
    WNDCLASSW mc{};
    mc.lpfnWndProc = msgWndProc;
    mc.hInstance = hInst;
    mc.lpszClassName = L"CatCursorMsgWnd";
    RegisterClassW(&mc);

    WNDCLASSW sc{};
    sc.lpfnWndProc = spriteWndProc;
    sc.hInstance = hInst;
    sc.lpszClassName = L"CatCursorSpriteWnd";
    RegisterClassW(&sc);

    app.msgHwnd = CreateWindowExW(0, mc.lpszClassName, L"CatCursor", 0, 0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
    if (!app.msgHwnd || !app.catWin.create(hInst, sc.lpszClassName) || !app.yarnWin.create(hInst, sc.lpszClassName)) {
        CloseHandle(hReady);
        CloseHandle(app.activeEvent);
        CloseHandle(mutex);
        return 1;
    }
    app.applyCaptureVisibility();

    // Spawn lightweight crash-recovery guard process
    {
        std::wstring cmd = L"\"" + getExePath() + L"\" --guard " + std::to_wstring(selfPid);
        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            CloseHandle(hReady);
            CloseHandle(app.activeEvent);
            CloseHandle(mutex);
            return 1;
        }
        CloseHandle(pi.hThread);
        app.guardProc = pi.hProcess;
        if (WaitForSingleObject(hReady, 5000) != WAIT_OBJECT_0) {
            TerminateProcess(app.guardProc, 1);
            CloseHandle(app.guardProc);
            CloseHandle(hReady);
            CloseHandle(app.activeEvent);
            CloseHandle(mutex);
            return 1;
        }
        CloseHandle(hReady);
        app.guardWaitThread = CreateThread(nullptr, 0, guardWatcherProc, &app, 0, nullptr);
    }

    app.addTrayIcon();
    SetTimer(app.msgHwnd, IDT_FULLSCREEN_CHECK, 500, nullptr);

    // High-resolution waitable timer (Windows 10 1803+ / Windows 11)
    app.waitTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!app.waitTimer) {
        app.waitTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }

    // Check if already in fullscreen/game at startup before hooking/replacing cursor
    app.autoPaused = app.autoPauseFullscreen ? isFullscreenOrGameActive() : false;
    if (app.autoPaused) {
        app.suspended = true;
        app.updateTrayTip(L"猫猫光标 · 全屏自动静默中");
    } else {
        if (!app.installMouseHook()) {
            app.closing = true;
            KillTimer(app.msgHwnd, IDT_FULLSCREEN_CHECK);
            app.removeTrayIcon();
            TerminateProcess(app.guardProc, 0);
            CloseHandle(app.guardProc);
            CloseHandle(app.activeEvent);
            CloseHandle(mutex);
            return 1;
        }
        POINT pt{};
        GetCursorPos(&pt);
        double tNow = nowMs();
        app.pollPointer(pt, tNow);
        app.renderFrame(tNow);
        app.armNextTimer(tNow);
    }

    // Shed one-time initialization pages
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    // Event-driven high-res message + animation loop
    MSG msg{};
    bool running = true;
    while (running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running) break;

        if (app.suspended) {
            if (GetMessageW(&msg, nullptr, 0, 0) <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }

        DWORD waitRes = MsgWaitForMultipleObjects(1, &app.waitTimer, FALSE, INFINITE, QS_ALLINPUT);
        if (waitRes == WAIT_OBJECT_0) {
            double now = nowMs();
            app.handleMouseEvents(now);
            POINT curPt{};
            GetCursorPos(&curPt);
            app.pollPointer(curPt, now);
            app.renderFrame(now);
            app.armNextTimer(now);
        }
    }

    // Clean teardown & restore cursor
    app.closing = true;
    KillTimer(app.msgHwnd, IDT_FULLSCREEN_CHECK);
    if (app.waitTimer) { CancelWaitableTimer(app.waitTimer); CloseHandle(app.waitTimer); }
    app.uninstallMouseHook();
    app.restoreCursor();
    cat::LaserCursor::cleanupCache();
    app.removeTrayIcon();
    app.yarnWin.destroy();
    app.catWin.destroy();
    if (app.guardWaitThread) { CloseHandle(app.guardWaitThread); }
    if (app.guardProc) { CloseHandle(app.guardProc); }
    if (app.activeEvent) { CloseHandle(app.activeEvent); }
    CloseHandle(mutex);
    g_app = nullptr;
    return 0;
}
