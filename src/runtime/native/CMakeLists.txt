# Every product contains this code. Its failed checks name the source file, which
# must be src/..., not the folder of the machine that built the package.
function(xray_name_sources_from_root target)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        file(TO_NATIVE_PATH "${PROJECT_SOURCE_DIR}" root)
        target_compile_options(${target} PRIVATE "/d1trimfile:${root}\\")
    elseif(MSVC)
        target_compile_options(${target} PRIVATE "/clang:-fmacro-prefix-map=${PROJECT_SOURCE_DIR}/=")
    else()
        target_compile_options(${target} PRIVATE "-fmacro-prefix-map=${PROJECT_SOURCE_DIR}/=")
    endif()
endfunction()
set(native_clock_platform "${PROJECT_SOURCE_DIR}/src/os/unix/time_unix.c")
set(native_output_platform "${PROJECT_SOURCE_DIR}/src/os/native_output/native_output_unix.c")
set(native_filesystem_platform unix)
set(native_pipe_dependencies "${PROJECT_SOURCE_DIR}/src/os/unix/pipe_unix.c")
if(WIN32)
    set(native_clock_platform "${PROJECT_SOURCE_DIR}/src/os/win/time_win.c")
    set(native_output_platform "${PROJECT_SOURCE_DIR}/src/os/native_output/native_output_win.c")
    set(native_filesystem_platform win)
    set(native_pipe_dependencies "")
endif()
add_library(xray_native_runtime_objects OBJECT xnative_output.c xnative_locations.c xnative_status.c xnative_stack.c
    xnative_execution.c xnative_task.c xnative_float.c xnative_module_state.c
    xnative_managed.c xnative_managed_root.c xnative_place.c
    xnative_backing_types.c xnative_string_backing.c xnative_string_backing_ops.c xnative_value_format.c xnative_values.c
    xnative_array_backing.c xnative_array_ops.c xnative_array_slice.c xnative_map_backing.c xnative_hash_table.c xnative_value_plan.c xnative_value_copy.c xnative_value_image.c xnative_capture_backing.c
    xnative_host_path.c xnative_host_file.c
    xnative_host_environment.c xnative_host_stat.c
    xnative_host_temp.c xnative_host_links.c xnative_host_directory.c xnative_host_pipe.c xnative_host_process.c
    xnative_net_listener.c xnative_buffer_storage.c xnative_unicode.c xnative_crypto.c xnative_overflow.c
    "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c"
    "${PROJECT_SOURCE_DIR}/src/base/xunicode.c"
    "${PROJECT_SOURCE_DIR}/src/os/os_net_resolve.c"
    "${PROJECT_SOURCE_DIR}/src/os/os_net_listener.c"
    "${PROJECT_SOURCE_DIR}/src/os/os_net_udp.c"
    "${PROJECT_SOURCE_DIR}/src/os/os_net_accept.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/thread_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/stack_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/file_mutation_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/fs_mutation_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/file_metadata_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/file_links_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/file_owned_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/file_temp_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/directory_owned_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/directory_clear_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/pipe_owned_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/process_owned_${native_filesystem_platform}.c"
    ${native_pipe_dependencies}
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/proc_self_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/system_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/random_${native_filesystem_platform}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/signal_${native_filesystem_platform}.c"
    "${native_output_platform}" "${native_clock_platform}")
if(NOT XRAY_PRODUCT_NET_TLS)
    target_sources(xray_native_runtime_objects PRIVATE xnative_net_plain.c)
