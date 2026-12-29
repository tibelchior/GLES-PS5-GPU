# OpenGL ES on the PS5 GPU

A thin layer that lets a program written for OpenGL ES 3.0 draw on the PS5, through Vulkan (Mesa's RADV). It comes
with a PS5 presenter, a demo scene and notes on what was learned. It came out of porting a 2004 first-person shooter,
which runs on it at mostly 60 fps at 1440p, and grew with a 1999 car racer, which holds 60 fps at 2160p.

It is **not a full OpenGL ES driver**: it implements what those renderers needed, about 128 functions
([the list](docs/functions.md)). Desktop OpenGL is not covered. It contains no game code or data.

![The example scene](docs/example-scene.png)
*From the desktop self-test: the controller values and frame rate in the panel are made up there.*

## What is here
| Path | Contents |
|---|---|
| `include/glesvk.h` | setup, window size, swapping, presentation; the `gl*` functions come from `<GLES3/gl3.h>` |
| `src/glesvk_core.cpp`, `src/glesvk_gl.cpp` | the Vulkan device and the GL entry points |
| `src/glesvk_xlate.cpp` | GLSL ES 3.00 to SPIR-V at run time (glslang) |
| `include/glesvk_ps5.h`, `src/ps5_present.cpp` | shows the frame on the PS5's display, with an optional overlay on top |
| `include/ps5_pad.h`, `src/ps5_pad.cpp` | reads the controller (optional) |
| `include/glesvk_sdl.h` | optional: redirects SDL3's `SDL_GL_*` context calls |
| `example/` | one scene, a text panel and a frame-time graph; a desktop self-test and a PS5 title |
| `ps5/`, `tools/`, `docker/` | what it takes to link and sign a title |
| `art/` | the title's icon and background, drawn by `tools/make_art.py` |
| `docs/` | [how it works](docs/design.md), [functions](docs/functions.md), [PS5 and Vulkan](docs/ps5-vulkan.md), [method and pitfalls](docs/pitfalls.md) |

## Try it
Everything builds in Docker.

    ./build.sh host        # self-test on a software GPU, writes build/scene.ppm

    ./build.sh toolchain   # once, 1 to 2 hours
    ./build.sh ps5         # dist/PPSA99804: copy to /data/homebrew/PPSA99804

The title shows the scene, what the controller reports and the frame rate, and runs until you close it. Its log is `example.log` in the title folder.

| Control | Does |
|---|---|
| Left stick | move the cube |
| Right stick | turn and raise the camera |
| R2 / L2 | zoom in / out |
| Cross | pause or resume the spin |
| Triangle | reset |
| L3 + R3 | frame-time graph |
| Hold Options 1 s | close the title cleanly |

## Using it in your project
    glesvk_ps5_open(0);                  // first thing: display and device (0 = pick the mode, 2160 = 4K)
    glesvk_SetWindowSize(1920, 1080);    // framebuffer 0
    ... your usual gl* calls ...
    glesvk_SwapBuffers();                // instead of eglSwapBuffers / SDL_GL_SwapWindow

Linked `gl*` calls are for one thread; `glesvk_GetProcAddress` hands out locked ones for programs that draw from
several (see `include/glesvk.h`). Link your objects with the library as a static archive (see `tools/container/example.sh`).

| Environment variable | Effect |
|---|---|
| `GLESVK_PIPELINE_CACHE=<file>` | keep compiled pipelines between runs (saved after 8 or more new ones) |
| `GLESVK_STATS=1` | timing summary every 300 frames |
| `GLESVK_LOG=1` | more messages, including unsupported formats |

## Status
- Self-test on lavapipe: passes (pixel checks).
- PS5: the example title ran on a console, with the controller input and the panel. The overlay code runs in the car
  racer on a console; the example's own L3 + R3 graph has only been built.
- Texture arrays and the locked loader functions come from a port of a 1997 platformer, which runs on a console with
  them. This merged copy passes the self-test and links; it has not been run on a console.
- `./build.sh toolchain` was not run from an empty volume here.

## License
BSD 2-Clause, copyright (c) 2026 tibelchior: see [LICENSE](LICENSE). Use it freely, including in your own
programs, and keep the copyright notice and license text with the source and with anything you build from it.
A mention of **tibelchior** in your credits is appreciated.

This covers this repository's own code and notes. The PS5 toolchain, driver and shader compiler it builds with have
their own licenses (see [NOTICE.md](NOTICE.md)).
