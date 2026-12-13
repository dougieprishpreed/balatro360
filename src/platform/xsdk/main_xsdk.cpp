// Xbox 360 entry point (xSDK). xSDK's start-up opens its own log
// (default.log), runs the static constructors and calls main(), which ends
// the title with _exit, back to the dashboard.
#include "../../runtime/runtime.h"

#include <xsdk/kernel.h>
#include <xsdk/log.h>
#include <xsdk/thread.h>

#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

namespace plat {
void logEmergency(const char* line);  // platform_xsdk.cpp
}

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

// CPU faults. xsdk catches none: a fault (a null pointer, a bad jump) went
// back to the dashboard or froze the console, and b360.log just stopped,
// losing the lines the writer thread hadn't written yet. As forever360,
// isaac360 and crab360 do (hardware-verified there): RtlSetVectoredException-
// Handler (xboxkrnl ordinal 0x36D), given the handler as both arguments, has
// the kernel call it on the faulting thread with its first argument pointing
// to { record, context }; the record is Windows' EXCEPTION_RECORD, the context
// holds IAR at 0x08, LR at 0x0C and r0-r31 as doublewords from 0x18. Only a
// fault in the title's own code is taken (the kernel and XAM raise and take
// exceptions of their own, and ending the title inside a kernel call can stop
// the console): one report to b360.log and default.log, then back to the
// dashboard. The addresses are the XEX's; the build's link map names them.
volatile uint32_t g_inFault = 0;

uint32_t faultRead(uint32_t a) { return *(volatile const uint32_t*)(uintptr_t)a; }
uint32_t faultGpr(uint32_t ctx, unsigned r) { return faultRead(ctx + 0x18 + 8 * r + 4); }

bool cpuFault(uint32_t code) {
    switch (code) {
    case 0xC0000005u: case 0xC000001Du: case 0xC0000096u: case 0x80000002u: case 0x80000001u:
    case 0xC0000094u: case 0xC0000095u: case 0xC00000FDu: case 0xC0000025u: case 0xC0000026u:
        return true;
    default:
        return code >= 0xC000008Cu && code <= 0xC0000093u;  // floating point
    }
}

bool titleCode(uint32_t iar) { return iar < 0x80000000u || iar >= 0x82000000u; }

void faultLine(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    xsdk_log_write("%s", buf);
    plat::logEmergency(buf);
}

int32_t faultHandler(uint32_t first, uint32_t, uint32_t, uint32_t) {
    const uint32_t rec = faultRead(first), ctx = faultRead(first + 4);
    const uint32_t code = faultRead(rec), nparams = faultRead(rec + 16);
    const uint32_t p0 = nparams > 0 ? faultRead(rec + 20) : 0, p1 = nparams > 1 ? faultRead(rec + 24) : 0;
    const uint32_t iar = faultRead(ctx + 0x08), lr = faultRead(ctx + 0x0C);
    if (!cpuFault(code) || !titleCode(iar)) return 0;                   // theirs: searched on
    if (__atomic_exchange_n(&g_inFault, 1u, __ATOMIC_ACQUIRE)) return 0;  // one report
    faultLine("fault: code %08X at %08X, lr %08X; %s %08X; hardware thread %u", (unsigned)code, (unsigned)iar,
              (unsigned)lr, code == 0xC0000005u ? (p0 ? "a write to" : "a read of") : "parameter",
              (unsigned)(nparams > 1 ? p1 : p0), (unsigned)xsdk_thread_hardware_thread());
    faultLine("fault: r1 %08X r3 %08X r4 %08X r5 %08X r6 %08X r7 %08X r8 %08X r9 %08X r10 %08X r11 %08X",
              (unsigned)faultGpr(ctx, 1), (unsigned)faultGpr(ctx, 3), (unsigned)faultGpr(ctx, 4),
              (unsigned)faultGpr(ctx, 5), (unsigned)faultGpr(ctx, 6), (unsigned)faultGpr(ctx, 7),
              (unsigned)faultGpr(ctx, 8), (unsigned)faultGpr(ctx, 9), (unsigned)faultGpr(ctx, 10),
              (unsigned)faultGpr(ctx, 11));
    // The back chain: each stwu keeps the caller's frame at 0, and a frame's
    // LR save word is at 4 of its caller's.
    uint32_t frame = faultGpr(ctx, 1);
    for (int i = 0; i < 12 && frame >= 0x00070000u && frame < 0x7FFF0000u && !(frame & 3); ++i) {
        const uint32_t next = faultRead(frame);
        if (next <= frame || next - frame > 0x40000u || next >= 0x7FFF0000u) break;
        faultLine("fault: frame %08X returns to %08X", (unsigned)next, (unsigned)faultRead(next + 4));
        frame = next;
    }
    faultLine("fault: ending the title");
    xsdk_log_close();  // default.log's lines reach the drive before the title ends
    XamLoaderTerminateTitle();
    return 0;
}

void installFaultHandler() {
    HANDLE kernel = 0;
    void* set = 0;
    const uint32_t err = XexGetModuleHandle("xboxkrnl.exe", &kernel);
    if (err != 0 || XexGetProcedureAddress(kernel, 0x36D, &set) < 0 || !set) {
        xsdk_log_write("fault: no RtlSetVectoredExceptionHandler (0x%08X): faults stay silent", (unsigned)err);
        return;
    }
    typedef uint32_t (*SetHandler)(uint32_t first, uint32_t handler);
    const uint32_t h = (uint32_t)(uintptr_t)faultHandler;
    ((SetHandler)set)(h, h);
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
    installFaultHandler();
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
