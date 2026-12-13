/* Exercise intentionally forged inputs only in isolated paranoid processes.
 * The parent requires the exact invariant failure from this call site. */
#ifndef TEST_PROVEN_REJECTION_H
#define TEST_PROVEN_REJECTION_H
#include <stdio.h>
#include <stdlib.h>

#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
static unsigned rejection_index;
static int rejection_probe(const char *selection) {
#ifdef _MSC_VER
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    rejection_index = (unsigned)strtoul(selection, NULL, 10);
    return rejection_index != 0;
}
#define REJECT_PROVEN(message, call) do { \
    if (rejection_index && !--rejection_index) { \
        fprintf(stderr, "Expected proof: %s\n", (message)); \
        fflush(stderr); \
        (void)(call); \
        fprintf(stderr, "Invariant was not checked\n"); \
        exit(1); \
    } \
} while (0)
#else
#define REJECT_PROVEN(message, call) ((void)sizeof(call))
#endif
#endif
