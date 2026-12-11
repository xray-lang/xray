/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#include "os/os_process_owned.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr,"%d: %s\n",__LINE__,#test); exit(1); } } while (0)

static XrOsIoStatus allocate(void *context, size_t bytes, void **output) {
    (void)context; (void)bytes; (void)output;
    return XR_OS_IO_OUT_OF_MEMORY;
}
static void release(void *context, void *storage) {
    (void)context; (void)storage;
    CHECK(false);
}

int main(void) {
    XrOsProcessOwner owner = {0};
    XrOsIoPolicy memory = {&owner,allocate,release};
    XrOsProcessRequest request = {.program={"/bin/true",9}};
    bool created = true;
    CHECK(xr_os_io_process_prepare(&memory,NULL,&request,&owner,&created) == XR_OS_IO_UNSUPPORTED);
    CHECK(created && !owner.state && !owner.busy);

    bool closed = false;
    CHECK(xr_os_io_process_close(&owner,&closed) == XR_OS_IO_OK && closed);
    closed = false;
    CHECK(xr_os_io_process_close(&owner,&closed) == XR_OS_IO_OK && closed);

    closed = false;
    CHECK(xr_os_io_process_close(NULL,&closed) == XR_OS_IO_BAD_ARGUMENT && !closed);
    CHECK(xr_os_io_process_close(&owner,NULL) == XR_OS_IO_BAD_ARGUMENT);
    owner.busy = true;
    CHECK(xr_os_io_process_close(&owner,&closed) == XR_OS_IO_BAD_ARGUMENT && !closed);
    CHECK(owner.busy && !owner.state);

    XrOsProcessOwner foreign = {&owner,false};
    CHECK(xr_os_io_process_close(&foreign,&closed) == XR_OS_IO_UNSUPPORTED && !closed);
    CHECK(foreign.state == &owner && !foreign.busy);
    return 0;
}
