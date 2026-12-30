# Building Balatro360 with the open xSDK

The xSDK build makes `default.xex` with open tools only: the
[xenosworks/xsdk](https://github.com/xenosworks/xsdk) toolchain (GCC 15,
binutils, newlib) and its GPU layer, with rendering through
[vulkan4xenon](https://github.com/xenosworks/vulkan4xenon), a Vulkan 1.0
subset for Xenos. No Microsoft XDK, Visual Studio or Windows build is
involved, so GitHub Actions builds it on every push to `main`
(`.github/workflows/xsdk-build.yml`): artifact `balatro360-xex` is the XEX
and its licences, `balatro360-release` the release, packed for the
[Homebrew App Store](https://github.com/xenosworks/homebrew-app-catalogue)
by `tools/package_release.py`: the store's package, a zip for installing by
hand and the app's catalogue entry. The version is `tools/release/VERSION`,
which the XEX carries too.

Like every xSDK title it runs on consoles that run unsigned code (RGH/JTAG,
or an exploit such as ABadAvatar). **Xenia doesn't run xSDK titles**; test on
the console.

## What you need

* Linux, or WSL 2 on Windows with Debian (13 "trixie" is what the build is
  tested on).
* About 5 GB of disk and, the first time, about 30 minutes to build GCC.
* Python 3 and your own copy of Balatro for `tools/prepare_game.py`, as in
  [BUILDING_XDK.md](BUILDING_XDK.md), section 3.

Packages (Debian):

```
sudo apt install build-essential gcc-multilib bison flex texinfo libgmp-dev libmpfr-dev libmpc-dev \
    curl xz-utils patch python3 cmake ninja-build git ca-certificates
```

`gcc-multilib` is for LuaJIT's code generator, which must be built for a
32-bit host to write the console's 32-bit interpreter.

## 1. The toolchain and the pinned dependencies

From the repository:

```
JOBS=$(nproc) bash tools/xsdk/bootstrap.sh
```

This clones the pinned revisions of xsdk, vulkan4xenon, glslang-xenon and
LuaJIT 2.0 into `build-xsdk/deps`, builds the cross compiler into
`build-xsdk/toolchain` (set `XSDK_TOOLCHAIN` to put it elsewhere), and a
host glslang for checking shaders. At the end it prints the paths the build
takes. The pins are in `bootstrap.sh`; `tools/xsdk/verify_deps.py` stops a
build from checkouts at other revisions (`B360_ANY_DEPS=1` lets one through,
for trying newer heads).

Local fixes to a dependency live in `tools/xsdk/patches/<name>/*.patch`;
bootstrap applies them in order as commits on the pin, and `verify_deps.py`
accepts the pin with exactly those patches (compared by patch ID). xsdk has
two. The first scales 1280x720 onto interlaced outputs (1080i), from clover360,
where the stock SDK keeps the kernel's 640x480 and vulkan4xenon's swapchain
fails. Progressive outputs write the same display registers as before.
The second is for 480i and 576i (composite and S-Video, CRT sets), where the
first stopped the display: the kernel sets the scaler, as for a retail game,
and the output's window is reset everywhere (480p on a 4:3 screen), following
what xenosworks/xsdk#25 measured on a devkit. `interlace.txt` with 0x100 uses
xsdk's own scaler settings there instead. `default.log`'s "display:" lines
say what the kernel had, what was asked for and what it set.

For trying the alternatives on a console, `interlace.txt` beside
`default.xex` holds one number (such as `0x22`) passed to
`xsdk_display_interlace_variant`: 0x1/0x2 count a field's or the frame's
lines in the vertical factor (1080i only); 0x10/0x20/0x30 start the bottom field at the
kernel's offset, one line below the top, or with the top.

## 2. Build the XEX

```
export XSDK=$PWD/build-xsdk/deps/xsdk VULKAN4XENON=$PWD/build-xsdk/deps/vulkan4xenon
export GLSLANG_XENON=$PWD/build-xsdk/deps/glslang-xenon LUAJIT=$PWD/build-xsdk/deps/luajit
export XSDK_TOOLCHAIN=$PWD/build-xsdk/toolchain
JOBS=$(nproc) bash tools/xsdk/build.sh
```

The result is `build-xsdk/output/default.xex`, with the licences it ships
under in `build-xsdk/output/licenses/`. `B360_XSDK_BUILD=<folder>` puts the
output elsewhere. `B360_LUA=puc` builds with PUC Lua 5.1 instead of LuaJIT
(about half the speed; useful to tell a LuaJIT problem from anything else).

What the build does:

* `tools/xsdk/build_luajit.sh` builds LuaJIT 2.0's PowerPC interpreter the
  way LuaJIT's own Xbox 360 build (`src/xedkbuild.bat`) does, the same VM
  and defines, assembled as ELF: xSDK's GCC uses the console's calling
  convention (`-mcall-xsdk`), the one that VM was written for. Lua errors
  unwind with LuaJIT's own unwinder, as with the XDK, so the runtime still
  never holds a lock or anything with a destructor across a call that can
  raise one.
* `build/xsdk/CMakeLists.txt` compiles the runtime (C++98, `-fsigned-char`,
  `-fno-strict-aliasing`, `-ffp-contract=off` so seeds match the PC),
  glslang-xenon for the console, and links vulkan4xenon and xSDK; xSDK's
  `xsdk_add_xex` packs the ELF.

## 3. The console folder

Prepare the game folder once, as for the XDK build, and put the new XEX in
it:

```
python tools\prepare_game.py "path\to\Balatro.exe" out\Balatro360 --xex <the default.xex you built>
```

Copy `out\Balatro360` to the console (USB or hard disk) and launch
`default.xex`. What the xSDK build adds next to it:

| Path | Purpose |
|---|---|
| `cache\spirv\` | the game's shaders as SPIR-V, so later starts skip glslang (about a second) |
| `cache\xenos\` | the same shaders compiled for Xenos by vulkan4xenon, so later starts skip that too |
| `default.log` | xSDK's own log (start-up, exit, vulkan4xenon's messages, shader compile times) |
| `shots\` | with `B360_SCREENSHOTS = true`: hold **BACK** and press **RB**, and the next frame is saved as a PNG |

`b360.log` is the runtime's log, as before. The first start compiles all
shaders on the console and is slower; delete `cache\` after updating the
game. Hold **BACK + START** for a second to quit to the dashboard.
`B360_GPU_PROFILE = true` in `game\b360_config.lua` logs one frame's GPU time
per shader and render pass every 10 s, each draw timed on its own, with the
CPU's waits for the GPU.

## Checking on the PC

There's no emulator, so two host checks stand in before a console run:

* **Shaders against the console's compiler.** Every LÖVE shader goes
  through the runtime's translator, glslang and xost (vulkan4xenon's
  compiler, the same code the console runs) with the console's register
  budget. With the host shader tool (`make out/host/b360-shadertool`, see
  [HOST_TESTING.md](HOST_TESTING.md)):

  ```
  python3 tools/xsdk/check_shaders.py --xsdk $XSDK --glslang build-xsdk/deps/glslang-host/StandAlone/glslang \
      --tool out/host/b360-shadertool --empty --simulate 100 out/Balatro360/game/resources/shaders/*.fs
  ```

  `make -C $XSDK build/host/libxsc.so` builds the xost library it loads.
  `--simulate` also runs each stage on xost's model of the GPU
  (`xenos-toolchain/xdis/simulate.py`) for random inputs, built with and
  without xost's optimiser, and checks the stock `position()`: that's how the
  two miscompiles below were found, which compile fine and only showed as
  wrong pictures on the console.
* **The Vulkan renderer itself.** `make GFX=vulkan` builds the host runtime
  with the same backend, drawing offscreen on any Vulkan driver (Mesa's
  lavapipe: `apt install mesa-vulkan-drivers libvulkan-dev
  vulkan-validationlayers`); `B360_VK_VALIDATE=1` turns on Khronos's
  validation layer. Its screenshots can be compared with the OpenGL
  build's.

## Notes

* What the translator does for xost (`src/gfx/shader_translate.cpp`,
  `VkTranslator`), as the XDK's HLSL compiler did these itself:
  * A pixel stage's `if`s that only compare uniforms with numbers (CRT's
    glitch and bloom) cost every pixel even when they fail, so the stage is
    also built without them, and that variant draws while they all fail
    (CRT: 261 instructions a pixel instead of 315).
  * `background.fs` and `splash.fs` (blocks of about two pixels) draw at half
    size into a layer that's then drawn over the canvas
    (`B360_HALF_RES_BACKGROUND = false` turns it off).
  * The innermost loop of a nest (CRT's bloom, the hologram's glow) is a
    hardware loop counted by an int in the uniform block, `i < b360_loopN`;
    unrolled, the nests need more than 64 registers, and a loop counted by
    anything else runs a fixed 255 passes. xost runs an `if` whose arm holds
    a loop for every pixel, so where the `if` compares uniforms with numbers
    (bloom off), the backend sets the loop to no passes.
  * `atan(y, x)` is a polynomial (xost has no atan2), and early returns are
    rewritten to one return, the only helpers xost inlines.
  * `position()` reads `TransformProjectionMatrix` itself rather than its
    `mat4` parameter: xost multiplies by a matrix copied into a parameter or
    local as if it were transposed (only a block's own matrix keeps its
    column-major layout), which put every vertex of the default shader in
    the wrong place.
  * `length()` is `sqrt(dot(v, v))`: with xost's optimiser, which
    vulkan4xenon always runs, a shader's second `length()` came out wrong.
* Frame pacing: vulkan4xenon's swapchain shows a frame per vblank. The
  renderer runs on a thread of its own (`src/gfx/threaded_device.h`): the
  game's thread records each frame and goes on with the next while hardware
  thread 2 draws it. At 30 fps each frame is shown for two vblanks.
  `B360_INTERPOLATE = true` (experimental) presents every vblank instead, a
  frame halfway between each two before the second: it flickers where the
  draw order changes (selecting a card), and the GPU can't always draw two
  frames in 33 ms. Host builds test the render thread with
  `B360_RENDER_THREAD=1` in the environment; `B360_SHOT_INTERPOLATED=1` makes
  script screenshots of the halfway frames.
* Audio goes through xSDK's feeder for the kernel's render driver; the mix
  is stereo in its front channels.
* The Microsoft XDK build ([BUILDING_XDK.md](BUILDING_XDK.md)) still builds
  from the same sources until the xSDK build replaces it.
