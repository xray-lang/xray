#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <poll.h>
#endif
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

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

static int64_t plain(int64_t shift);
static int64_t saves(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f);

/* Called through volatile pointers, so the two functions stay apart. */
static int64_t (*volatile call_plain)(int64_t) = plain;
static int64_t (*volatile call_saves)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t) = saves;

static int64_t plain(int64_t shift) {
    return (shift > 0 ? call_plain(shift - 1) : call_saves(shift, 1, 2, 3, 4, 5)) ^ 1;
}

/* Six values live across the call, in registers that the prologue saves. */
static int64_t saves(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f) {
    if (!forever) return a;
    return (((((call_plain(0) ^ a) & b) + c) ^ d) & e) ^ f;
}

/* A function that saves no register and one that saves several call each
 * other until the stack ends. The small frames before them, first and as
 * many more as STACK_END says, choose the registers that the end falls on. */
int64_t stack_prologue(int64_t first) {
    const char *more = getenv("STACK_END");
    return plain(more ? first + atoi(more) : first);
}

/* Blocks the calling thread for ms milliseconds. */
int64_t hold(int64_t ms) {
#if defined(_WIN32)
    Sleep((DWORD)ms);
#else
    (void)poll(NULL, 0, (int)ms);
#endif
    return ms;
}
