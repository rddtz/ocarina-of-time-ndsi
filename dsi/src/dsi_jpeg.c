/* Pre-rendered room backgrounds: the 3DS port's JPEG decoder (game/port/src/jpeg_port.c), used as it is.
 * The DSi asset blobs are ARM-compiled u64 arrays like the 3DS ones, so its swizzled in-place layout holds.
 * Its tables (~9 KB) live on the stack, more than the main thread's DTCM stack has left: it runs on a
 * thread of its own with a stack in main RAM while the caller waits. */
#include <nds.h>
#include <stdint.h>

#define PortJpeg_DecodeRoomImageInPlace port_jpeg_decode
#include "../../game/port/src/jpeg_port.c"
#undef PortJpeg_DecodeRoomImageInPlace

extern uint32_t (*rsp_prof_clock)(void); /* bus cycles, 33.5 MHz */
extern void PortDbgX(const char *label, unsigned val);

static int decode_entry(void *data) {
    return port_jpeg_decode(data);
}

int PortJpeg_DecodeRoomImageInPlace(void *data) {
    alignas(8) static uint8_t stack[32 * 1024];
    static Thread thread;
    uint32_t t0 = rsp_prof_clock ? rsp_prof_clock() : 0;
    threadPrepare(&thread, decode_entry, data, &stack[sizeof stack], MAIN_THREAD_PRIO);
    threadAttachLocalStorage(&thread, NULL);
    threadStart(&thread);
    int ok = threadJoin(&thread);
    if (ok && rsp_prof_clock) PortDbgX("jpeg ms", (rsp_prof_clock() - t0) / 33514);
    return ok;
}
