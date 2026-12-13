// Xbox 360 entry point (xSDK). xSDK's start-up opens its own log
// (default.log), runs the static constructors and calls main(), which ends
// the title with _exit, back to the dashboard.
#include "../../runtime/runtime.h"

#include <xsdk/kernel.h>
#include <xsdk/log.h>
#include <xsdk/thread.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

namespace {

int g_exitCode = 0;

// The kernel forgets a title's video mode override when the title ends, but
// leaves the output in that mode; a D3D title sets the output back to the
// kernel's mode as its device starts (XAM's VideoModeInitialize calls
// VdSetDisplayMode). xsdk at our pin doesn't, so after a title that left the
// output in another mode, the splash and display opened for the mode the
// kernel reports, no vblank came, and Balatro360 hung on the splash: over
// HDMI at 480p and over VGA at 1024x768 (issues #5 and #7; in both logs the
// line counter never reached the frame's height). xenosworks/xsdk#22 found
// and fixed this in xsdk (take_kernel_mode, src/display.c); this is the same
// call, made before anything opens the display. The 0x40000000 flag stays
// as the output has it (bit 0 of register 0x1E4E), as there.
void takeKernelVideoMode() {
    volatile uint32_t* const regs = (volatile uint32_t*)0x7FC80000;
    const uint32_t kViewportSize = 0x1961;  // AVIVO_D1MODE_VIEWPORT_SIZE
    const uint32_t kModeFlag = 0x1E4E;
    const uint32_t before = regs[kViewportSize];
    if (!before) return;  // no display controller
    const uint32_t flags = (regs[kModeFlag] & 1) ? 0x40000000u : 0u;
    const uint32_t result = VdSetDisplayMode(flags);
    const uint32_t after = regs[kViewportSize];
    xsdk_log_write("display: VdSetDisplayMode(0x%08X) = 0x%08X, viewport %ux%u%s%ux%u", (unsigned)flags,
                   (unsigned)result, (unsigned)(before >> 16), (unsigned)(before & 0xFFFF),
                   before == after ? ", unchanged at " : ", now ", (unsigned)(after >> 16),
                   (unsigned)(after & 0xFFFF));
}

// The main thread has a 1 MB stack; Lua and Balatro's UI code recurse
// deeply, so the game runs on a thread with a large stack instead, on
// hardware thread 0 like the XDK build.
void* gameThread(void*) {
    xsdk_thread_move(0);
    char arg0[] = "game:\\default.xex";
    char* argv[] = {arg0, NULL};
    g_exitCode = rt::run(1, argv);
    return NULL;
}

}  // namespace

int main() {
    takeKernelVideoMode();
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 4 * 1024 * 1024);
    pthread_t t;
    if (pthread_create(&t, &attr, gameThread, NULL) == 0) pthread_join(t, NULL);
    pthread_attr_destroy(&attr);
    // _exit, not exit: the game's worker threads (sound and save managers)
    // still wait on their channels, and the static destructors exit runs
    // would free those under them (b360.log's run ended in an abort).
    // xsdk's _exit still gives the display and GPU back to XAM and goes to
    // the dashboard.
    fflush(NULL);
    _exit(g_exitCode);
}
