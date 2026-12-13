/* Fault injection below the native standard-library call. Keep the same
 * xrt_os_uptime definition and VM/C call sites. In particular this does not
 * change the program's register dispatch, status check or landing edge.
 * Use a real system read on the success path. */
#include "os/os_system.h"
#include "runtime/native/xnative_host_io.h"
#include "xray_native_values.h"
#include "xray_native_value_image.h"

static XrtStatus matrix_force_error(XrtExec *exec, uint32_t source) {
    /* enum Failure { Bad }, a single fieldless variant with no tag byte. */
    static const XrtValueImageType type = {
        .kind=XRT_VALUE_SUM, .size=1, .alignment=1, .variant_count=1
    };
    static const XrtValueImageVariant variant = {0};
    static const XrtValueImage image = {
        .types=&type, .type_count=1, .variants=&variant, .variant_count=1
    };
    static const uint8_t metadata[] = {
        XR_ERROR_METADATA_VERSION,0,0,0, XR_ERROR_METADATA_IMAGE_IDS,0,0,0, XR_ERROR_METADATA_ENUM,0,0,0,
        1,0,0,0, 1,0,0,0, 1,0,0,0, 0,0,0,0, 1,0,0,0, 0,0,0,0,
        6,0,0,0,'m','a','t','r','i','x', 7,0,0,0,'F','a','i','l','u','r','e',
        3,0,0,0,'B','a','d', 0,0,0,0,
        /* The fieldless error is sendable. This word follows all variants. */
        1,0,0,0
    };
    const uint8_t value = 0;
    return xrt_fail_try_assert(exec, &image, metadata, sizeof(metadata), &value, sizeof(value), source);
}

static void matrix_print_marker(const char *text, uint32_t source) {
    XrtPrintPiece piece = {text, strlen(text)};
    (void)xrt_print_line(&piece, 1, source);
}

static XrOsIoStatus matrix_uptime(double *output, uint32_t source) {
    const char *select_fault = getenv("XR_MATRIX_NATIVE");
    if (!select_fault) return xr_os_io_uptime(output);
    FILE *file = open_record("matrix.stdlib");
    if (file) {
        fprintf(file, "%s\n", select_fault);
        (void)fclose(file);
    }
    *output = 0.0;
    XrtExec *exec = xrt_exec_current();
    if (!strcmp(select_fault, "control")) return xr_os_io_uptime(output);
    if (!strcmp(select_fault, "cancel")) return XR_OS_IO_CANCELLED;
    if (!strcmp(select_fault, "division")) {
        (void)xrt_fail_arithmetic(exec, 420, source);
    } else if (!strcmp(select_fault, "bounds")) {
        (void)xrt_fail_bounds(exec, source);
    } else if (!strcmp(select_fault, "unwrap")) {
        (void)xrt_fail_null_unwrap(exec, source);
    } else if (!strcmp(select_fault, "assert")) {
        const char *text = "matrix assertion";
        XrtManagedHeader *message = xrt_native_string_create(text, strlen(text), source);
        XR_CHECK(message, "matrix assertion prepared an owner");
        (void)xrt_assert_check(exec, 0, (const XrtStringBacking *)message, source);
        xrt_managed_drop(message);
    } else if (!strcmp(select_fault, "force")) {
        (void)matrix_force_error(exec, source);
    } else if (!strcmp(select_fault, "allocation")) {
        matrix_print_marker("matrix:allocate", source);
        XrtManagedHeader *unexpected = xrt_native_string_create("x", 1, source);
        XR_CHECK(!unexpected, "the armed allocation must fail");
    } else if (!strcmp(select_fault, "refcount")) {
        XrtManagedHeader *owner = xrt_native_string_create("x", 1, source);
        XR_CHECK(owner, "matrix retain prepared an owner");
        matrix_print_marker("matrix:retain", source);
        XR_CHECK(!xrt_managed_retain(owner), "the armed retain must fail");
        xrt_managed_drop(owner);
        (void)xrt_fail_managed(exec, XRT_MANAGED_REFCOUNT, source);
    } else if (!strcmp(select_fault, "host_output")) {
        matrix_print_marker("matrix:write", source);
    } else {
        XR_CHECK(false, "unknown matrix native fault");
    }
    XR_CHECK(exec->status != XRT_STATUS_OK, "a native failure is visible to the consuming adapter");
    return XR_OS_IO_OK;
}

#define xr_os_io_uptime(output) matrix_uptime((output), source)
#include "runtime/native/xnative_values.c"
#undef xr_os_io_uptime
