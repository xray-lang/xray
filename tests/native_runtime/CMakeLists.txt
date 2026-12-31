xray_c_test(test_native_managed_public managed_public_client.c NAME native_managed_public
    LINK xray_native_runtime LABELS "native-runtime" TIMEOUT 120)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
    xray_c_test(test_native_cxx_linkage cxx_linkage.cpp NAME native_cxx_linkage LINK xray_native_runtime
        LABELS "native-runtime" TIMEOUT 120)
    if(TARGET xray_native_tls_client)
        target_link_libraries(test_native_cxx_linkage PRIVATE xray_native_tls_client)
    endif()
endif()

xray_c_test(test_native_host_directory test_host_directory.c NAME native_host_directory
    LINK xray_native_runtime LABELS "native-runtime" TIMEOUT 120)

xray_c_test(test_native_host_pipe_wait test_host_pipe_wait.c NAME native_host_pipe_wait
    LINK xray_native_runtime LABELS "native-runtime;concurrency" TIMEOUT 120
    PROPERTIES ENVIRONMENT "XRAY_WORKERS=1")
if(NOT MSVC)
    target_compile_definitions(test_native_host_pipe_wait PRIVATE _POSIX_C_SOURCE=200809L)
endif()

if(WIN32)
    xray_c_test(test_native_host_process test_host_process.c NAME native_host_process
        LINK xray_native_runtime LABELS "native-runtime" TIMEOUT 120 PROPERTIES ENVIRONMENT "XRAY_WORKERS=1")
endif()

xray_c_test(test_native_capture_backing test_capture_backing.c
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_place.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_backing_types.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_map_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_hash_table.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_channel.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_plan.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_capture_backing.c" NAME native_capture_backing
    LABELS "native-runtime" TIMEOUT 120)
if(NOT MSVC)
    target_compile_definitions(test_native_capture_backing PRIVATE _POSIX_C_SOURCE=200809L)
endif()

xray_c_test(test_native_value_plan test_value_plan.c
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_backing_types.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_channel.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_plan.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_image.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_format.c" NAME native_value_plan
    LABELS "native-runtime" TIMEOUT 120)
if(NOT MSVC)
    target_compile_definitions(test_native_value_plan PRIVATE _POSIX_C_SOURCE=200809L)
endif()

xray_c_test(test_native_class_identity test_class_identity.c NAME native_class_identity
    LINK xray_native_runtime LABELS "native-runtime" TIMEOUT 120)

xray_c_test(test_native_managed_status test_managed_status.c
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_place.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_backing_types.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_channel.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_plan.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_ops.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_status.c" NAME native_managed_status
    LABELS "native-runtime" TIMEOUT 120)
if(NOT MSVC)
    target_compile_definitions(test_native_managed_status PRIVATE _POSIX_C_SOURCE=200809L)
endif()

xray_c_test(test_native_place test_place.c "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_place.c" NAME native_place
    LABELS "native-runtime" TIMEOUT 120)
if(NOT MSVC)
    find_package(Threads REQUIRED)
    # The owner lock's waiting side lives with the POSIX thread primitives.
    target_sources(test_native_place PRIVATE "${PROJECT_SOURCE_DIR}/src/os/unix/thread_unix.c")
    target_link_libraries(test_native_place PRIVATE Threads::Threads)
    target_compile_definitions(test_native_place PRIVATE _POSIX_C_SOURCE=200809L)
endif()

xray_c_test(test_native_array_slice test_array_slice.c NAME native_array_slice LINK xray_native_runtime
    LABELS "native-runtime" TIMEOUT 120)

xray_c_test(test_native_string_backing_ops test_string_backing_ops.c
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_place.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_backing_types.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing_ops.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_channel.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_plan.c" NAME native_string_backing_ops
    LABELS "native-runtime" TIMEOUT 120)
if(NOT MSVC)
    target_compile_definitions(test_native_string_backing_ops PRIVATE _POSIX_C_SOURCE=200809L)
endif()

xray_c_test(test_native_backing test_backing.c "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_place.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_backing_types.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_channel.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_plan.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_ops.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_map_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_hash_table.c" NAME native_backing
    LABELS "native-runtime" TIMEOUT 120)
if(NOT MSVC)
    target_compile_definitions(test_native_backing PRIVATE _POSIX_C_SOURCE=200809L)
