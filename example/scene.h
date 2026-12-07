// A small GL ES 3.0 scene: no Vulkan here, only gl* calls.
#pragma once

// Where the camera is and where the cube is.
struct View {
    float yaw = 0.0f, pitch = 0.0f, distance = 5.0f;   // camera around the origin, in radians and units
    float x = 0.0f, y = 0.0f;                          // the cube
    float spin = 0.0f;                                 // the cube's own rotation, in seconds of spinning
};

bool scene_init();                                          // false if a shader or the render target failed
void scene_draw(int width, int height, const View &view);   // into framebuffer 0
