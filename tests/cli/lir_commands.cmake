# Projects, packages, moved compilers, large programs and the options of `build`.
xray_script_test(project_commands "lir;vm;native" tests/cli/run_projects.py
    ARGS --binary $<TARGET_FILE:xray> --output ${PROJECT_BINARY_DIR}/projects
        --runtime-library "${_native_link_archive}"
    TIMEOUT 180 PROCESSORS 2)

# Files, streams, processes and blocking calls, seen from outside of the program.
xray_script_test(host_programs "lir;vm;native;concurrency" tests/host/run_host.py
    ARGS --binary $<TARGET_FILE:xray> --output ${PROJECT_BINARY_DIR}/host
    TIMEOUT 240 PROCESSORS 2)

# The same where the system limits the threads and the processors of the program. A
# sanitizer has threads of its own.
if((WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND NOT ENABLE_ASAN AND NOT ENABLE_SANITIZERS AND NOT ENABLE_TSAN
        AND NOT ENABLE_MSAN)
    xray_script_test(host_limits "lir;vm;native;concurrency" tests/host/run_host.py
        ARGS --binary $<TARGET_FILE:xray> --output ${PROJECT_BINARY_DIR}/host-limits --limits
        TIMEOUT 240 PROCESSORS 4 SKIP_RETURN_CODE 77)
endif()

# The same on a system that refuses threads or does not answer a name lookup. A library
# stands in for the system, which a sanitizer does already for the same functions.
if(NOT WIN32 AND NOT ENABLE_ASAN AND NOT ENABLE_SANITIZERS AND NOT ENABLE_TSAN AND NOT ENABLE_MSAN)
    add_library(hostfault SHARED ${PROJECT_SOURCE_DIR}/tests/host/hostfault.c)
    target_link_libraries(hostfault PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    xray_script_test(host_faults "lir;vm;native;concurrency" tests/host/run_host.py
        ARGS --binary $<TARGET_FILE:xray> --output ${PROJECT_BINARY_DIR}/host-faults
            --faults $<TARGET_FILE:hostfault>
        TIMEOUT 240 PROCESSORS 4)
endif()

# crypto.encrypt draws a fresh IV, so its output is opened by an independent
# AES-256-CBC instead of being compared with a fixed expectation.
xray_script_test(test_crypto_aead_interop "lir;native;stdlib" tests/cli/run_crypto_aead_interop.py
    ARGS --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR} --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/crypto-aead-interop)

# The thread identity fixture is a C function built on POSIX thread keys.
if(NOT WIN32)
    xray_script_test(test_lir_cli_pinned_threads "lir;native;concurrency" tests/cli/run_pinned_threads.py
        ARGS $<TARGET_FILE:xray> ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/pinned_threads "${CMAKE_C_COMPILER}"
        TIMEOUT 180 PROCESSORS 2)
endif()

# Sanitizers own the fault signals, so under them the overflow report is theirs.
if(NOT ENABLE_ASAN AND NOT ENABLE_SANITIZERS AND NOT ENABLE_TSAN AND NOT ENABLE_MSAN)
    xray_script_test(test_lir_cli_stack_overflow "lir;native;vm;concurrency" tests/cli/run_stack_overflow.py
        ARGS --binary $<TARGET_FILE:xray> --output ${PROJECT_BINARY_DIR}/lir-cli-stack-overflow
            --compiler "${CMAKE_C_COMPILER}"
        TIMEOUT 300 PROCESSORS 2)
endif()

if(_XRAY_STDLIB_PRODUCER_RUNNABLE)
    function(xray_add_task_probe target fixture observer)
        set(probe_dir "${PROJECT_BINARY_DIR}/task-frame-probe/${fixture}/$<CONFIG>")
        set(source "${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/${fixture}.xr")
        add_custom_command(OUTPUT "${probe_dir}/task_program.inc"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${probe_dir}"
            COMMAND $<TARGET_FILE:xray> build -c "${source}" -o "${probe_dir}/task_program.inc"
            DEPENDS xray "${source}" VERBATIM)
        add_executable(${target} "${PROJECT_SOURCE_DIR}/tests/cli/${observer}" "${probe_dir}/task_program.inc")
        target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/include" "${probe_dir}")
        target_link_libraries(${target} PRIVATE xray_native_runtime)
    endfunction()
    xray_add_task_probe(test_native_task_frame_counts task_await/root_scalar_adapter task_frame_probe.c)
    add_test(NAME test_native_task_frame_counts COMMAND test_native_task_frame_counts)
    # The first await must find its task unfinished: with more processors
    # another worker may run it to completion before the root gets there.
    set_tests_properties(test_native_task_frame_counts PROPERTIES TIMEOUT 120 LABELS "lir;native"
        ENVIRONMENT "XRAY_WORKERS=1")

    xray_add_task_probe(test_native_task_frame_memory suspended_task_memory task_frame_memory_probe.c)
    target_include_directories(test_native_task_frame_memory PRIVATE "${PROJECT_SOURCE_DIR}/src")
    add_test(NAME test_native_task_frame_memory COMMAND test_native_task_frame_memory)
    # The bill read around the spawn must hold only the spawn's own record:
    # with more processors the spawn may also start a runner on that bill.
    set_tests_properties(test_native_task_frame_memory PROPERTIES TIMEOUT 120 LABELS "lir;native"
        ENVIRONMENT "XRAY_WORKERS=1")

    xray_add_task_probe(test_native_map_value_growth map_value_growth map_value_growth_probe.c)
    target_include_directories(test_native_map_value_growth PRIVATE "${PROJECT_SOURCE_DIR}/src")
    add_test(NAME test_native_map_value_growth COMMAND test_native_map_value_growth)
    set_tests_properties(test_native_map_value_growth PROPERTIES TIMEOUT 120 LABELS "lir;native")

    xray_add_task_probe(test_native_channel_ready_frames channel_blocking/buffered_drain channel_frame_probe.c)
    xray_add_task_probe(test_native_channel_pending_frames channel_blocking/rendezvous channel_frame_probe.c)
    target_compile_definitions(test_native_channel_pending_frames PRIVATE XR_CHANNEL_EXPECT_PENDING=1)
    add_test(NAME test_native_channel_ready_frames COMMAND test_native_channel_ready_frames)
    add_test(NAME test_native_channel_pending_frames COMMAND test_native_channel_pending_frames)
    set_tests_properties(test_native_channel_ready_frames test_native_channel_pending_frames
        PROPERTIES TIMEOUT 120 LABELS "lir;native")
    # Both sides must park: with more processors the producer may already
    # wait in its send when the root receives, and that receive spills nothing.
    set_tests_properties(test_native_channel_pending_frames PROPERTIES ENVIRONMENT "XRAY_WORKERS=1")

    xray_add_task_probe(test_native_checked_channel_rollback channel_select/guarded_channel_fault channel_checked_fault_probe.c)
    target_include_directories(test_native_checked_channel_rollback PRIVATE "${PROJECT_SOURCE_DIR}/src")
    # The bill and the armed failure belong to the whole execution: with more
    # processors the root may allocate beside the refused constructor.
    foreach(fault IN ITEMS frame allocation projection)
        add_test(NAME test_native_checked_channel_${fault} COMMAND test_native_checked_channel_rollback ${fault})
        set_tests_properties(test_native_checked_channel_${fault} PROPERTIES TIMEOUT 120 LABELS "lir;native"
            ENVIRONMENT "XRAY_WORKERS=1"
            PASS_REGULAR_EXPRESSION "failure observed[^~]*XR_RUN_" FAIL_REGULAR_EXPRESSION "^[0-9]+: |\n[0-9]+: ")
    endforeach()

    xray_add_task_probe(test_native_sleep_capture_rollback task_await/guarded_sleep_captures task_sleep_capture_probe.c)
    target_include_directories(test_native_sleep_capture_rollback PRIVATE "${PROJECT_SOURCE_DIR}/src")
    add_test(NAME test_native_sleep_capture_rollback COMMAND test_native_sleep_capture_rollback)
    set_tests_properties(test_native_sleep_capture_rollback PROPERTIES TIMEOUT 120 LABELS "lir;native"
        PASS_REGULAR_EXPRESSION "failure observed[^~]*XR_RUN_6002: value operation rejected"
        FAIL_REGULAR_EXPRESSION "^[0-9]+: |\n[0-9]+: ")

    xray_add_task_probe(test_native_task_string_resume task_await/live_string task_string_probe.c)
    xray_add_task_probe(test_native_task_string_unwind task_await/panic_string task_string_probe.c)
    target_compile_definitions(test_native_task_string_unwind PRIVATE XR_TASK_EXPECT_UNWIND=1)
    add_test(NAME test_native_task_string_ownership
        COMMAND ${XRAY_PYTHON} -X utf8 "${PROJECT_SOURCE_DIR}/tests/cli/task_string_probe.py"
            $<TARGET_FILE:test_native_task_string_resume> $<TARGET_FILE:test_native_task_string_unwind>)
    # The counts expect every await to suspend: with more processors the
    # awaited task may finish first, and that await moves nothing.
    set_tests_properties(test_native_task_string_ownership PROPERTIES TIMEOUT 120 LABELS "lir;native"
        ENVIRONMENT "XRAY_WORKERS=1")
endif()
