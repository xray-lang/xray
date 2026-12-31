# The owners behind `xray build` on macOS and Linux, driven directly.
xray_c_test(test_native_posix test_native_posix.c ARGS "${CMAKE_CURRENT_BINARY_DIR}/native-posix-root"
    LINK xray_xir_workspace xray_toolchain_process xray_xir_target DEFINE _POSIX_C_SOURCE=200809L
    LABELS "native" TIMEOUT 120)
if(APPLE)
    target_compile_definitions(test_native_posix PRIVATE _DARWIN_C_SOURCE)
endif()
target_compile_options(test_native_posix PRIVATE -Wall -Wextra -Werror -pedantic)
