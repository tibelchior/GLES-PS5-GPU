# Method and pitfalls

From porting a large 2004 first-person shooter, whose GL ES renderer runs on this layer at mostly 60 fps at 1440p.

## Method
- **Make it right on the desktop first.** The same code runs on Mesa's software Vulkan (`./build.sh host`). Turn on
  the validation layers (`VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`); fix what they report before the console.
- **Collect your program's real shaders** early and run them all through the translator.
- **List the GL calls your renderer makes** and implement those, not the whole API.
- **Log first.** With `GLESVK_STATS=1` the layer says every 300 frames whether the CPU waited for the GPU, how long it
  spent in the layer, how many draws there were and how many pipelines were built.

## Performance
- **A pipeline cache write froze the game.** Saving about 1.4 MB took about 90 ms on the console. Every one of 23
  long frames in one log came right after a save. It is written on its own thread now.
- **Never read the frame back to the CPU** to show it. Blit the image on the GPU.
- **The CPU is the limit, not the GPU.** In that game the GPU never fell behind; frame time followed the number of
  draw calls (900-1700 draws: 35-45 fps), all on one thread. Fewer draws help, a lower resolution does not.
- **Look at your own renderer's work too.** The worst stalls (100-200 ms) were not in the layer: the game traced
  many rays per new object and kept the results in a cache that was far too small.
- **Timing every call costs time.** Remove fine-grained timers once you have your answer.

## Console behaviour
- Open the display first: video output was refused (`0x80290001`) when the program had already started other things.
- `std::filesystem::copy_file` fails; copy files by hand.
- A signal-based sampling profiler crashed the console. Use timers.
- Sockets: `fcntl(O_NONBLOCK)` fails; `setsockopt(SOL_SOCKET, 0x1200)` (`SO_NBIO`) works.
- Name lookup: PS5_Vulkan's link recipe binds `getaddrinfo` to a version that refuses every lookup. A program that
  needs DNS has to bind its own (the console's `sceNetResolver` functions work).
