# Real OS operations keep their existing platform implementations.
foreach(target IN ITEMS test_fs_atomic test_lock test_numeric_core test_os_core)
    target_link_libraries(${target} PRIVATE xray_xir_source)
endforeach()
if(WIN32)
    target_sources(test_os_core PRIVATE "${PROJECT_SOURCE_DIR}/src/os/win/proc_win.c"
        "${PROJECT_SOURCE_DIR}/src/os/win/pipe_win.c")
else()
    target_sources(test_os_core PRIVATE "${PROJECT_SOURCE_DIR}/src/os/unix/proc_unix.c"
        "${PROJECT_SOURCE_DIR}/src/os/unix/pipe_unix.c"
        "${PROJECT_SOURCE_DIR}/src/os/unix/exec_fd_unix.c")
    foreach(target IN ITEMS test_math_core test_numeric_core test_lock test_os_core)
        target_link_libraries(${target} PRIVATE m pthread)
    endforeach()
endif()

# Standalone kernels use the same implementation files as their production owners.
target_sources(test_native_type_core PRIVATE "${PROJECT_SOURCE_DIR}/src/base/xtarget_data_layout.c")
if(WIN32)
    target_sources(test_fs_atomic PRIVATE "${PROJECT_SOURCE_DIR}/src/os/win/time_win.c")
else()
    target_sources(test_fs_atomic PRIVATE "${PROJECT_SOURCE_DIR}/src/os/unix/time_unix.c")
endif()

# The filesystem kernel has no parser, Checked artifact or executor dependency.
set_property(TARGET test_fs_atomic PROPERTY LINK_LIBRARIES xray_compile_resources)
target_sources(test_fs_atomic PRIVATE
    "${PROJECT_SOURCE_DIR}/src/base/xio_policy.c" "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c"
    "${PROJECT_SOURCE_DIR}/src/base/xfileio.c"
    "${PROJECT_SOURCE_DIR}/src/base/xutf8.c")
if(WIN32)
    target_sources(test_fs_atomic PRIVATE
        "${PROJECT_SOURCE_DIR}/src/os/win/fs_win.c"
        "${PROJECT_SOURCE_DIR}/src/os/win/file_metadata_win.c")
else()
    target_sources(test_fs_atomic PRIVATE
        "${PROJECT_SOURCE_DIR}/src/os/unix/fs_unix.c"
        "${PROJECT_SOURCE_DIR}/src/os/unix/file_metadata_unix.c")
endif()
