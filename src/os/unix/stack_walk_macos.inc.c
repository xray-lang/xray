/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * stack_walk_macos.inc.c - The frames of an overflowed thread on macOS
 *
 * The walk starts from the registers that the signal interrupted and reads
 * the stack itself. The system unwinder cannot start there: on x86-64 its
 * tables describe a function only after the whole prologue, so for one that
 * the overflow cut short it reads saved registers from the guard, and it has
 * no entry for the probe that a function with a large frame calls.
 *
 * Every function that Clang or GCC compiles for macOS keeps a frame pointer
 * unless it is told not to. The code of a function shows which it is, and
 * for one without, the walk takes the first word above its stack pointer
 * that a call in the image returns to. Only the readable part of the stack
 * is read, whatever the registers and the words on it hold.
 */
#include <mach-o/loader.h>
#include <sys/ucontext.h>

/* User addresses have 47 bits. System code on ARM signs the return address
 * that it saves in the bits above. */
#define STACK_ADDRESS (((uintptr_t)1 << 47) - 1)
/* The system's stack probe has no frame. It saves two registers below its
 * return address. */
#define STACK_PROBE_WORDS ((size_t)3)
/* Mutual recursion asks for the same few functions again and again. */
#define STACK_FUNCTIONS 16u

/* Where the overflow stopped the thread. */
typedef struct StackStop {
    uintptr_t pc, sp, frame;
    /* The return address of the last call, which ARM keeps in a register and
     * x86-64 does not. */
    uintptr_t link;
    /* The part of the stack that can be read. */
    uintptr_t low, high;
} StackStop;

/* The saved frame pointer and return address that start a frame. */
typedef struct StackRecord {
    uintptr_t frame, address;
} StackRecord;

typedef struct StackFunction {
    uintptr_t start, end;
    bool framed;
} StackFunction;

typedef struct StackWalk {
    /* The lowest address of the function that the walk has reached, and its
     * frame pointer or what else it has in that register. */
    uintptr_t low, frame;
    StackFunction functions[STACK_FUNCTIONS];
    unsigned found;
} StackWalk;

static XR_THREAD_LOCAL StackStop stack_stop;
/* The functions of the image that holds this code and the compiled Xray
 * code, a program or a library. */
static const uint8_t *stack_starts, *stack_starts_end;
static uintptr_t stack_text, stack_text_end;
extern const struct mach_header_64 __dso_handle;

static void stack_walk_prepare(void) {
    const struct mach_header_64 *image = &__dso_handle;
    const uint8_t *at = (const uint8_t *)(image + 1);
    uintptr_t text = 0, text_size = 0, linkedit = 0;
    uint64_t linkedit_offset = 0;
    uint32_t offset = 0, size = 0;
    for (uint32_t i = 0; i < image->ncmds; ++i) {
        const struct load_command *command = (const struct load_command *)(const void *)at;
        if (command->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *segment = (const struct segment_command_64 *)(const void *)at;
            if (strncmp(segment->segname, SEG_TEXT, sizeof(segment->segname)) == 0) {
                text = (uintptr_t)segment->vmaddr;
                text_size = (uintptr_t)segment->vmsize;
            } else if (strncmp(segment->segname, SEG_LINKEDIT, sizeof(segment->segname)) == 0) {
                linkedit = (uintptr_t)segment->vmaddr;
                linkedit_offset = segment->fileoff;
            }
        } else if (command->cmd == LC_FUNCTION_STARTS) {
            const struct linkedit_data_command *data = (const struct linkedit_data_command *)(const void *)at;
            offset = data->dataoff;
            size = data->datasize;
        }
        at += command->cmdsize;
    }
    if (!text_size || !linkedit || !size || offset < linkedit_offset) return;
    stack_text = (uintptr_t)image;
    stack_text_end = stack_text + text_size;
    stack_starts = (const uint8_t *)(stack_text + (linkedit - text) + (uintptr_t)(offset - linkedit_offset));
    stack_starts_end = stack_starts + size;
}

