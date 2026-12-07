// PS5 presenter for glesvk: puts the default framebuffer on the console's display (VK_KHR_display).
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

// Opens Vulkan and the display and installs the present callbacks. Call it first thing in main, before other
// system libraries are started. mode_height picks the display mode (1080, 1440, 2160); 0 = the smallest mode
// that holds your frame. The splash screen is dismissed after the first frame. Returns 0 on failure.
int glesvk_ps5_open(int mode_height);

#ifdef __cplusplus
}
#endif
