#define _POSIX_C_SOURCE 199309L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#if defined(XR_OS_WINDOWS)
#define WIN32_LEAN_AND_MEAN
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <time.h>
#endif
typedef struct String { char *data; size_t length, capacity; } String;
static int append(size_t count, String *text) {
    for (size_t i = 0; i < count; ++i) {
        if (text->length + 1 >= text->capacity) {
            size_t next = text->capacity ? text->capacity * 2 : 16;
            if (next <= text->capacity) return 0;
            char *data = (char *)realloc(text->data, next);
            if (!data) return 0;
            text->data = data;
            text->capacity = next;
        }
        text->data[text->length++] = 'x';
        text->data[text->length] = '\0';
    }
    return 1;
}
/* The same monotonic clocks the Xray time module reads. */
static int64_t monotonic_nanos(void) {
#if defined(XR_OS_WINDOWS)
    LARGE_INTEGER frequency, counter;
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0 ||
        !QueryPerformanceCounter(&counter) || counter.QuadPart < 0) return -1;
    return counter.QuadPart / frequency.QuadPart * INT64_C(1000000000) +
           counter.QuadPart % frequency.QuadPart * INT64_C(1000000000) / frequency.QuadPart;
#else
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -1;
    return (int64_t)now.tv_sec * INT64_C(1000000000) + now.tv_nsec;
#endif
}
int main(void) {
#if defined(XR_OS_WINDOWS)
    if (_setmode(_fileno(stdout), _O_BINARY) < 0) return 1;
#endif
    if (UINT64_C(4000000) >= SIZE_MAX) return 1;
    for (int round = 0; round < 16; ++round) {
        String text = {0};
        int64_t start = monotonic_nanos();
        if (!append((size_t)UINT64_C(4000000), &text)) { free(text.data); return 1; }
        int64_t stop = monotonic_nanos();
        fprintf(stderr, "he=%llx stack=%llx\n", (unsigned long long)(uintptr_t)text.data, (unsigned long long)(uintptr_t)&text);
        int failed = start < 0 || stop < start ||
                     printf("%zu\n%lld\n", text.length, (long long)(stop - start)) < 0;
        free(text.data);
        if (failed) return 1;
    }
    return 0;
}
