# How GL is mapped to Vulkan

## Why a thin layer
The console has no OpenGL, but mihawk-99's PS5_Vulkan brings Mesa's RADV. A program that already draws with GL ES 3.0
keeps its renderer unchanged; `src/` provides the `gl*` symbols it links against.

## Coordinates
GL's conventions are kept all the way through, so shaders and render targets need no per-case fixes:
- images keep GL's row order (row 0 is the bottom); nothing is flipped until the picture is presented;
- GL's counter-clockwise front face is therefore Vulkan's clockwise;
- clip depth is remapped to Vulkan's range, `(z + w) / 2`, appended to the vertex shader.

## Shaders
GL has loose uniforms, varyings matched by name and attribute slots set from the API. Vulkan GLSL has none of these,
so at link time `glesvk_xlate.cpp` rewrites both stages together and compiles them with glslang:
- loose uniforms go into one std140 block at set 0, binding 0; uniform blocks and samplers follow;
- varyings get locations by name; vertex inputs get the `glBindAttribLocation` slots.

glslang is linked into the title.

## Objects and frames
- Three command buffers in flight, each with a fence, a uniform ring and descriptor pools.
- Buffers are sub-allocated from persistently mapped memory. Writing to one the GPU still uses gives it new storage
  (copy on write), which is what GL drivers do for "orphaned" buffers.
- Textures are uploaded in the command stream. Objects are destroyed only once the GPU has passed them.
- Render passes and framebuffers are cached; pipelines are cached by a key of everything GL state can change.
- Per draw: pipeline and descriptor lookups are memoised, and vertex buffers are bound only when they change.

## Presenting
`glesvk_SwapBuffers` hands over framebuffer 0 either as pixels (`glesvk_SetPresentCallback`, slow, for tests) or as a
`VkImage` (`glesvk_SetPresentImageCallback`). On the PS5, `ps5_present.cpp` blits that image to the swapchain, flipped,
without reading it back.

An overlay (`glesvk_ps5_set_overlay`) is a block of pixels the presenter copies onto the swapchain image after that
blit, at the display's resolution. It is opaque, and appears once frames are presented from the image (from the second
frame on).
