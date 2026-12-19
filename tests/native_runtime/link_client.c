/* The actual root explicitly consumes the strong image descriptor. */
#include "xray_native_runtime.h"
static void root(void *context) {
    (void)context;
    XrtPrintPiece piece = {"42", 2};
    xrt_print_line(&piece, 1, 0);
}
int main(void) {
    xrt_run_standalone(&xrt_standalone_source_map, root, NULL, 0, NULL);
    return 0;
}
