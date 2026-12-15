# Gears on ReactOS

`wglgears.exe` runs the three-gear Mesa demo in a native Win32 window. It
uses the standard OpenGL 1.1 API, WGL and a double-buffered pixel format
with a depth buffer. There is no dependency on X11, GLX or GLUT. The
ReactOS software renderer is sufficient. A hardware driver is optional.

The gear geometry and display lists come from Brian Paul and Ben Skeggs'
`src/wgl/wglgears.c` in [Mesa demos 9.0.0](https://archive.mesa3d.org/demos/mesa-demos-9.0.0.tar.xz).
The license is included in the source.

## Run

Double-click the EXE, or run these examples from a command prompt.

```bat
wglgears -info
wglgears -info -timing -verify -frames 4
wglgears -info -verify -frames 1800 -log "%TEMP%\gears.log"
wglgears -size 320 -uncapped -frames 600
```

Use the arrow keys to rotate the view, A or Space to pause and resume,
and Esc to exit. The window can be resized, minimized and restored.
The default 300 × 300 view targets 60 frames per second to limit CPU
use. The title and console show measured frame rates every five seconds.

| Option | Effect |
| --- | --- |
| `-info` | Print the desktop dimensions, primary display, pixel format, renderer, OpenGL version and vendor. |
| `-timing` | Separate drawing through `glFinish` from `SwapBuffers` and other frame work. Print milliseconds for the first two frames, the last frame and any frame taking at least 250 ms. |
| `-aruba` | Require the [X550DP miniport triangle test](../../../../win32ss/drivers/miniport/radeon/README.md#asus-x550dp-offscreen-triangle) to have passed before testing OpenGL. This does not select a renderer. |
| `-size N` | Set the initial square client size in pixels, from 128 to 4096. |
| `-uncapped` | Remove the application's frame limiter. |
| `-frames N` | Exit after 2 to 10,000,000 frames. Closing early fails the run. |
| `-log FILE` | Also write the console output to a new or truncated file or serial device. |
| `-verify` | Check motion, gear colors and presentation. Print PASS or FAIL and return a process exit code. |

For a reproducible verification run, leave the gears visible and keep
the initial view. The test compares the first two rendered frames for
motion. On those frames, after a resize, every 600 frames and on the
last requested frame it counts red, green and blue pixels in the back
buffer. After the swap it compares a 10 × 10 grid of window samples
with that buffer. It allows up to eight levels of color quantization
per channel and at most 5% mismatches among readable samples. At least
one matching colored sample is required. Covering the window or turning
the gears edge-on can invalidate this test.

The window samples use GDI `GetPixel`. On drivers that present a shadow
surface asynchronously, that surface can be correct even if the display
has stopped updating. For a display driver test, also watch the monitor
or compare independent VM screenshots a few frames apart.

Timing includes time spent waiting for the CPU. The other work includes
pixel checks and reporting when verification is enabled. Message handling
and frame pacing are outside these measurements. Use a separate run without
`-timing` for throughput because `glFinish` forces completion on every frame.

The Aruba probe build of mesafb also reports completed upload requests
between the two samples around each timed swap. This counter covers the
whole display, including other windows. A zero delta with a slow swap
rules out repeated completed uploads during that interval. An unsupported
counter leaves the upload line out.

## Build

Use an already configured ReactOS build with `ENABLE_ROSTESTS=ON`.

```sh
ninja -C build_nt10 wglgears
```

Copy `build_nt10/modules/rostests/tests/wglgears/wglgears.exe` to an
amd64 ReactOS system. With rostests included on the LiveCD, start
`%SystemRoot%\bin\wglgears.exe`. No system DLLs need to be replaced.

For the optional Mesa 25 Softpipe renderer on a UEFI framebuffer,
Radeon device or WDDM display, see the [Radeon build notes](../../../../win32ss/drivers/miniport/radeon/README.md).
Check the renderer printed by `-info` on each boot. Both the built-in
Mesa implementation and Softpipe render on the CPU. Frame rates in a
virtual machine do not measure performance on physical hardware.
