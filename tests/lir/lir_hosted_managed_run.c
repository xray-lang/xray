/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_hosted_managed_run.c - A host receives an owned generated String result
 *
 * KEY CONCEPT:
 *   The host reads and drops the result after the execution has retired.
 */
#include "xray_native_runtime.h"
#include "xray_native_string_value.h"
#include <string.h>

extern XrtManagedHeader *xray_lir_entry_hosted(const XrtHostLoop *, XrtSynchronousRoot, void *);

static void ignore_event(void *context) { (void)context; }

static void run_host(void *context) { *(bool *)context = true; }

int main(void) {
    bool ran = false;
    const XrtHostLoop loop = {.post=ignore_event, .quit=ignore_event, .ctx=&ran};
    XrtManagedHeader *owned = xray_lir_entry_hosted(&loop, run_host, &ran);
    const XrtStringBacking *text = (const XrtStringBacking *)owned;
    bool valid = ran && text && text->length == 6 && memcmp(text->bytes, "A\0BA\0B", 6) == 0;
    xrt_managed_drop(owned);
    return valid ? 0 : 2;
}