endif()
add_dependencies(xray_native_runtime_objects gen-native-type-defs gen-target-query-registry)
target_include_directories(xray_native_runtime_objects PUBLIC "${PROJECT_SOURCE_DIR}/include"
    PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_compile_features(xray_native_runtime_objects PUBLIC c_std_11)
set_target_properties(xray_native_runtime_objects PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(xray_native_runtime_objects PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
        target_compile_options(xray_native_runtime_objects PRIVATE /clang:-ffp-contract=off)
    else()
        target_compile_options(xray_native_runtime_objects PRIVATE /fp:precise)
    endif()
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(xray_native_runtime_objects PRIVATE /experimental:c11atomics)
        # /O2 packages functions separately, but a retained static callback
        # table still references the scheduler even for a task-free root.
        # Give the linker the same data granularity as on ELF and Mach-O.
        target_compile_options(xray_native_runtime_objects PRIVATE "$<$<NOT:$<CONFIG:Debug>>:/Gw>")
    endif()
else()
    target_compile_options(xray_native_runtime_objects PRIVATE -Wall -Wextra -Werror -pedantic -ffp-contract=off)
endif()
xray_name_sources_from_root(xray_native_runtime_objects)
# The generator needs the core before the generated Math sources exist.
add_library(xray_native_runtime STATIC $<TARGET_OBJECTS:xray_native_runtime_objects>)
target_include_directories(xray_native_runtime PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_features(xray_native_runtime PUBLIC c_std_11)
if(WIN32)
    target_link_libraries(xray_native_runtime PRIVATE advapi32 userenv ws2_32)
    target_sources(xray_native_runtime_objects PRIVATE "${PROJECT_SOURCE_DIR}/src/os/win/net_connect_win.c"
        "${PROJECT_SOURCE_DIR}/src/os/win/net_readiness_win.c")
else()
    find_package(Threads REQUIRED)
    target_link_libraries(xray_native_runtime PRIVATE Threads::Threads m)
    target_link_libraries(xray_native_runtime_objects PRIVATE Threads::Threads)
    target_compile_definitions(xray_native_runtime_objects PRIVATE _POSIX_C_SOURCE=200809L)
    target_sources(xray_native_runtime_objects PRIVATE "${PROJECT_SOURCE_DIR}/src/os/os_net_connect.c"
        "${PROJECT_SOURCE_DIR}/src/os/unix/exec_fd_unix.c"
        "${PROJECT_SOURCE_DIR}/src/os/unix/proc_unix.c"
        "${PROJECT_SOURCE_DIR}/src/os/unix/net_readiness_unix.c")
    if(APPLE)
        # The process provider resolves the executable path through this helper.
        target_sources(xray_native_runtime_objects PRIVATE "${PROJECT_SOURCE_DIR}/src/base/xfileio.c")
    endif()
endif()

target_sources(xray_native_runtime_objects PRIVATE xnative_channel.c xnative_channel_task.c xnative_channel_pump.c
    xnative_sleep.c xnative_net_ready.c xnative_net_transfer.c)


# Build the private transport only against a real provider. The installed
# product does not claim TLS until its runtime dependency is staged.
if(ENABLE_TLS)
    if(OpenSSL_FOUND)
        add_library(xray_os_tls_client STATIC "${PROJECT_SOURCE_DIR}/src/os/os_net_tls_openssl.c"
            "${PROJECT_SOURCE_DIR}/src/os/${native_filesystem_platform}/net_tls_trust_${native_filesystem_platform}.c")
        target_include_directories(xray_os_tls_client PRIVATE "${PROJECT_SOURCE_DIR}/src")
        target_link_libraries(xray_os_tls_client PUBLIC OpenSSL::SSL OpenSSL::Crypto)
        set_target_properties(xray_os_tls_client PROPERTIES
            C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
        if(WIN32)
            target_link_libraries(xray_os_tls_client PRIVATE ws2_32)
        else()
            target_compile_definitions(xray_os_tls_client PRIVATE _POSIX_C_SOURCE=200809L)
        endif()
        if(MSVC)
            target_compile_options(xray_os_tls_client PRIVATE /W4 /WX /utf-8)
        else()
            target_compile_options(xray_os_tls_client PRIVATE -Wall -Wextra -Werror -pedantic)
        endif()
        xray_name_sources_from_root(xray_os_tls_client)
        add_library(xray_native_tls_client STATIC xnative_tls_client.c xnative_tls_task.c xnative_net_tls.c
            xnative_net_tls_present.c)
        target_include_directories(xray_native_tls_client PRIVATE "${PROJECT_SOURCE_DIR}/src")
        target_link_libraries(xray_native_tls_client PUBLIC xray_os_tls_client xray_native_runtime)
        set_target_properties(xray_native_tls_client PROPERTIES
            C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
        if(MSVC)
            target_compile_options(xray_native_tls_client PRIVATE /W4 /WX /utf-8)
            if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
                target_compile_options(xray_native_tls_client PRIVATE /experimental:c11atomics)
            endif()
        else()
            target_compile_definitions(xray_native_tls_client PRIVATE _POSIX_C_SOURCE=200809L)
            target_compile_options(xray_native_tls_client PRIVATE -Wall -Wextra -Werror -pedantic)
        endif()
        xray_name_sources_from_root(xray_native_tls_client)
    endif()
endif()