endif()

xray_c_test(test_native_managed_kernel test_managed_kernel.c NAME native_managed_kernel
    LINK xray_native_runtime LABELS "native-runtime" TIMEOUT 120)
if(WIN32)
    target_sources(test_native_managed_kernel PRIVATE "${PROJECT_SOURCE_DIR}/src/os/win/thread_win.c")
else()
    find_package(Threads REQUIRED)
    target_sources(test_native_managed_kernel PRIVATE "${PROJECT_SOURCE_DIR}/src/os/unix/thread_unix.c")
    target_link_libraries(test_native_managed_kernel PRIVATE Threads::Threads)
    target_compile_definitions(test_native_managed_kernel PRIVATE _POSIX_C_SOURCE=200809L)
endif()

xray_c_test(test_native_managed_root test_managed_root.c NAME native_managed_root LINK xray_native_runtime
    LABELS "native-runtime" TIMEOUT 120)

set(native_runtime_clients)
xray_c_test(test_native_f64_i64_conversion test_f64_i64_conversion.c NAME native_f64_i64_conversion
    LINK xray_lir_bytecode xray_lir_c xray_native_runtime LABELS "native-runtime" TIMEOUT 120)
if(NOT MSVC)
    target_link_libraries(test_native_f64_i64_conversion PRIVATE m)
endif()
xray_c_test(test_native_atomic_f64 test_atomic_f64.c NAME native_atomic_f64
    LINK xray_lir_bytecode xray_native_runtime LABELS "native-runtime;concurrency" TIMEOUT 120)
if(NOT MSVC)
    target_link_libraries(test_native_atomic_f64 PRIVATE m)
endif()
xray_c_test(test_native_f64_text test_f64_text.c NAME native_f64_text
    LINK xray_lir_bytecode xray_native_runtime LABELS "native-runtime" TIMEOUT 120)
if(NOT MSVC)
    target_link_libraries(test_native_f64_text PRIVATE m)
endif()
xray_c_test(test_native_module_state test_module_state.c
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_module_state.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_capture_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_place.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_channel.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_plan.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_image.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_backing_types.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_map_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_hash_table.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_ops.c" NAME native_module_state_owner
    LABELS "native-runtime" TIMEOUT 120)
if(NOT MSVC)
    target_compile_definitions(test_native_module_state PRIVATE _POSIX_C_SOURCE=200809L)
endif()

xray_c_test(test_native_locations test_locations.c NAME native_location_owner LINK xray_native_runtime
    LABELS "native-runtime" TIMEOUT 120)

add_executable(test_native_execution test_execution.c)
# Standalone kernels still compile their own owner implementation. Complete
# their host storage references from the production archive.
foreach(target test_native_capture_backing test_native_value_plan test_native_managed_status
        test_native_string_backing_ops test_native_backing test_native_module_state)
    target_link_libraries(${target} PRIVATE xray_native_runtime)
