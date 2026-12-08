// Console test: the scene, moved with the controller, until Options is held for a second.
//   left stick   move the cube            right stick  turn and raise the camera
//   R2 / L2      zoom in / out            Cross        pause the spin        Triangle  reset
//   L3 + R3      frame-time graph
// Log: /app0/example.log, or /data/gles-gpu-example.log if the title folder cannot be written.
#include <GLES3/gl3.h>
#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "frame_graph.h"
#include "glesvk.h"
#include "glesvk_ps5.h"
#include "panel.h"
#include "ps5_pad.h"
#include "scene.h"

extern "C" int sceSystemServiceLoadExec(const char *path, char *const argv[]);

namespace {
constexpr int kW = 1920, kH = 1080;

void *run(void *) {
    if (!glesvk_ps5_open(0)) {
        std::fputs("no display\n", stderr);
        return nullptr;
    }
    frame_graph_init();
    glesvk_SetWindowSize(kW, kH);
    std::fprintf(stderr, "%s | %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    if (!scene_init() || !panel_init()) return nullptr;
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    auto last = start;
    View view;
    bool spinning = true;
    uint32_t held = 0;
    float options = 0.0f;   // seconds Options has been held
    int frames = 0, fps = -1, window_frames = 0, seconds = 0;
    float window = 0.0f, largest_left = 0.0f, largest_right = 0.0f, largest_l2 = 0.0f, largest_r2 = 0.0f;
    uint32_t seen = 0;
    while (options < 1.0f) {
        const auto now = Clock::now();
        const float elapsed = std::chrono::duration<float>(now - last).count();
        const float dt = std::min(elapsed, 0.1f);
        window += elapsed;
        if (window >= 0.5f) {
            fps = int(window_frames / window + 0.5f);
            window = 0.0f;
            window_frames = 0;
        }
        const int second = int(std::chrono::duration<float>(now - start).count());
        if (second >= seconds + 10) {
            seconds = second;
            std::fprintf(stderr, "%d s, %d fps\n", seconds, fps);
        }
        last = now;
        const ps5pad::State pad = ps5pad::read();
        const uint32_t pressed = pad.buttons & ~held;
        held = pad.buttons;
        seen |= pad.buttons;
        largest_left = std::max({largest_left, std::abs(pad.left_x), std::abs(pad.left_y)});
        largest_right = std::max({largest_right, std::abs(pad.right_x), std::abs(pad.right_y)});
        largest_l2 = std::max(largest_l2, pad.l2);
        largest_r2 = std::max(largest_r2, pad.r2);
        options = pad.buttons & ps5pad::OPTIONS ? options + dt : 0.0f;
        if (pressed & ps5pad::CROSS) spinning = !spinning;
        if (pressed & ps5pad::TRIANGLE) view = View{};
        constexpr uint32_t sticks = ps5pad::L3 | ps5pad::R3;
        if ((pad.buttons & sticks) == sticks && (pressed & sticks)) frame_graph_toggle();
        view.x = std::clamp(view.x + pad.left_x * 3.0f * dt, -3.0f, 3.0f);
        view.y = std::clamp(view.y - pad.left_y * 3.0f * dt, -2.0f, 2.0f);
        view.yaw += pad.right_x * 2.0f * dt;
        view.pitch = std::clamp(view.pitch - pad.right_y * 1.5f * dt, -1.4f, 1.4f);
        view.distance = std::clamp(view.distance + (pad.l2 - pad.r2) * 4.0f * dt, 3.0f, 12.0f);
        if (spinning) view.spin += dt;
        scene_draw(kW, kH, view);
        panel_draw(kW, kH, pad, seen, fps);
        glesvk_SwapBuffers();
        ++frames;
        ++window_frames;
    }
    std::fprintf(stderr, "buttons seen: 0x%x; largest: left %.2f, right %.2f, L2 %.2f, R2 %.2f\n", seen, largest_left, largest_right,
                 largest_l2, largest_r2);
    std::fprintf(stderr, "done: %d frames in %.1f s, GL error %x\n", frames, std::chrono::duration<float>(last - start).count(), glGetError());
    return nullptr;
}
}  // namespace

int main() {
    if (!std::freopen("/app0/example.log", "w", stderr)) std::freopen("/data/gles-gpu-example.log", "w", stderr);
    setvbuf(stderr, nullptr, _IOLBF, 0);
    setenv("GLESVK_STATS", "1", 1);
    setenv("GLESVK_PIPELINE_CACHE", "/app0/pipeline.cache", 1);
    // shaders are compiled on this thread, inside glslang and the driver: give it a roomy stack
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 16u << 20);
    pthread_t thread;
    if (pthread_create(&thread, &attr, run, nullptr) == 0) pthread_join(thread, nullptr);
    std::fflush(nullptr);
    usleep(500 * 1000);
    sceSystemServiceLoadExec("exit", nullptr);   // returning from main would show an error screen
    usleep(1500 * 1000);
    _exit(0);
}