static void stack_walk_stopped(uintptr_t address, const void *context) {
    const ucontext_t *interrupted = context;
    StackStop *stop = &stack_stop;
#if defined(XR_ARCH_X86_64)
    stop->pc = (uintptr_t)interrupted->uc_mcontext->__ss.__rip;
    stop->sp = (uintptr_t)interrupted->uc_mcontext->__ss.__rsp;
    stop->frame = (uintptr_t)interrupted->uc_mcontext->__ss.__rbp;
    stop->link = 0;
#else
    stop->pc = (uintptr_t)interrupted->uc_mcontext->__ss.__pc;
    stop->sp = (uintptr_t)interrupted->uc_mcontext->__ss.__sp;
    stop->frame = (uintptr_t)interrupted->uc_mcontext->__ss.__fp;
    stop->link = (uintptr_t)interrupted->uc_mcontext->__ss.__lr & STACK_ADDRESS;
#endif
    /* The page that faulted is not readable, whichever side of the recorded
     * end it is on. */
    uintptr_t readable = (address & ~(stack_page - 1)) + stack_page;
    stop->low = readable > stack_low ? readable : stack_low;
    stop->high = (uintptr_t)pthread_get_stackaddr_np(pthread_self());
}

/* Whether the code sets the frame pointer to the stack pointer, which ends
 * the part of a prologue that makes the frame. */
static bool stack_sets_frame(uintptr_t start, uintptr_t end) {
    const uint8_t *code = (const uint8_t *)start;
    size_t size = end - start;
#if defined(XR_ARCH_X86_64)
    /* mov %rsp, %rbp in its two encodings. */
    for (size_t i = 0; i + 3 <= size; ++i)
        if (code[i] == 0x48 && ((code[i + 1] == 0x89 && code[i + 2] == 0xe5) ||
            (code[i + 1] == 0x8b && code[i + 2] == 0xec)))
            return true;
#else
    /* add x29, sp, #offset */
    for (size_t i = 0; i + sizeof(uint32_t) <= size; i += sizeof(uint32_t)) {
        uint32_t instruction;
        memcpy(&instruction, code + i, sizeof(instruction));
        if ((instruction & 0xffc003ffu) == 0x910003fdu) return true;
    }
#endif
    return false;
}

/* Whether the image's code has a call that returns to address. */
static bool stack_returns(uintptr_t address) {
    if (address < stack_text + sizeof(struct mach_header_64) || address >= stack_text_end) return false;
    const uint8_t *code = (const uint8_t *)address;
#if defined(XR_ARCH_X86_64)
    if (code[-5] == 0xe8) return true;
    /* An indirect call is FF /2 and its operand. */
    for (int length = 2; length <= 7; ++length)
        if (code[-length] == 0xff && (code[1 - length] & 0x38) == 0x10) return true;
    return false;
#else
    uint32_t call;
    memcpy(&call, code - sizeof(call), sizeof(call));
    return (call & 0xfc000000u) == 0x94000000u || (call & 0xfffffc1fu) == 0xd63f0000u;
#endif
}

static uintptr_t stack_delta(const uint8_t **at) {
    uintptr_t value = 0;
    for (unsigned shift = 0; *at < stack_starts_end; shift += 7) {
        uint8_t byte = *(*at)++;
        if (shift < sizeof(value) * 8) value |= (uintptr_t)(byte & 0x7f) << shift;
        if (!(byte & 0x80)) break;
    }
    return value;
}

/* The image's function that holds address, or NULL. */
static const StackFunction *stack_function(StackWalk *walk, uintptr_t address) {
    if (address < stack_text || address >= stack_text_end) return NULL;
    for (unsigned i = 0; i < STACK_FUNCTIONS; ++i)
        if (address >= walk->functions[i].start && address < walk->functions[i].end) return &walk->functions[i];
    const uint8_t *at = stack_starts;
    uintptr_t start = stack_text, found = 0;
    while (at < stack_starts_end) {
        uintptr_t delta = stack_delta(&at);
        if (!delta) break;
        start += delta;
        if (start > address) break;
        found = start;
    }
    if (!found) return NULL;
    StackFunction *function = &walk->functions[walk->found++ % STACK_FUNCTIONS];
    function->start = found;
    function->end = start > address ? start : stack_text_end;
    function->framed = stack_sets_frame(function->start, function->end);
    return function;
}

