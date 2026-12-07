# PS5 and Vulkan

Everything here relies on mihawk-99's [PS5_Vulkan](https://github.com/mihawk-99/PS5_Vulkan) (Mesa's RADV built
for the console), with its payload SDK and Mesa forks, at the commits in `tools/pins.env`.

## No loader
RADV is linked into the title. There is no `libvulkan` to `dlopen`:
- every function comes from `vk_icdGetInstanceProcAddr`;
- `src/vk_trampolines.cpp` defines the `vk*` functions the layer calls and forwards them there
  (regenerate with `tools/gen_vk_trampolines.py` if you call a new one);
- the presenter also defines `vkGetInstanceProcAddr` and forwards it.

## Display
`VK_KHR_surface` + `VK_KHR_display`: take the one display, list its modes, create a display plane surface, then an
ordinary swapchain in FIFO mode. Ask for the displays before creating the device.

## Order and threads
- Open the display first thing in the program.
- Dismiss the splash (`sceSystemServiceHideSplashScreen`) after the first frame is on screen.
- The console allows one Vulkan instance with display access: the presenter shares the layer's device.
- The thread that draws also compiles shaders and pipelines. Give it a large stack (16 MB here).

## Linking a title (`tools/container/example.sh`)
- The link line comes from PS5_Vulkan's `tools/radv-link.sh`, plus the two AGC stub libraries.
- A function that no loaded module exports links fine against the SDK's stubs and is **null at run time**. The
  script compares undefined symbols with what modules export and fails the build. `ps5/ps5_title_compat.c`
  supplies the missing POSIX functions.
- The console's ELF loader rejects some relocation types, for example a data pointer to an imported function.
  `ps5/ps5_link_compat.c` shows the `--wrap` fix for `fread`/`ftell`.
- The converter refuses a title that exports symbols, such as your `gl*` functions. Put the library in a static
  archive and link with `--exclude-libs=ALL`.
- A contended `pthread_mutex` costs a few microseconds per lock; the compat file spins briefly before sleeping.
- `getcwd` crashed in our titles; wrap it if your program calls it (the example does not).

## Running
- The title folder is mounted at `/app0`.
- Do not return from `main`: that shows an error screen. Call `sceSystemServiceLoadExec("exit", nullptr)`.
- There is no console output to watch, so reopen `stderr` onto a file first thing and log what you did.
