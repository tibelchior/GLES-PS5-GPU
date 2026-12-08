// A frame-time graph on the presenter's overlay hook (glesvk_ps5_set_overlay): the frame rate updated twice a second,
// the minimum and maximum over the graph, 420 frames with the newest at the right.
// The panel is copied onto the finished picture, so it costs no GL state, and its size on screen does not follow the
// resolution you render at.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "font.h"
#include "frame_graph.h"
#include "glesvk_ps5.h"

namespace {

constexpr int kFrames = 420;
constexpr int kPanelW = 436, kPanelH = 140;  // at 1080p
constexpr int kMaxScale = 2;                 // 2160p

constexpr uint32_t rgb(int r, int g, int b) { return uint32_t((r << 16) | (g << 8) | b); }
constexpr uint32_t kRed = rgb(255, 64, 64), kWhite = rgb(255, 255, 255), kLine = rgb(198, 207, 225);

std::atomic<bool> g_on{false};
float g_ms[kFrames];
int g_head = 0, g_count = 0, g_frames = 0;  // head: the next slot, the newest value is at head-1
std::chrono::steady_clock::time_point g_last{}, g_sampled{};
std::string g_fps = "0.0";
uint32_t g_pixels[kPanelW * kMaxScale * kPanelH * kMaxScale];

struct Canvas {
    int w, h, scale;
    // coordinates are those of the 1080p panel
    void fill(int x, int y, int fw, int fh, uint32_t color) const {
        const int x0 = std::max(0, x * scale), y0 = std::max(0, y * scale);
        const int x1 = std::min(w, (x + fw) * scale), y1 = std::min(h, (y + fh) * scale);
        for (int row = y0; row < y1; ++row) std::fill(g_pixels + row * w + x0, g_pixels + row * w + std::max(x0, x1), color);
    }
    // `size` is the text height, `y` the baseline; the 5x8 font is drawn at size/8 per font pixel
    void text(int x, int y, const char* s, int size, uint32_t color) const {
        const float px = float(size * scale) / 8.0F;
        float cx = float(x * scale);
        const float top = float(y - size * 4 / 5) * float(scale);
        for (; *s; ++s, cx += 6 * px) {
            const uint8_t* glyph = kFont[(unsigned char)*s < 128 ? (unsigned char)*s : '?'];
            for (int row = 0; row < 8; ++row)
                for (int col = 0; col < 5; ++col) {
                    if (!(glyph[row] & (0x10 >> col))) continue;
                    const int x0 = int(cx + col * px), y0 = int(top + row * px);
                    const int x1 = std::min(w, int(cx + (col + 1) * px)), y1 = std::min(h, int(top + (row + 1) * px));
                    for (int yy = std::max(0, y0); yy < y1; ++yy)
                        for (int xx = std::max(0, x0); xx < x1; ++xx) g_pixels[yy * w + xx] = color;
                }
        }
    }
};

// called by the presenter once for every finished frame
const uint32_t* panel(int display_w, int display_h, int* x, int* y, int* w, int* h) {
    const auto now = std::chrono::steady_clock::now();
    if (g_last.time_since_epoch().count()) {
        g_ms[g_head] = std::min(std::chrono::duration<float, std::milli>(now - g_last).count(), 500.0F);
        g_head = (g_head + 1) % kFrames;
        g_count = std::min(g_count + 1, kFrames);
        ++g_frames;
        const auto since = std::chrono::duration_cast<std::chrono::microseconds>(now - g_sampled).count();
        if (since >= 500000) {
            const long long fps = 10000000LL * g_frames / since;
            g_fps = std::to_string(fps / 10) + "." + std::to_string(fps % 10);
            g_frames = 0;
            g_sampled = now;
        }
    } else {
        g_sampled = now;
    }
    g_last = now;
    if (!g_on || g_count < 2) return nullptr;

    const int scale = std::clamp(display_h / 1080, 1, kMaxScale);
    const Canvas c{kPanelW * scale, kPanelH * scale, scale};
    if (c.w > display_w || c.h > display_h) return nullptr;
    c.fill(0, 0, kPanelW, kPanelH, rgb(0, 0, 0));
    c.text(8, 20, "FPS:", 16, kRed);
    c.text(68, 20, g_fps.c_str(), 16, kWhite);

    float sum = 0, mn = 1e9F, mx = 0;
    for (int i = 0; i < g_count; ++i) {
        sum += g_ms[i];
        mn = std::min(mn, g_ms[i]);
        mx = std::max(mx, g_ms[i]);
    }
    const float ms_max = std::min(std::max({mx, sum / float(g_count) * 2.0F, 20.0F}), 200.0F);
    char text[32];
    std::snprintf(text, sizeof text, "%.1f ms", mn);
    c.text(12, 44, "min:", 12, kRed);
    c.text(60, 44, text, 12, kWhite);
    std::snprintf(text, sizeof text, "%.1f ms", mx);
    c.text(162, 44, "max:", 12, kRed);
    c.text(210, 44, text, 12, kWhite);

    constexpr int gx = 8, gy = 52, gh = 80;
    const auto at = [](int column) {  // column 0 = the oldest, on the left
        const int back = kFrames - 1 - column;
        return back >= g_count ? -1.0F : g_ms[(g_head - 1 - back + 2 * kFrames) % kFrames];
    };
    for (int col = 0; col < kFrames; ++col) {
        const float a = at(col), b = col + 1 < kFrames ? at(col + 1) : a;
        if (a < 0 || b < 0) continue;
        const int ya = gh - 1 - int(std::min(a / ms_max, 1.0F) * (gh - 1));
        const int yb = gh - 1 - int(std::min(b / ms_max, 1.0F) * (gh - 1));
        c.fill(gx + col, gy + std::min(ya, yb), 1, std::abs(ya - yb) + 1, kLine);
    }
    // at the left edge in the middle: a game's own information is usually at the top and the bottom
    *x = 0;
    *y = (display_h - c.h) / 2;
    *w = c.w;
    *h = c.h;
    return g_pixels;
}

}  // namespace

void frame_graph_init() { glesvk_ps5_set_overlay(panel); }
void frame_graph_toggle() { g_on = !g_on; }