/* The record of the frame at address, or NULL where there can be none. */
static const StackRecord *stack_record(uintptr_t address, uintptr_t low) {
    uintptr_t high = stack_stop.high;
    if (address % sizeof(StackRecord) || address < low || address >= high) return NULL;
    return high - address < sizeof(StackRecord) ? NULL : (const StackRecord *)address;
}

/* Goes past the frame of a function that keeps a frame pointer. Where the
 * register holds something else, a function called from here has used it and
 * saved it in an unknown place: the walk continues at the next record that
 * returns into the image. */
static uintptr_t stack_follow(StackWalk *walk) {
    const StackRecord *record = stack_record(walk->frame, walk->low);
    for (uintptr_t at = (walk->low + 15) & ~(uintptr_t)15; !record; at += sizeof(StackRecord)) {
        const StackRecord *next = stack_record(at, walk->low);
        if (!next) return 0;
        if (stack_record(next->frame, at + sizeof(*next)) && stack_returns(next->address & STACK_ADDRESS)) record = next;
    }
    walk->low = (uintptr_t)(record + 1);
    walk->frame = record->frame;
    return record->address & STACK_ADDRESS;
}

/* Goes past a function without a frame, or returns zero when none of its
 * words is a return address into the image. */
static uintptr_t stack_search(StackWalk *walk, size_t words) {
    for (uintptr_t at = walk->low; words && at < stack_stop.high && at != walk->frame; --words, at += sizeof(at)) {
        const uintptr_t *word = (const uintptr_t *)at;
        uintptr_t address = *word & STACK_ADDRESS;
        if (!stack_returns(address)) continue;
        /* A function that uses the frame pointer register for a value of its
         * own saves it first, right below its return address. */
        if (at > walk->low && !stack_record(walk->frame, at)) walk->frame = word[-1];
        walk->low = at + sizeof(at);
        return address;
    }
    return 0;
}

/* The return address of the function that the walk has reached, or zero at
 * the start of the thread. */
static uintptr_t stack_caller(StackWalk *walk, bool framed) {
    uintptr_t address = framed ? 0 : stack_search(walk, SIZE_MAX);
    return address ? address : stack_follow(walk);
}

/* The same of the function that the overflow stopped, which may not have
 * made its frame yet. */
static uintptr_t stack_stopped_caller(StackWalk *walk, const StackFunction *function) {
    const StackStop *stop = &stack_stop;
    if (function) {
        bool framed = stack_sets_frame(function->start, stop->pc);
        return stop->link && !framed ? stop->link : stack_caller(walk, framed);
    }
    /* System code keeps frame pointers, except for the probe. */
    uintptr_t address = 0;
    if (!stop->link) address = stack_search(walk, STACK_PROBE_WORDS);
    else if (stack_returns(stop->link)) {
        const StackRecord *record = stack_record(walk->frame, walk->low);
        if (!record || (record->address & STACK_ADDRESS) != stop->link) address = stop->link;
    }
    return address ? address : stack_follow(walk);
}

XR_FUNC void xr_os_stack_walk(XrOsStackVisit visit, void *context) {
    XR_DCHECK(visit, "a stack walk visits frames");
    const StackStop *stop = &stack_stop;
    XR_DCHECK(stop->pc, "a stack walk starts where an overflow stopped");
    StackWalk walk = {.low = stop->sp > stop->low ? stop->sp & ~(uintptr_t)7 : stop->low, .frame = stop->frame};
    const StackFunction *function = stack_function(&walk, stop->pc);
    if (!visit(context, function ? function->start : 0)) return;
    uintptr_t address = stack_stopped_caller(&walk, function);
    while (address) {
        /* A return address can be the first byte after a call that ends its
         * function; the call itself is in the function. */
        function = stack_function(&walk, address - 1);
        if (!visit(context, function ? function->start : 0)) return;
        address = stack_caller(&walk, !function || function->framed);
    }
}
