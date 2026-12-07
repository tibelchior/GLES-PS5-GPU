// The text panel: what the controller reports, the controls and the frame rate. GL ES only, like the scene.
#pragma once
#include <cstdint>

#include "ps5_pad.h"

bool panel_init();
// Draws over framebuffer 0. seen: every button bit pressed since the start. fps below 0: not measured yet.
void panel_draw(int width, int height, const ps5pad::State &pad, uint32_t seen, int fps);
