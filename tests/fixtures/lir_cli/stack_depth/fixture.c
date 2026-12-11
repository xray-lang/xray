#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#define _POSIX_C_SOURCE 200809L
#include <time.h>
#endif
#include <stddef.h>
#include <stdint.h>

static void mark(uint8_t *page, size_t size, uint8_t value) {
    page[0] = value;
    page[size - 1] = value;
}

/* Called through a volatile pointer, so the compiler cannot see what it
 * reads and keeps every page whole on the stack. */
static void (*volatile touch)(uint8_t *, size_t, uint8_t) = mark;

/* Uses at least kib KiB of the calling thread's stack, one 4 KiB page per
 * call, and checks that every page still holds what it wrote. Returns the
 * KiB it used, or -1 when a page changed. */
int64_t stack_use(int64_t kib) {
    uint8_t page[4096];
    uint8_t value = (uint8_t)kib;
    touch(page, sizeof(page), value);
    int64_t below = kib > 4 ? stack_use(kib - 4) : 0;
    if (below < 0 || page[0] != value || page[sizeof(page) - 1] != value) return -1;
    return below + 4;
}

/* Stays set: the recursion stops only when the stack ends. */
static volatile int64_t forever = 1;

int64_t stack_forever(int64_t depth) {
    uint8_t page[1024];
    touch(page, sizeof(page), (uint8_t)depth);
    if (!forever) return depth;
    return stack_forever(depth + 1) + page[0];
}

/* Blocks the calling thread for ms milliseconds. */
int64_t hold(int64_t ms) {
#if defined(_WIN32)
    Sleep((DWORD)ms);
#else
    struct timespec delay = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
    while (nanosleep(&delay, &delay) != 0) {
    }
#endif
    return ms;
}
