# Method and pitfalls

From porting a large 2004 first-person shooter, whose GL ES renderer runs on this layer at mostly 60 fps at 1440p, and
a 1999 radio-controlled car racer, which holds 60 fps at 2160p on it.

## Method
- **Make it right on the desktop first.** The same code runs on Mesa's software Vulkan (`./build.sh host`). Turn on
  the validation layers (`VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`); fix what they report before the console.
- **Collect your program's real shaders** early and run them all through the translator.
- **List the GL calls your renderer makes** and implement those, not the whole API.
- **Log first.** With `GLESVK_STATS=1` the layer says every 300 frames whether the CPU waited for the GPU, how long it
  spent in the layer, how many draws there were and how many pipelines were built.

## Functions looked up at run time
The second game fetches every GL function by name. A function the layer lacks is then a null pointer: nothing fails at
build time or at start. Ours played menus and races, then crashed on the first track with water, where one effect
needed `glUniform1fv`.
- **Compare before you ship**: the names your program loads *and calls* against the layer's symbols
  (`llvm-nm --defined-only libglesvk.a`). Include the paths behind video options and special effects.
- With only a binary, find the loader's function table in the disassembly and which entries are called. That also
  turned up `glFinish`, `glGenerateMipmap` and `glTexParameterf`.
- **Reading the crash**: `pc=0` means a call through a null pointer. A frame-pointer walk starts with the return
  address of the function that made the bad call, so the bad call is in the function *called* just before that address,
  not in the one it points into.

## What a program asks before it draws
- A loader or engine reads `GL_MAJOR_VERSION`, `GL_NUM_EXTENSIONS`, `glGetStringi` and the `GL_MAX_*` limits. Answering
  0 switches features off or stops the program, without a GL error.
- A GL ES 2.0 style renderer expects a depth buffer on framebuffer 0, `glTexImage2D` and `glFrontFace`.

## Resolutions
- Open the display at its largest mode (`glesvk_ps5_open(2160)`) and change only the framebuffer's size
  (`glesvk_SetWindowSize`, also in mid-game): the presenter scales it, keeping the aspect.
- Draw statistics and the like with `glesvk_ps5_set_overlay`, not with GL: no state to save and restore, and the size
  on screen stays the same at every resolution (`example/frame_graph.cpp`).

## Performance
- **A pipeline cache write froze the game.** Saving about 1.4 MB took about 90 ms on the console. Every one of 23
  long frames in one log came right after a save. It is written on its own thread now.
- **Never read the frame back to the CPU** to show it. Blit the image on the GPU.
- **The CPU is the limit, not the GPU.** In that game the GPU never fell behind; frame time followed the number of
  draw calls (900-1700 draws: 35-45 fps), all on one thread. Fewer draws help, a lower resolution does not.
- **Look at your own renderer's work too.** The worst stalls (100-200 ms) were not in the layer: the game traced
  many rays per new object and kept the results in a cache that was far too small.
- **Timing every call costs time.** Remove fine-grained timers once you have your answer.

## SDL and stand-ins
- SDL built without haptics fails `SDL_InitSubSystem` as a whole when `SDL_INIT_HAPTIC` is among the flags; a game
  asking for pad and force feedback together may simply quit. Retry without that flag.
- A title cannot load libraries by name. If you answer `dlopen` yourself for a library you linked in, `dlerror` must
  return null after success: programs call it and take any message as failure.

## Console behaviour
- Open the display first: video output was refused (`0x80290001`) when the program had already started other things.
- `std::filesystem::copy_file` fails; copy files by hand.
- A signal-based sampling profiler crashed the console. Use timers.
- Sockets: `fcntl(O_NONBLOCK)` fails; `setsockopt(SOL_SOCKET, 0x1200)` (`SO_NBIO`) works.
- Name lookup: PS5_Vulkan's link recipe binds `getaddrinfo` to a version that refuses every lookup. A program that
  needs DNS has to bind its own (the console's `sceNetResolver` functions work).
