xray_c_test(test_utf8_runtime_owner "${PROJECT_SOURCE_DIR}/tests/unit/base/test_utf8_diagnostic.c"
    "${PROJECT_SOURCE_DIR}/src/base/xutf8.c" "${PROJECT_SOURCE_DIR}/src/base/xchar_class.c")
if(MSVC)
    target_compile_options(test_utf8_runtime_owner PRIVATE /W3 /WX /utf-8)
endif()

if(WIN32)
    set(XR_PRODUCER_FD_SOURCE "${PROJECT_SOURCE_DIR}/src/os/win/fd_win.c")
else()
    set(XR_PRODUCER_FD_SOURCE "${PROJECT_SOURCE_DIR}/src/os/unix/fd_unix.c")
endif()
xray_c_test(test_diag_runtime_owner "${PROJECT_SOURCE_DIR}/tests/unit/frontend/test_diag_fmt.c"
    "${XR_PRODUCER_FD_SOURCE}")
if(MSVC)
    target_compile_options(test_diag_runtime_owner PRIVATE /W3 /WX /utf-8)
endif()