endforeach()
target_link_libraries(test_native_execution PRIVATE xray_native_runtime)
target_include_directories(test_native_execution PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_execution PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
xray_strict_warnings(test_native_execution)
add_test(NAME native_execution_scope COMMAND test_native_execution)
set_tests_properties(native_execution_scope PROPERTIES LABELS "native-runtime" TIMEOUT 120)
if(WIN32)
    add_test(NAME native_realpath_projection COMMAND test_native_execution --realpath-projection)
    set_tests_properties(native_realpath_projection PROPERTIES
        LABELS "native-runtime" TIMEOUT 120)
endif()

xray_c_test(test_native_execution_allocations test_execution.c NAME native_execution_string_allocations
    LINK xray_native_runtime DEFINE XR_NATIVE_VALUE_ALLOCATIONS=1 LABELS "native-runtime" TIMEOUT 120)
if(WIN32)
    set_tests_properties(native_execution_string_allocations PROPERTIES PROCESSORS 2)
endif()

add_executable(test_native_runtime_client client.c)
target_link_libraries(test_native_runtime_client PRIVATE xray_native_runtime)
target_include_directories(test_native_runtime_client PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_runtime_client PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
xray_strict_warnings(test_native_runtime_client)

add_test(NAME native_runtime_failure_symbols
    COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/check_failure_symbols.py"
        "$<TARGET_FILE:xray_native_runtime>" "${_native_link_archive}" "$<TARGET_FILE:xray>"
        "${CMAKE_CURRENT_BINARY_DIR}/results-failure-symbols")
set_tests_properties(native_runtime_failure_symbols PROPERTIES LABELS "native-runtime" TIMEOUT 200)

foreach(suite output failures)
    add_test(NAME native_runtime_${suite}
        COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/check_runtime.py"
            --suite ${suite} --client $<TARGET_FILE:test_native_runtime_client>
            --logs "${CMAKE_CURRENT_BINARY_DIR}/results-${suite}")
endforeach()
include("${PROJECT_SOURCE_DIR}/tests/lib/xraytest/generated_c.cmake")
add_test(NAME native_runtime_link_contract
    COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/check_archive_links.py"
        --build "${CMAKE_BINARY_DIR}" --cxx-compiler "${CMAKE_CXX_COMPILER}" ${XRAY_GENERATED_C_ARGS}
        --work "${CMAKE_CURRENT_BINARY_DIR}/results-link-contract")
set_tests_properties(native_runtime_output native_runtime_failures native_runtime_link_contract PROPERTIES
    LABELS "native-runtime" TIMEOUT 120)

add_executable(test_native_clock test_clock.c)
target_link_libraries(test_native_clock PRIVATE xray_lir_bytecode xray_lir_lower xray_lir_c)
target_include_directories(test_native_clock PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_clock PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
xray_strict_warnings(test_native_clock)
add_test(NAME native_clock_scope COMMAND test_native_clock)
set_tests_properties(native_clock_scope PROPERTIES LABELS "native-runtime" TIMEOUT 120)
add_test(NAME native_clock_standalone
    COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/check_runtime.py"
        --suite clock --client "$<TARGET_FILE:test_native_clock>"
        --logs "${CMAKE_CURRENT_BINARY_DIR}/results-clock")
set_tests_properties(native_clock_standalone PROPERTIES LABELS "native-runtime" TIMEOUT 120)

add_test(NAME native_offset_scope COMMAND test_native_clock offset)
set_tests_properties(native_offset_scope PROPERTIES LABELS "native-runtime" TIMEOUT 120)
add_test(NAME native_schedule_scope COMMAND test_native_clock schedule)
set_tests_properties(native_schedule_scope PROPERTIES LABELS "native-runtime" TIMEOUT 120)

# Supply the scheduler test's gated hostname entry point and the real OS
# implementation in the test executable. Production keeps its original symbol.
set(sched_resolver_provider "${PROJECT_SOURCE_DIR}/src/os/os_net_resolve.c")
set_property(SOURCE "${sched_resolver_provider}" PROPERTY COMPILE_DEFINITIONS
    xr_os_resolve_hostname=xr_test_os_resolve_hostname)
if(NOT WIN32)
    set_property(SOURCE "${sched_resolver_provider}" APPEND PROPERTY COMPILE_DEFINITIONS
        _POSIX_C_SOURCE=200809L)
endif()
set(sched_thread_provider "${PROJECT_SOURCE_DIR}/src/os/unix/thread_unix.c")
if(WIN32)
    set(sched_thread_provider "${PROJECT_SOURCE_DIR}/src/os/win/thread_win.c")
endif()
set_property(SOURCE "${sched_thread_provider}" PROPERTY COMPILE_DEFINITIONS
    xr_thread_create_ex=xr_test_thread_create_ex)
add_executable(test_native_sched_tasks test_sched_tasks.c test_sched_resolver.c "${sched_resolver_provider}"
    "${sched_thread_provider}")
target_link_libraries(test_native_sched_tasks PRIVATE xray_native_runtime)
target_include_directories(test_native_sched_tasks PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_sched_tasks PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
xray_strict_warnings(test_native_sched_tasks)
add_test(NAME native_sched_tasks COMMAND test_native_sched_tasks)
set_tests_properties(native_sched_tasks PROPERTIES TIMEOUT 120 LABELS "native-runtime;concurrency")
add_test(NAME native_sched_resolver COMMAND test_native_sched_tasks --resolver)
set_tests_properties(native_sched_resolver PROPERTIES TIMEOUT 120 LABELS "native-runtime;concurrency")
set(sched_connect_provider "${PROJECT_SOURCE_DIR}/src/os/os_net_connect.c")
if(WIN32)
    set(sched_connect_provider "${PROJECT_SOURCE_DIR}/src/os/win/net_connect_win.c")
endif()
set_property(SOURCE "${sched_connect_provider}" PROPERTY COMPILE_DEFINITIONS xr_os_connect_open=xr_test_os_connect_open)
set(sched_listener_provider "${PROJECT_SOURCE_DIR}/src/os/os_net_listener.c")
set_property(SOURCE "${sched_listener_provider}" PROPERTY COMPILE_DEFINITIONS xr_os_listener_open=xr_test_os_listener_open)
set(sched_accept_provider "${PROJECT_SOURCE_DIR}/src/os/os_net_accept.c")
set_property(SOURCE "${sched_accept_provider}" PROPERTY COMPILE_DEFINITIONS
    xr_os_accept_await=xr_test_os_accept_await xr_os_accept_poller_wait=xr_test_os_accept_poller_wait)
set(sched_udp_provider "${PROJECT_SOURCE_DIR}/src/os/os_net_udp.c")
set_property(SOURCE "${sched_udp_provider}" PROPERTY COMPILE_DEFINITIONS xr_os_udp_send=xr_test_os_udp_send)
add_executable(test_native_connect test_native_connect.c test_native_listener.c "${sched_udp_provider}"
    "${sched_listener_provider}" "${sched_connect_provider}" "${sched_accept_provider}")
target_link_libraries(test_native_connect PRIVATE xray_native_runtime)
target_include_directories(test_native_connect PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_connect PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
xray_strict_warnings(test_native_connect)
if(UNIX)
    target_compile_definitions(test_native_connect PRIVATE _POSIX_C_SOURCE=200809L)
    target_sources(test_native_connect PRIVATE test_native_exec_fd.c)
    target_link_libraries(test_native_connect PRIVATE xray_toolchain_process)
endif()
add_test(NAME native_connect COMMAND test_native_connect)
add_test(NAME native_tcp_duplex COMMAND test_native_connect --tcp-duplex)
add_test(NAME native_listener_publication COMMAND test_native_connect --published-listener)
add_test(NAME native_udp_receive_ipv4 COMMAND test_native_connect --udp-receive-v4)
add_test(NAME native_udp_receive_ipv6 COMMAND test_native_connect --udp-receive-v6)
set_tests_properties(native_listener_publication native_udp_receive_ipv4 native_udp_receive_ipv6 PROPERTIES
    TIMEOUT 120 LABELS "native-runtime;concurrency")
set_tests_properties(native_udp_receive_ipv6 PROPERTIES SKIP_RETURN_CODE 77)
set_tests_properties(native_connect native_tcp_duplex PROPERTIES TIMEOUT 120 LABELS "native-runtime;concurrency")
xray_c_test(test_native_udp_multicast test_native_udp_multicast.c NAME native_udp_multicast
    LINK xray_native_runtime LABELS "native-runtime" TIMEOUT 120)
if(NOT MSVC)
    target_compile_definitions(test_native_udp_multicast PRIVATE _POSIX_C_SOURCE=200809L)
endif()
xray_c_test(test_net_readiness test_net_readiness.c NAME native_net_readiness LINK xray_native_runtime
    LABELS "native-runtime;concurrency" TIMEOUT 120)
if(NOT MSVC)
    target_compile_definitions(test_net_readiness PRIVATE _POSIX_C_SOURCE=200809L)
endif()
if(TARGET xray_os_tls_client)
    add_executable(test_os_tls_client test_os_tls_client.c)
    target_include_directories(test_os_tls_client PRIVATE "${PROJECT_SOURCE_DIR}/src")
    if(TARGET xray_native_tls_sdk)
        add_dependencies(test_os_tls_client xray_native_tls_sdk)
        target_include_directories(test_os_tls_client PRIVATE "${PROJECT_SOURCE_DIR}/include" "${OPENSSL_INCLUDE_DIR}")
        target_link_libraries(test_os_tls_client PRIVATE ${XRAY_NATIVE_RUNTIME_LINK_INPUTS})
    else()
        target_link_libraries(test_os_tls_client PRIVATE xray_native_tls_client)
    endif()
    set_target_properties(test_os_tls_client PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    xray_strict_warnings(test_os_tls_client)
    add_test(NAME native_tls_client COMMAND ${XRAY_PYTHON}
        "${CMAKE_CURRENT_SOURCE_DIR}/test_os_tls_client.py" $<TARGET_FILE:test_os_tls_client>)
    set_tests_properties(native_tls_client PROPERTIES TIMEOUT 120 LABELS "native-runtime")
endif()
# The thread limit scaled down to 64, growing by 64 up to 256: one call past
# the first limit stalls until the limit grows, without thousands of threads.
add_test(NAME native_sched_blocking_scaled COMMAND test_native_sched_tasks --blocking-scaled-growth)
set_tests_properties(native_sched_blocking_scaled PROPERTIES TIMEOUT 120 LABELS "native-runtime;concurrency"
    PASS_REGULAR_EXPRESSION "^scaled blocking growth: 65 blocked calls, 66 concurrent executor threads\n$")
add_test(NAME native_sched_task_exit COMMAND "${XRAY_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/test_sched_task_exit.py"
    "$<TARGET_FILE:test_native_sched_tasks>")
set_tests_properties(native_sched_task_exit PROPERTIES TIMEOUT 120 LABELS "native-runtime;concurrency")

xray_c_test(test_native_channel_endpoints test_channel_endpoints.c test_channel_rendezvous.c
    test_channel_task_wait.c test_channel_timeout.c test_channel_i64_suspend.c test_channel_byte_suspend.c
    NAME native_channel_endpoints LINK xray_native_runtime LABELS "native-runtime" TIMEOUT 120)

xray_c_test(test_native_sched_timers test_sched_timers.c NAME native_sched_timers LINK xray_native_runtime
    LABELS "native-runtime" TIMEOUT 120)

if(WIN32)
    # The Unix runtime already carries the process and pipe providers.
    add_library(native_test_process STATIC "${PROJECT_SOURCE_DIR}/src/os/win/proc_win.c"
        "${PROJECT_SOURCE_DIR}/src/os/win/pipe_win.c")
    target_include_directories(native_test_process PRIVATE "${PROJECT_SOURCE_DIR}/src")
    foreach(target test_native_clock test_native_host_directory test_native_execution test_native_execution_allocations
            test_native_sched_tasks test_native_channel_endpoints test_native_managed_root
            test_native_host_pipe_wait test_native_host_process test_native_sched_timers test_native_f64_i64_conversion)
        target_link_libraries(${target} PRIVATE native_test_process)
    endforeach()
endif()
# These forged inputs violate compiler proofs. Run each in its own process
# and require its precise invariant diagnostic, including under sanitizers.
if(XR_XIR_PARANOID)
    function(xray_proven_rejections target count)
        add_test(NAME ${target}_proof_rejections COMMAND ${XRAY_PYTHON}
            "${CMAKE_CURRENT_SOURCE_DIR}/check_proven_rejections.py" "$<TARGET_FILE:${target}>" ${count})
        set_tests_properties(${target}_proof_rejections PROPERTIES LABELS "native-runtime" TIMEOUT 120)
    endfunction()
    xray_proven_rejections(test_native_backing 13)
    xray_proven_rejections(test_native_class_identity 7)
    xray_proven_rejections(test_native_value_plan 11)
    xray_proven_rejections(test_native_connect 11)
    if(TARGET test_os_tls_client)
        xray_proven_rejections(test_os_tls_client 3)
    endif()
    xray_proven_rejections(test_native_module_state 15)
    xray_proven_rejections(test_lir_state_projection 1)
    xray_proven_rejections(test_lir_value_image 357)
    xray_proven_rejections(test_lir_value_layout 43)
    xray_proven_rejections(test_xir_channel_select 2)
    xray_proven_rejections(test_native_execution 8)
    xray_proven_rejections(test_native_sched_tasks 3)
endif()

# Each case states its processor count: one unless it asks for more before
# its first task. Without this the count would follow the host's CPUs.
get_property(native_runtime_tests DIRECTORY PROPERTY TESTS)
set_property(TEST ${native_runtime_tests} APPEND PROPERTY ENVIRONMENT "XRAY_WORKERS=1")

add_test(NAME native_execution_pipe_workers COMMAND test_native_execution --pipe-workers)
set_tests_properties(native_execution_pipe_workers PROPERTIES LABELS "native-runtime;concurrency"
    TIMEOUT 120 ENVIRONMENT "XRAY_WORKERS=4")
