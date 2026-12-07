// Desktop self-test: draws the scene on whatever Vulkan device there is (lavapipe will do), checks a few pixels
// and writes scene.ppm.
#include <GLES3/gl3.h>

#include <cstdint>
#include <cstdio>
#include <vector>

#include "glesvk.h"
#include "panel.h"
#include "scene.h"

namespace {
constexpr int kW = 1280, kH = 720;
std::vector<uint8_t> frame;   // RGBA, top row first

void present(const void *rgba, int w, int h, int stride, void *) {
    frame.resize(size_t(w) * h * 4);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w * 4; ++x) frame[size_t(y) * w * 4 + x] = static_cast<const uint8_t *>(rgba)[size_t(y) * stride + x];
}

int failures = 0;
void expect(const char *what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}
}  // namespace

int main() {
    if (!glesvk_Init()) return 1;
    glesvk_SetPresentCallback(present, nullptr);
    glesvk_SetWindowSize(kW, kH);
    std::printf("%s | %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    if (!scene_init() || !panel_init()) return 2;
    ps5pad::State pad;   // a made-up controller state, so the panel is drawn with something in it
    pad.connected = true;
    pad.buttons = ps5pad::CROSS | ps5pad::UP;
    pad.left_x = 0.42f;
    pad.left_y = -1.0f;
    pad.r2 = 0.75f;
    View view;
    view.spin = 0.9f;
    View moved = view;
    moved.x = 3.0f;
    scene_draw(kW, kH, moved);
    glesvk_SwapBuffers();
    const bool left_the_middle = frame.size() == size_t(kW) * kH * 4 && frame[(size_t(kH / 2) * kW + kW / 2) * 4] == 20;
    for (int i = 0; i < 5; ++i) {   // more frames than there are command buffers in flight
        scene_draw(kW, kH, view);
        panel_draw(kW, kH, pad, pad.buttons | ps5pad::L1, 60);
        glesvk_SwapBuffers();
    }
    auto at = [](int x, int y) { return &frame[(size_t(y) * kW + x) * 4]; };
    auto is = [](const uint8_t *p, int r, int g, int b) {
        auto near = [](int a, int e) { return a >= e - 3 && a <= e + 3; };
        return near(p[0], r) && near(p[1], g) && near(p[2], b);
    };
    expect("a frame arrived", frame.size() == size_t(kW) * kH * 4);
    if (frame.empty()) return 1;
    expect("background is the clear colour", is(at(kW - 10, kH - 10), 20, 26, 41));
    expect("a moved cube leaves the middle", left_the_middle);
    expect("the cube covers the middle", !is(at(kW / 2, kH / 2), 20, 26, 41));
    const uint8_t *inset = at(kW - 30, 30);   // render target's clear colour, blended at 0.9
    expect("the render target shows top right", is(inset, 105, 26, 27));
    int white = 0;
    for (int y = 28; y < 44; ++y)
        for (int x = 40; x < 240; ++x) white += at(x, y)[0] > 200;
    expect("the panel's text is drawn", white > 100);
    expect("no GL error", glGetError() == GL_NO_ERROR);
    if (FILE *f = std::fopen("scene.ppm", "wb")) {
        std::fprintf(f, "P6\n%d %d\n255\n", kW, kH);
        for (size_t i = 0; i < frame.size(); i += 4) std::fwrite(&frame[i], 1, 3, f);
        std::fclose(f);
    }
    std::printf("%s\n", failures ? "self-test FAILED" : "self-test passed");
    return failures != 0;
}
