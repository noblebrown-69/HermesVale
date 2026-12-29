// Passive screen capture of the top band of the WoW client for the pixel bridge.
#include "pixel_bridge.hpp"

#include <algorithm>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace hv {

#if !defined(_WIN32)
namespace {
using XDisplay = void;
using XWindow = unsigned long;
struct XImageMin {
    int width, height;
    int xoffset;
    int format;
    char* data;
    int byte_order;
    int bitmap_unit;
    int bitmap_bit_order;
    int bitmap_pad;
    int depth;
    int bytes_per_line;
    int bits_per_pixel;
    unsigned long red_mask, green_mask, blue_mask;
};
struct CapApi {
    void* lib = nullptr;
    XDisplay* (*OpenDisplay)(const char*) = nullptr;
    int (*CloseDisplay)(XDisplay*) = nullptr;
    XWindow (*DefaultRootWindow)(XDisplay*) = nullptr;
    int (*TranslateCoordinates)(XDisplay*, XWindow, XWindow, int, int, int*, int*, XWindow*) = nullptr;
    XImageMin* (*GetImage)(XDisplay*, XWindow, int, int, unsigned int, unsigned int, unsigned long, int) = nullptr;
    unsigned long (*GetPixel)(XImageMin*, int, int) = nullptr;
    int (*DestroyImage)(XImageMin*) = nullptr;
    int (*(*SetErrorHandler)(int (*)(XDisplay*, void*)))(XDisplay*, void*) = nullptr;
    bool ok = false;
};
int ignoreErr(XDisplay*, void*) { return 0; }
template <typename T> void sym(void* lib, const char* n, T& out) { out = reinterpret_cast<T>(dlsym(lib, n)); }
const CapApi& capApi() {
    static CapApi a = [] {
        CapApi c;
        c.lib = dlopen("libX11.so.6", RTLD_LAZY);
        if (!c.lib) return c;
        sym(c.lib, "XOpenDisplay", c.OpenDisplay);
        sym(c.lib, "XCloseDisplay", c.CloseDisplay);
        sym(c.lib, "XDefaultRootWindow", c.DefaultRootWindow);
        sym(c.lib, "XTranslateCoordinates", c.TranslateCoordinates);
        sym(c.lib, "XGetImage", c.GetImage);
        sym(c.lib, "XGetPixel", c.GetPixel);
        sym(c.lib, "XDestroyImage", c.DestroyImage);
        sym(c.lib, "XSetErrorHandler", c.SetErrorHandler);
        c.ok = c.OpenDisplay && c.CloseDisplay && c.DefaultRootWindow && c.TranslateCoordinates &&
               c.GetImage && c.GetPixel && c.DestroyImage;
        return c;
    }();
    return a;
}
int shiftOf(unsigned long mask) {
    int s = 0;
    if (!mask) return 0;
    while ((mask & 1) == 0) { mask >>= 1; ++s; }
    return s;
}
int bitsOf(unsigned long mask) {
    int n = 0;
    mask >>= shiftOf(mask);
    while (mask & 1) { ++n; mask >>= 1; }
    return n;
}
std::uint8_t chan(unsigned long pixel, unsigned long mask) {
    if (!mask) return 0;
    const int bits = bitsOf(mask);
    const unsigned long v = (pixel & mask) >> shiftOf(mask);
    const unsigned long maxv = (1UL << bits) - 1;
    return static_cast<std::uint8_t>(maxv ? (v * 255 + maxv / 2) / maxv : 0);
}
}  // namespace
#endif

// client is the WoW client rect in screen coordinates (from queryWowWindow).
// Reads the top bandHeight rows. Read-only: never sends input.
bool captureWowTopBand(const ScreenRect& client, int bandHeight, RgbImage& out) {
    out = {};
    if (!client.valid() || bandHeight <= 0) return false;
    const int h = std::min(bandHeight, client.h);
#if defined(_WIN32)
    POINT pt{client.x, client.y};
    HWND hwnd = WindowFromPoint(pt);
    if (!hwnd) return false;
    HDC src = GetDC(hwnd);
    if (!src) return false;
    POINT origin{0, 0};
    ClientToScreen(hwnd, &origin);
    const int ox = client.x - origin.x;
    const int oy = client.y - origin.y;
    HDC mem = CreateCompatibleDC(src);
    HBITMAP bmp = CreateCompatibleBitmap(src, client.w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    const BOOL copied = BitBlt(mem, 0, 0, client.w, h, src, ox, oy, SRCCOPY);
    bool ok = false;
    if (copied) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = client.w;
        bi.bmiHeader.biHeight = -h;  // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        std::vector<std::uint8_t> buf(static_cast<std::size_t>(client.w) * h * 4);
        if (GetDIBits(mem, bmp, 0, h, buf.data(), &bi, DIB_RGB_COLORS)) {
            out.w = client.w;
            out.h = h;
            out.rgb.resize(static_cast<std::size_t>(client.w) * h * 3);
            for (std::size_t i = 0, n = static_cast<std::size_t>(client.w) * h; i < n; ++i) {
                out.rgb[i * 3] = buf[i * 4 + 2];
                out.rgb[i * 3 + 1] = buf[i * 4 + 1];
                out.rgb[i * 3 + 2] = buf[i * 4];
            }
            ok = true;
        }
    }
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(hwnd, src);
    return ok;
#else
    const CapApi& x = capApi();
    if (!x.ok) return false;
    XDisplay* dpy = x.OpenDisplay(nullptr);
    if (!dpy) return false;
    auto* prev = x.SetErrorHandler ? x.SetErrorHandler(ignoreErr) : nullptr;
    const XWindow root = x.DefaultRootWindow(dpy);
    // Root coordinates of the client rect -> root image coordinates.
    int rx = client.x, ry = client.y;
    XImageMin* img = x.GetImage(dpy, root, rx, ry, static_cast<unsigned int>(client.w),
                                static_cast<unsigned int>(h), ~0UL, 2 /*ZPixmap*/);
    bool ok = false;
    if (img && img->data) {
        out.w = img->width;
        out.h = img->height;
        out.rgb.resize(static_cast<std::size_t>(out.w) * out.h * 3);
        for (int y = 0; y < out.h; ++y) {
            for (int xx = 0; xx < out.w; ++xx) {
                const unsigned long p = x.GetPixel(img, xx, y);
                const std::size_t i = (static_cast<std::size_t>(y) * out.w + xx) * 3;
                out.rgb[i] = chan(p, img->red_mask);
                out.rgb[i + 1] = chan(p, img->green_mask);
                out.rgb[i + 2] = chan(p, img->blue_mask);
            }
        }
        ok = true;
    }
    if (img) x.DestroyImage(img);
    if (x.SetErrorHandler && prev) x.SetErrorHandler(prev);
    x.CloseDisplay(dpy);
    return ok;
#endif
}

}  // namespace hv
