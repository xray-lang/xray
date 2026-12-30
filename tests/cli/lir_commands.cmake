add_test(NAME test_cli_task_discard_types
    COMMAND $<TARGET_FILE:xray> check ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/task_discard_types.xr)
add_test(NAME test_cli_task_discard_format
    COMMAND $<TARGET_FILE:xray> fmt --check ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/task_discard_types.xr)
set_tests_properties(test_cli_task_discard_types test_cli_task_discard_format PROPERTIES TIMEOUT 30 LABELS "cli;frontend;checked")

add_test(NAME test_cli_task_local_provide_format
    COMMAND $<TARGET_FILE:xray> fmt --check ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/task_local_provide_format.xr)
set_tests_properties(test_cli_task_local_provide_format PROPERTIES TIMEOUT 30 LABELS "cli;frontend;coroutine")

add_test(NAME test_cli_channel_endpoint_types
    COMMAND $<TARGET_FILE:xray> check ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/channel_endpoints.xr)
set_tests_properties(test_cli_channel_endpoint_types PROPERTIES TIMEOUT 30 LABELS "cli;frontend;checked")

add_test(NAME test_lir_cli_commands
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_commands.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-commands
        --runtime-library "${_native_link_archive}")
set_tests_properties(test_lir_cli_commands PROPERTIES
    TIMEOUT 180 PROCESSORS 1 RUN_SERIAL TRUE LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_overflow_checks
    COMMAND ${XRAY_PYTHON} -B -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_overflow_checks.py
        $<TARGET_FILE:xray> ${PROJECT_BINARY_DIR})
set_tests_properties(test_lir_cli_overflow_checks PROPERTIES TIMEOUT 300 PROCESSORS 1
    LABELS "cli;lir;vm;native;numeric")

add_test(NAME test_lir_cli_comptime_modules
    COMMAND ${XRAY_PYTHON} -B -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_comptime_modules.py
        $<TARGET_FILE:xray> ${PROJECT_SOURCE_DIR}/stdlib ${PROJECT_BINARY_DIR}/comptime-modules)
set_tests_properties(test_lir_cli_comptime_modules PROPERTIES TIMEOUT 300 LABELS "cli;lir;vm;comptime")

add_test(NAME test_lir_cli_throws_cleanup
    COMMAND ${XRAY_PYTHON} -B -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/test_throws_cleanup.py
        $<TARGET_FILE:xray> ${PROJECT_BINARY_DIR})
set_tests_properties(test_lir_cli_throws_cleanup PROPERTIES TIMEOUT 180 LABELS "cli;lir;vm;native;ownership")

add_test(NAME test_cli_forwarded_ref_callback
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/test_forwarded_ref_callback.py
        $<TARGET_FILE:xray> ${PROJECT_SOURCE_DIR}/tests/unit/xir/p11_ctfe_reference/fixtures/ref_closure_generic_context.xr)
set_tests_properties(test_cli_forwarded_ref_callback PROPERTIES TIMEOUT 90 LABELS "cli;xir;ctfe;native;ownership")

add_test(NAME test_lir_cli_effects
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_commands.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-commands --effects-only)
set_tests_properties(test_lir_cli_effects PROPERTIES
    TIMEOUT 60 PROCESSORS 1 LABELS "cli;effects;frontend;regression")

add_test(NAME test_lir_cli_json_scalar
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_commands.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-commands --json-scalar-only)
set_tests_properties(test_lir_cli_json_scalar PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_module_state
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_module_state.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-module-state)
set_tests_properties(test_lir_cli_module_state PROPERTIES
    TIMEOUT 180 PROCESSORS 1 RUN_SERIAL TRUE LABELS "cli;lir;native;ownership")

add_test(NAME test_stdlib_data_seed_replay
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/fuzz/replay_stdlib_data_seeds.py
        --vm-runner $<TARGET_FILE:lir_vm_run> --output ${PROJECT_BINARY_DIR}/stdlib-data-seed-replay)
set_tests_properties(test_stdlib_data_seed_replay PROPERTIES TIMEOUT 140 LABELS "cli;stdlib;security;vm")

add_test(NAME test_lir_cli_array_native
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_array_native.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-array-native)
set_tests_properties(test_lir_cli_array_native PROPERTIES
    TIMEOUT 180 PROCESSORS 2 RUN_SERIAL TRUE LABELS "cli;lir;native;ownership")
if(WIN32)
    # Match the additional 90 seconds for compiling the XML fixture.
    set_property(TEST test_lir_cli_array_native PROPERTY TIMEOUT 270)
endif()

add_test(NAME test_lir_cli_guarded_unit_call
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/guarded_unit_call --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-guarded-unit-call)
set_tests_properties(test_lir_cli_guarded_unit_call PROPERTIES
    TIMEOUT 60 PROCESSORS 2 LABELS "cli;lir;native;ownership;concurrency")

add_test(NAME test_lir_cli_inline_class_array_push
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/inline_class_array_push --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-inline-class-array-push)
set_tests_properties(test_lir_cli_inline_class_array_push PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_class_array_set
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/class_array_set --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-class-array-set)
set_tests_properties(test_lir_cli_class_array_set PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_class_field_edits
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/class_field_edits --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-class-field-edits)
set_tests_properties(test_lir_cli_class_field_edits PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_nullable_edits
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/nullable_edits --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-nullable-edits)
set_tests_properties(test_lir_cli_nullable_edits PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_nested_array
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/nested_array --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-nested-array)
set_tests_properties(test_lir_cli_nested_array PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_ordered_record_map
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/ordered_record_map --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-ordered-record-map)
set_tests_properties(test_lir_cli_ordered_record_map PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_string_slice
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_string_slice.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-string-slice)
set_tests_properties(test_lir_cli_string_slice PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_string_index_of
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_string_index_of.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-string-index-of)
set_tests_properties(test_lir_cli_string_index_of PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_integer_bits
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/integer_bits --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-integer-bits)
set_tests_properties(test_lir_cli_integer_bits PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native")

# One print joins its arguments with single spaces into one written line.
add_test(NAME test_lir_cli_print_line
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/print_line --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-print-line)
set_tests_properties(test_lir_cli_print_line PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native")

add_test(NAME test_lir_cli_wide_calls
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/wide_calls --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-wide-calls)
set_tests_properties(test_lir_cli_wide_calls PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native")

add_test(NAME test_lir_cli_datetime_parse
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/datetime_parse --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-datetime-parse)
set_tests_properties(test_lir_cli_datetime_parse PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;stdlib")

# The zone is a POSIX TZ rule, which only the POSIX C libraries read.
if(NOT WIN32)
    add_test(NAME test_lir_cli_datetime_local
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
            --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
            --fixtures tests/fixtures/lir_cli/datetime_local --compiler "${CMAKE_C_COMPILER}"
            --output ${PROJECT_BINARY_DIR}/lir-cli-datetime-local)
    set_tests_properties(test_lir_cli_datetime_local PROPERTIES
        TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;stdlib")
endif()

# crypto.encrypt draws a fresh IV, so its output is opened by an independent
# AES-256-CBC instead of being compared with a fixed expectation.
add_test(NAME test_crypto_aead_interop
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_crypto_aead_interop.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR} --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/crypto-aead-interop)
set_tests_properties(test_crypto_aead_interop PROPERTIES
    TIMEOUT 300 PROCESSORS 1 LABELS "cli;lir;native;stdlib")

add_test(NAME test_lir_cli_math_rounding
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/math_rounding --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-math-rounding)
set_tests_properties(test_lir_cli_math_rounding PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native")

add_test(NAME test_lir_cli_comptime_objects
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/comptime_objects --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-comptime-objects)
set_tests_properties(test_lir_cli_comptime_objects PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;ctfe;native")

add_test(NAME test_lir_cli_assertions
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_assertions.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-assertions)
set_tests_properties(test_lir_cli_assertions PROPERTIES
    TIMEOUT 180 PROCESSORS 1 RUN_SERIAL TRUE LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_nosuspend_packages
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_nosuspend_packages.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-commands/nosuspend-packages
        --compiler "${CMAKE_C_COMPILER}")
set_tests_properties(test_lir_cli_nosuspend_packages PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;packages")

add_test(NAME test_lir_cli_shared_loan_suspend
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/shared_loan_suspend --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-shared-loan-suspend)
set_tests_properties(test_lir_cli_shared_loan_suspend PROPERTIES TIMEOUT 90 LABELS "cli;ownership;concurrency")
foreach(case local_view dead_module_view local_ref pure_callback_storage)
    add_test(NAME test_xir_shared_loan_suspend_${case}
        COMMAND $<TARGET_FILE:xray> check
            ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/shared_loan_suspend/positive/${case}.xr)
    set_tests_properties(test_xir_shared_loan_suspend_${case} PROPERTIES TIMEOUT 30 LABELS "cli;ownership;concurrency")
endforeach()

add_test(NAME test_lir_cli_invoke_try_assert
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-invoke-try-assert)
set_tests_properties(test_lir_cli_invoke_try_assert PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_invoke_try_propagate
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/invoke_try_propagate
        --output ${PROJECT_BINARY_DIR}/lir-cli-invoke-try-propagate)
set_tests_properties(test_lir_cli_invoke_try_propagate PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_json_parse_numbers
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/json_parse_numbers
        --output ${PROJECT_BINARY_DIR}/lir-cli-json-parse-numbers)
set_tests_properties(test_lir_cli_json_parse_numbers PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;stdlib;regression")

add_test(NAME test_lir_cli_base64_public
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/base64_public
        --output ${PROJECT_BINARY_DIR}/lir-cli-base64-public)
set_tests_properties(test_lir_cli_base64_public PROPERTIES
    TIMEOUT 120 PROCESSORS 1 LABELS "cli;lir;native;stdlib;regression")

add_test(NAME test_lir_cli_encoding_public
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/encoding_public
        --output ${PROJECT_BINARY_DIR}/lir-cli-encoding-public)
set_tests_properties(test_lir_cli_encoding_public PROPERTIES
    TIMEOUT 120 PROCESSORS 1 LABELS "cli;lir;native;stdlib;regression")

add_test(NAME test_lir_cli_compress_writers
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/compress_writers
        --output ${PROJECT_BINARY_DIR}/lir-cli-compress-writers)
set_tests_properties(test_lir_cli_compress_writers PROPERTIES
    TIMEOUT 120 PROCESSORS 1 LABELS "cli;lir;native;stdlib;regression")

add_test(NAME test_lir_cli_compress_readers
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/compress_readers
        --output ${PROJECT_BINARY_DIR}/lir-cli-compress-readers)
set_tests_properties(test_lir_cli_compress_readers PROPERTIES
    TIMEOUT 120 PROCESSORS 1 LABELS "cli;lir;native;stdlib;regression")

# Protocol rules of the network modules, with expectations taken from their RFCs,
# and the form of a log record.
foreach(module cluster http http2 log ws)
    add_test(NAME test_lir_cli_${module}_protocol
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
            --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
            --fixtures tests/fixtures/lir_cli/${module}_protocol
            --output ${PROJECT_BINARY_DIR}/lir-cli-${module}-protocol)
    set_tests_properties(test_lir_cli_${module}_protocol PROPERTIES
        TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;stdlib;net;regression")
endforeach()

add_test(NAME test_lir_cli_cluster_registered_tasks
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/cluster_registered_tasks --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-cluster-registered-tasks)
set_tests_properties(test_lir_cli_cluster_registered_tasks PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;stdlib;concurrency")

add_test(NAME test_lir_cli_json_parse_bool
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/json_parse_scalar_values/bool
        --output ${PROJECT_BINARY_DIR}/lir-cli-json-parse-bool)
set_tests_properties(test_lir_cli_json_parse_bool PROPERTIES
    TIMEOUT 120 PROCESSORS 1 LABELS "cli;lir;native;stdlib;regression")

add_test(NAME test_lir_cli_json_parse_string
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/json_parse_scalar_values/string
        --output ${PROJECT_BINARY_DIR}/lir-cli-json-parse-string)
set_tests_properties(test_lir_cli_json_parse_string PROPERTIES
    TIMEOUT 120 PROCESSORS 1 LABELS "cli;lir;native;stdlib;regression")

add_test(NAME test_lir_cli_invoke_try_optional
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/invoke_try_optional --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-invoke-try-optional)
set_tests_properties(test_lir_cli_invoke_try_optional PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_invoke_managed_string
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/invoke_managed_string --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-invoke-managed-string)
set_tests_properties(test_lir_cli_invoke_managed_string PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_invoke_owned_array
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/invoke_owned_array --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-invoke-owned-array)
set_tests_properties(test_lir_cli_invoke_owned_array PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_invoke_string_argument
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/invoke_string_argument --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-invoke-string-argument)
set_tests_properties(test_lir_cli_invoke_string_argument PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_invoke_class_argument
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/invoke_class_argument --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-invoke-class-argument)
set_tests_properties(test_lir_cli_invoke_class_argument PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_invoke_catch
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/invoke_catch --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-invoke-catch)
set_tests_properties(test_lir_cli_invoke_catch PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_invoke_catch_local
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/invoke_catch_local --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-invoke-catch-local)
set_tests_properties(test_lir_cli_invoke_catch_local PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_invoke_borrowed_slice
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/invoke_borrowed_slice --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-invoke-borrowed-slice)
set_tests_properties(test_lir_cli_invoke_borrowed_slice PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_invoke_strict_utf8
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/invoke_strict_utf8 --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-invoke-strict-utf8)
set_tests_properties(test_lir_cli_invoke_strict_utf8 PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_lossy_utf8
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/lossy_utf8 --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-lossy-utf8)
set_tests_properties(test_lir_cli_lossy_utf8 PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_class_optional_i64
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/class_optional_i64 --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-class-optional-i64)
set_tests_properties(test_lir_cli_class_optional_i64 PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_identity_free_homes
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/identity_free_homes --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-identity-free-homes)
set_tests_properties(test_lir_cli_identity_free_homes PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_class_string_fields
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/class_string_fields --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-class-string-fields)
set_tests_properties(test_lir_cli_class_string_fields PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_class_method_calls
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/class_method_calls --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-class-method-calls)
set_tests_properties(test_lir_cli_class_method_calls PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_f64_try_parse
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/f64_try_parse --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-f64-try-parse)
set_tests_properties(test_lir_cli_f64_try_parse PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_bool_try_parse
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/bool_try_parse --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-bool-try-parse)
set_tests_properties(test_lir_cli_bool_try_parse PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_number_parse
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/number_parse --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-number-parse)
set_tests_properties(test_lir_cli_number_parse PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_string_test
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/string_test --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-string-test)
set_tests_properties(test_lir_cli_string_test PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_string_last_index_of
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/string_last_index_of --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-string-last-index-of)
set_tests_properties(test_lir_cli_string_last_index_of PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_rune_equality
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/rune_equality --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-rune-equality)
set_tests_properties(test_lir_cli_rune_equality PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native")

add_test(NAME test_lir_cli_string_order
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/string_order --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-string-order)
set_tests_properties(test_lir_cli_string_order PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_string_replace
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/string_replace --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-string-replace)
set_tests_properties(test_lir_cli_string_replace PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_string_regex
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/string_regex --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-string-regex)
set_tests_properties(test_lir_cli_string_regex PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_literal_uses
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/literal_uses --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-literal-uses)
set_tests_properties(test_lir_cli_literal_uses PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

# A numeric literal takes the type of the other operand, whatever type the
# surrounding declaration, argument or comparison expects.
add_test(NAME test_lir_cli_literal_operand_type
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/literal_operand_type --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-literal-operand-type)
set_tests_properties(test_lir_cli_literal_operand_type PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native")

add_test(NAME test_lir_cli_module_const_escape
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/module_const_escape --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-module-const-escape)
set_tests_properties(test_lir_cli_module_const_escape PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;concurrency;lir;native;ownership")

add_test(NAME test_lir_cli_array_capacity
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/array_capacity --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-array-capacity)
set_tests_properties(test_lir_cli_array_capacity PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_struct_align
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/struct_align --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-struct-align)
set_tests_properties(test_lir_cli_struct_align PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR
   (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND XR_XIR_POSIX_SDK_ARCHITECTURE))
    add_test(NAME test_lir_cli_host_temp_directory
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
            --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
            --fixtures tests/fixtures/lir_cli/host_temp_directory --compiler "${CMAKE_C_COMPILER}"
            --output ${PROJECT_BINARY_DIR}/lir-cli-host-temp-directory)
    set_tests_properties(test_lir_cli_host_temp_directory PROPERTIES
        TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;host")

    add_test(NAME test_lir_cli_host_temp_file
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
            --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
            --fixtures tests/fixtures/lir_cli/host_temp_file --compiler "${CMAKE_C_COMPILER}"
            --output ${PROJECT_BINARY_DIR}/lir-cli-host-temp-file)
    set_tests_properties(test_lir_cli_host_temp_file PROPERTIES
        TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;host")
endif()
if((WIN32 AND XR_TARGET_ARCH MATCHES "^(x86_64|AMD64|amd64)$") OR XR_XIR_POSIX_SDK_ARCHITECTURE)
    add_test(NAME test_lir_cli_host_links
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
            --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
            --fixtures tests/fixtures/lir_cli/host_links --compiler "${CMAKE_C_COMPILER}"
            --output ${PROJECT_BINARY_DIR}/lir-cli-host-links)
    set_tests_properties(test_lir_cli_host_links PROPERTIES
        TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;host")
endif()

add_test(NAME test_lir_cli_top_const_narrow
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/top_const_narrow --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-top-const-narrow)
set_tests_properties(test_lir_cli_top_const_narrow PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;narrowing")

add_test(NAME test_lir_cli_host_method_import
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/host_method_import --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-host-method-import)
set_tests_properties(test_lir_cli_host_method_import PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_cli_method_import_visibility
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_method_import_visibility_tests.py
        --binary $<TARGET_FILE:xray> --output ${PROJECT_BINARY_DIR}/method-import-visibility)
set_tests_properties(test_cli_method_import_visibility PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;ownership")

foreach(profile IN ITEMS class_enum_field struct_enum_field enum_equality enum_fallback tuple_subscript
        const_initializers)
    add_test(NAME test_lir_cli_${profile}
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
            --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
            --fixtures tests/fixtures/lir_cli/${profile} --compiler "${CMAKE_C_COMPILER}"
            --output ${PROJECT_BINARY_DIR}/lir-cli-${profile})
    set_tests_properties(test_lir_cli_${profile} PROPERTIES
        TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")
endforeach()

foreach(defer_profile IN ITEMS sync source propagation panic caught task_exit)
    add_test(NAME test_lir_cli_defer_${defer_profile}
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
            --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
            --fixtures tests/fixtures/lir_cli/invoke_defer/${defer_profile} --compiler "${CMAKE_C_COMPILER}"
            --output ${PROJECT_BINARY_DIR}/lir-cli-defer-${defer_profile})
    set_tests_properties(test_lir_cli_defer_${defer_profile} PROPERTIES
        TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")
endforeach()

# Every panic ends its process at the fault. Spread the independent programs
# across three tests with the same per-test budget. The runner checks the
# complete manifest against the source files before applying --case filters.
file(GLOB panic_sources CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/recovery_boundary/*.xr")
set(panic_shard 0)
foreach(source IN LISTS panic_sources)
    get_filename_component(case_name "${source}" NAME_WE)
    list(APPEND panic_args_${panic_shard} --case "${case_name}")
    math(EXPR panic_shard "(${panic_shard} + 1) % 3")
endforeach()
foreach(panic_shard RANGE 0 2)
    set(panic_suite test_lir_cli_recovery_boundary)
    if(panic_shard)
        string(APPEND panic_suite "_${panic_shard}")
    endif()
    add_test(NAME ${panic_suite}
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
            --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
            --fixtures tests/fixtures/lir_cli/recovery_boundary --compiler "${CMAKE_C_COMPILER}"
            --output ${PROJECT_BINARY_DIR}/lir-cli-recovery-boundary-${panic_shard}
            ${panic_args_${panic_shard}})
    set_tests_properties(${panic_suite} PROPERTIES
        TIMEOUT 180 COST 105 PROCESSORS 1 LABELS "cli;lir;native;ownership")
    unset(panic_args_${panic_shard})
endforeach()

add_test(NAME test_lir_cli_recovery_aggregates
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/recovery_aggregates --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-recovery-aggregates)
set_tests_properties(test_lir_cli_recovery_aggregates PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_invoke_init_root
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/invoke_init_root --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-invoke-init-root)
set_tests_properties(test_lir_cli_invoke_init_root PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_string_byte_length
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_string_byte_length.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-string-byte-length)
set_tests_properties(test_lir_cli_string_byte_length PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_host_path
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_host_path.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-host-path)
set_tests_properties(test_lir_cli_host_path PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_host_io_faults
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_host_io_faults.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-host-io-faults)
set_tests_properties(test_lir_cli_host_io_faults PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_host_directory
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_host_directory.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-host-directory)
set_tests_properties(test_lir_cli_host_directory PROPERTIES
    TIMEOUT 180 PROCESSORS 2 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_host_pipe
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_host_pipe.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-host-pipe)
set_tests_properties(test_lir_cli_host_pipe PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_process_lifecycle
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_process_lifecycle.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-process-lifecycle)
set_tests_properties(test_lir_cli_process_lifecycle PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_host_file_write
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_host_file_write.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-host-file-write)
set_tests_properties(test_lir_cli_host_file_write PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_target_platform
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_target_platform.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --output ${PROJECT_BINARY_DIR}/lir-cli-target-platform)
set_tests_properties(test_lir_cli_target_platform PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_host_environment
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_host_environment.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --compiler "${CMAKE_C_COMPILER}" --output ${PROJECT_BINARY_DIR}/lir-cli-host-environment)
set_tests_properties(test_lir_cli_host_environment PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_process_exit
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_process_exit.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --compiler "${CMAKE_C_COMPILER}" --compiler-id "${CMAKE_C_COMPILER_ID}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-process-exit)
set_tests_properties(test_lir_cli_process_exit PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_regex_unicode
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_regex_unicode.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --compiler "${CMAKE_C_COMPILER}" --output ${PROJECT_BINARY_DIR}/lir-cli-regex-unicode)
set_tests_properties(test_lir_cli_regex_unicode PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;stdlib")

add_test(NAME test_lir_cli_enum_managed_payload
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/enum_managed_payload --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-enum-managed-payload)
set_tests_properties(test_lir_cli_enum_managed_payload PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership")

add_test(NAME test_lir_cli_enum_managed_error
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/enum_managed_error --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-enum-managed-error)
set_tests_properties(test_lir_cli_enum_managed_error PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership;errors")

add_test(NAME test_lir_cli_enum_error_union
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/enum_error_union --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-enum-error-union)
set_tests_properties(test_lir_cli_enum_error_union PROPERTIES
    TIMEOUT 180 PROCESSORS 1 LABELS "cli;lir;native;ownership;errors")

add_test(NAME test_lir_cli_readme_tasks
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/test_readme_copy.py
        --root ${PROJECT_SOURCE_DIR} --binary $<TARGET_FILE:xray>
        --output ${PROJECT_BINARY_DIR}/readme-tasks)
set_tests_properties(test_lir_cli_readme_tasks PROPERTIES TIMEOUT 120 LABELS "cli;lir;native;coroutine")

add_test(NAME test_lir_cli_channel_local
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/channel_local --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-channel-local)
set_tests_properties(test_lir_cli_channel_local PROPERTIES TIMEOUT 90 LABELS "cli;lir;native;concurrency")

add_test(NAME test_lir_cli_channel_blocking
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/channel_blocking --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-channel-blocking)
set_tests_properties(test_lir_cli_channel_blocking PROPERTIES TIMEOUT 90 LABELS "cli;lir;native;concurrency")

add_test(NAME test_lir_cli_channel_select
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/channel_select --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-channel-select)
set_tests_properties(test_lir_cli_channel_select PROPERTIES TIMEOUT 90 LABELS "cli;lir;native;concurrency")

if(WIN32 OR UNIX)
    add_test(NAME test_lir_cli_host_blocking
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_host_blocking.py
            $<TARGET_FILE:xray> ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/host_blocking)
    set_tests_properties(test_lir_cli_host_blocking PROPERTIES TIMEOUT 120 LABELS "cli;lir;native;concurrency")
endif()

add_test(NAME test_lir_cli_channel_timeout
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/channel_timeout --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-channel-timeout)
set_tests_properties(test_lir_cli_channel_timeout PROPERTIES TIMEOUT 90 LABELS "cli;lir;native;concurrency")

add_test(NAME test_lir_cli_time_sleep
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/time_sleep --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-time-sleep)
set_tests_properties(test_lir_cli_time_sleep PROPERTIES TIMEOUT 90 LABELS "cli;lir;native;concurrency")

add_test(NAME test_lir_cli_task_scope
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/task_scope --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-task-scope)
set_tests_properties(test_lir_cli_task_scope PROPERTIES TIMEOUT 90 LABELS "cli;lir;native;concurrency")

add_test(NAME test_lir_cli_task_checkpoint
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/task_checkpoint --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-task-checkpoint)
set_tests_properties(test_lir_cli_task_checkpoint PROPERTIES TIMEOUT 90 LABELS "cli;lir;native;coroutine;concurrency")

add_test(NAME test_lir_cli_g11_observation
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/await_cancel --case observe --case parent_scope_cancel --case all_cancel --case first_cancel
        --case a11_generic_business --case a12_declared_indirect --case scope_failure --case scope_independent
        --case timeout_unit --case timeout_unit_uncaught --case timeout_unit_caught
        --case timeout_unit_owned --case timeout_unit_active_defer
        --case timeout_success --case timeout_expired --case timeout_parenthesized_read --case timeout_i64_limits
        --case timeout_i64_nested_error --case timeout_i64_cancelled_input --case timeout_i64_typed_worker
        --case timeout_error --case timeout_error_nonzero --case timeout_error_cancelled
        --case timeout_error_bare_await --case timeout_error_first
        --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-g11-observation)
set_tests_properties(test_lir_cli_g11_observation PROPERTIES TIMEOUT 90 LABELS "cli;lir;native;coroutine;concurrency")

add_test(NAME test_lir_cli_atomic_i64
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/atomic_i64 --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-atomic-i64)
set_tests_properties(test_lir_cli_atomic_i64 PROPERTIES TIMEOUT 90 LABELS "cli;lir;native;concurrency")

add_test(NAME test_lir_cli_atomic_task_workers
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_atomic_task_workers.py
        $<TARGET_FILE:xray> ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/atomic_task_workers/handshake.xr
        ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/atomic_task_workers/ready_gap.xr
        ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/atomic_task_workers/timer_gap.xr
        ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/atomic_task_workers/serial_owner.xr
        ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/atomic_task_workers/yield_next_checkpoint.xr
        "${CMAKE_C_COMPILER}")
set_tests_properties(test_lir_cli_atomic_task_workers PROPERTIES TIMEOUT 90 LABELS "cli;lir;native;concurrency")

# The independent native builds share one deadline and both reserved slots.
# Keep instrumented compilations isolated, including within this test.
set(await_jobs 2)
if(ENABLE_ASAN AND ENABLE_UBSAN)
    set(await_jobs 1)
endif()
add_test(NAME test_lir_cli_task_await
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/task_await --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-task-await --jobs ${await_jobs})
unset(await_jobs)
set_tests_properties(test_lir_cli_task_await PROPERTIES TIMEOUT 180 COST 90 PROCESSORS 2
    LABELS "cli;lir;native;coroutine;concurrency")
if(ENABLE_ASAN AND ENABLE_UBSAN)
    # Clang's instrumented build of host_queries_parallel can reach the
    # per-command deadline when other native fixture compilers are active.
    set_tests_properties(test_lir_cli_task_await PROPERTIES RUN_SERIAL TRUE)
endif()

# The root continuation hands a channel wait back to the entry thread when a
# deadlock report recalls it after the root's first suspension. A panicking
# child ends the process while the root waits. Each program runs on one, two
# and eight workers; the first-wait and select programs are controls that
# never used the continuation's waiter.
add_test(NAME test_lir_cli_root_wait_return
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/root_wait_return --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-root-wait-return)
set_tests_properties(test_lir_cli_root_wait_return PROPERTIES TIMEOUT 180 COST 60 PROCESSORS 2
    LABELS "cli;lir;native;coroutine;concurrency")

# A ref argument and a callable that captures the lent variable. Source
# checking refuses the call when the callable is stored, joined or escapes,
# so it may run during the call, whether the call lends the whole variable, a
# field or an element. A callable handed to a function is followed into its
# parameter. Contained and directly called closures, defer and forEach are
# accepted and run the same on both backends.
add_test(NAME test_lir_cli_ref_callable_capture
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/ref_callable_capture --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-ref-callable-capture)
set_tests_properties(test_lir_cli_ref_callable_capture PROPERTIES TIMEOUT 180 LABELS "cli;lir;native")

# A call that can fail borrows an Array or String while another argument of the
# same expression takes a copy of it: the borrowed value keeps its contents.
add_test(NAME test_lir_cli_lent_owner_reuse
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/lent_owner_reuse --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-lent-owner-reuse)
set_tests_properties(test_lir_cli_lent_owner_reuse PROPERTIES TIMEOUT 180 LABELS "cli;lir;native;ownership")

# A branch on a literal that never runs may write a collection that each round
# of a loop builds anew.
add_test(NAME test_lir_cli_literal_branch_writes
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/literal_branch_writes --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-literal-branch-writes)
set_tests_properties(test_lir_cli_literal_branch_writes PROPERTIES TIMEOUT 180 LABELS "cli;lir;native;ownership")

# A use after move names the move that emptied the variable, not an earlier one
# that a whole assignment made good again.
add_test(NAME test_lir_cli_move_reports
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/move_reports --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-move-reports)
set_tests_properties(test_lir_cli_move_reports PROPERTIES TIMEOUT 180 LABELS "cli;lir;native;ownership")

# A cleanup registered with defer prints what the same cleanup prints when it
# is written out before every exit.
add_test(NAME test_lir_cli_cleanup_exits
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/cleanup_exits --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-cleanup-exits)
set_tests_properties(test_lir_cli_cleanup_exits PROPERTIES TIMEOUT 180 LABELS "cli;lir;native;ownership")

# A cleanup reads, assigns and consumes the bindings of its own function.
add_test(NAME test_lir_cli_cleanup_bindings
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/cleanup_bindings --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-cleanup-bindings)
set_tests_properties(test_lir_cli_cleanup_bindings PROPERTIES TIMEOUT 180 LABELS "cli;lir;native;ownership")

# A temporary ends with its statement and a replaced value with its assignment.
add_test(NAME test_lir_cli_temporary_release
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/temporary_release --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-temporary-release)
set_tests_properties(test_lir_cli_temporary_release PROPERTIES TIMEOUT 180 LABELS "cli;lir;native;ownership")

# A local with an identity ends with its block, and plain storage with its last use.
add_test(NAME test_lir_cli_scope_release
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/scope_release --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-scope-release)
set_tests_properties(test_lir_cli_scope_release PROPERTIES TIMEOUT 180 LABELS "cli;lir;native;ownership")

# A value handed to a move parameter belongs to the callee.
add_test(NAME test_lir_cli_move_handover
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/move_handover --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-move-handover)
set_tests_properties(test_lir_cli_move_handover PROPERTIES TIMEOUT 180 LABELS "cli;lir;native;ownership;concurrency")

# Main-domain timers run before the next main-domain task and at every root
# yield, so a sleeper is not held behind a main-domain task that keeps
# yielding. Each program runs on one, two and eight workers.
add_test(NAME test_lir_cli_main_timer_turn
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/main_timer_turn --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-main-timer-turn)
set_tests_properties(test_lir_cli_main_timer_turn PROPERTIES TIMEOUT 180 COST 60 PROCESSORS 2
    LABELS "cli;lir;native;coroutine;concurrency")

# The main domain and each pinned task run at once whatever ordinary tasks
# compute, with fewer, as many and more of those than there are workers.
add_test(NAME test_lir_cli_dedicated_threads
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/dedicated_threads --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-dedicated-threads)
set_tests_properties(test_lir_cli_dedicated_threads PROPERTIES TIMEOUT 240 COST 60 PROCESSORS 4
    LABELS "cli;lir;native;coroutine;concurrency")

# Workers read a top-level const array of a Sendable element type, alone
# and from several workers at once, on one and four workers.
add_test(NAME test_lir_cli_go_module_const
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/go_module_const --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-go-module-const)
set_tests_properties(test_lir_cli_go_module_const PROPERTIES TIMEOUT 180 LABELS "cli;lir;native;concurrency")

# Module constants and scope cleanups own host handles, read module state and
# start child processes; a lock keeps a value assigned outside its callback.
add_test(NAME test_lir_cli_module_owner_lifetimes
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/module_owner_lifetimes --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-module-owner-lifetimes)
set_tests_properties(test_lir_cli_module_owner_lifetimes PROPERTIES TIMEOUT 180 LABELS "cli;lir;native;ownership")

# A sync Barrier is reusable: two and four parties meet for many rounds,
# and no party leaves a round before every party has arrived at it.
add_test(NAME test_lir_cli_sync_barrier_rounds
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/sync_barrier_rounds --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-sync-barrier-rounds)
set_tests_properties(test_lir_cli_sync_barrier_rounds PROPERTIES TIMEOUT 180 COST 30 PROCESSORS 2
    LABELS "cli;lir;native;concurrency;stdlib")

# parallel batches split into logical blocks that depend on the item count
# alone, and reduce merges block results in block order: a non-associative
# reduce matches a serial model of the rule on every worker count, and a
# sixteen-item batch runs on more than one worker.
add_test(NAME test_lir_cli_parallel_blocks
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/parallel_blocks --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-parallel-blocks)
set_tests_properties(test_lir_cli_parallel_blocks PROPERTIES TIMEOUT 180 COST 30 PROCESSORS 2
    LABELS "cli;lir;native;concurrency;parallel")

# Every lane of a parallel call reads the context values of the task that made
# the call, provides its own beside the other lanes, and starts tasks that
# inherit what the callback has in force there.
add_test(NAME test_lir_cli_parallel_callback_state
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/parallel_callback_state --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-parallel-callback-state)
set_tests_properties(test_lir_cli_parallel_callback_state PROPERTIES TIMEOUT 180 COST 30 PROCESSORS 2
    LABELS "cli;lir;native;concurrency;parallel")

# A thread that holds an OS lock is refused every wait for another thread, on
# whichever thread of a parallel call the wait comes up. An attempt, a wait on
# the held mutex and work started for later stay allowed, and the holder does
# not run another call's body, which may wait for that lock.
add_test(NAME test_lir_cli_os_lock_waits
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/os_lock_waits --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-os-lock-waits)
set_tests_properties(test_lir_cli_os_lock_waits PROPERTIES TIMEOUT 180 COST 30 PROCESSORS 2
    LABELS "cli;lir;native;concurrency;parallel;stdlib")

# A channel operation that completes at once spends the task's budget on
# every path: an open or closed sender, i64 or string values, and a closed
# channel with nothing left. A ready main-domain observer runs after 127.
add_test(NAME test_lir_cli_channel_budget
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/channel_budget --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-channel-budget)
set_tests_properties(test_lir_cli_channel_budget PROPERTIES TIMEOUT 180 COST 30 PROCESSORS 2
    LABELS "cli;lir;native;coroutine;concurrency")

# Workers and scope members that throw a declared business error: await,
# awaitResult, the first member error of a scope, and unobserved reporting.
add_test(NAME test_lir_cli_task_errors
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/task_errors --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-task-errors)
set_tests_properties(test_lir_cli_task_errors PROPERTIES TIMEOUT 180 COST 60 PROCESSORS 2
    LABELS "cli;lir;native;coroutine;concurrency")

# Task handles as values: parameters that borrow the caller's owner, workers
# handed a handle, Arrays that copy one, and module consts holding a task.
add_test(NAME test_lir_cli_task_handles
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/task_handles --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-task-handles)
set_tests_properties(test_lir_cli_task_handles PROPERTIES TIMEOUT 180 COST 60 PROCESSORS 2
    LABELS "cli;lir;native;coroutine;concurrency")

# Generators: Iterator pulls drive a body to its next yield on the pulling
# thread; leaving a loop or dropping an Iterator runs none of the rest of the
# body, and bodies outside the admitted slice are refused at lowering.
add_test(NAME test_lir_cli_generators
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/generators --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-generators)
set_tests_properties(test_lir_cli_generators PROPERTIES TIMEOUT 180 COST 40 PROCESSORS 2
    LABELS "cli;lir;native;generator")

# Streams: produce moves a generator into a pump task that feeds a channel,
# merge forwards several receivers into one; releasing every receiver ends
# the pumps, and a panic in a pump ends the process.
add_test(NAME test_lir_cli_streams
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/streams --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-streams)
set_tests_properties(test_lir_cli_streams PROPERTIES TIMEOUT 180 COST 40 PROCESSORS 2
    LABELS "cli;lir;native;generator;concurrency")

# go(background): the end of the program waits for the ordinary tasks, then
# cancels the background ones and runs their cleanup; a background task's
# children are background too, and a scope member cannot be one.
add_test(NAME test_lir_cli_task_background
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/task_background --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-task-background)
set_tests_properties(test_lir_cli_task_background PROPERTIES TIMEOUT 180 COST 60 PROCESSORS 2
    LABELS "cli;lir;native;coroutine;concurrency")

# Which thread runs a function is declared: main fn, pinned fn, @entry(main).
add_test(NAME test_lir_cli_declared_threads
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/declared_threads --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-declared-threads)
set_tests_properties(test_lir_cli_declared_threads PROPERTIES TIMEOUT 180 COST 40 PROCESSORS 2
    LABELS "cli;lir;native;coroutine;concurrency")

# Whether a call may suspend follows from the callbacks it is given, also when
# the callee is a function value.
add_test(NAME test_lir_cli_suspends_parameters
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/suspends_parameters --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-suspends-parameters)
set_tests_properties(test_lir_cli_suspends_parameters PROPERTIES TIMEOUT 180 COST 40 PROCESSORS 2
    LABELS "cli;lir;native")

# Pinned tasks: each runs on a thread of its own and keeps it; pinned
# functions are called only from such a task or the main thread.
add_test(NAME test_lir_cli_task_pinned
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/task_pinned --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-task-pinned)
set_tests_properties(test_lir_cli_task_pinned PROPERTIES TIMEOUT 180 COST 40 PROCESSORS 2
    LABELS "cli;lir;native;coroutine;concurrency")

# OS threads: sys.Thread.spawn bodies run to their end on a thread of their
# own; join blocks instead of suspending, even inside a defer.
add_test(NAME test_lir_cli_thread_spawn
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --fixtures tests/fixtures/lir_cli/thread_spawn --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-thread-spawn)
set_tests_properties(test_lir_cli_thread_spawn PROPERTIES TIMEOUT 240 COST 60 PROCESSORS 2
    LABELS "cli;lir;native;coroutine;concurrency")

# The thread identity fixture is a C function built on POSIX thread keys.
if(NOT WIN32)
    add_test(NAME test_lir_cli_pinned_threads
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_pinned_threads.py
            $<TARGET_FILE:xray> ${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/pinned_threads
            "${CMAKE_C_COMPILER}")
    set_tests_properties(test_lir_cli_pinned_threads PROPERTIES TIMEOUT 180 COST 30 PROCESSORS 2
        LABELS "cli;lir;native;concurrency;packages")
endif()

# Sanitizers own the fault signals, so under them the overflow report is theirs.
if(NOT ENABLE_ASAN AND NOT ENABLE_SANITIZERS AND NOT ENABLE_TSAN AND NOT ENABLE_MSAN)
    add_test(NAME test_lir_cli_stack_overflow
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_stack_overflow.py
            --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
            --output ${PROJECT_BINARY_DIR}/lir-cli-stack-overflow
            --compiler "${CMAKE_C_COMPILER}")
    set_tests_properties(test_lir_cli_stack_overflow PROPERTIES TIMEOUT 300 COST 30 PROCESSORS 2
        LABELS "cli;lir;native;vm;concurrency")
endif()

# SIGINT has no portable sender on Windows, whose console delivers Ctrl-C to
# every process attached to it.
if(NOT WIN32)
    add_test(NAME test_lir_cli_alive_interrupt
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_alive_interrupt.py
            --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR} --compiler "${CMAKE_C_COMPILER}"
            --output ${PROJECT_BINARY_DIR}/lir-cli-alive-interrupt)
    set_tests_properties(test_lir_cli_alive_interrupt PROPERTIES TIMEOUT 300 COST 40 PROCESSORS 2
        LABELS "cli;lir;native;coroutine;concurrency")
endif()

foreach(affinity_profile IN ITEMS main_affinity main_affinity_rejected)
    add_test(NAME test_lir_cli_${affinity_profile}
        COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_lir_invoke_try_assert.py
            --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
            --fixtures tests/fixtures/lir_cli/${affinity_profile} --compiler "${CMAKE_C_COMPILER}"
            --output ${PROJECT_BINARY_DIR}/lir-cli-${affinity_profile})
    set_tests_properties(test_lir_cli_${affinity_profile} PROPERTIES
        TIMEOUT 90 LABELS "cli;lir;native;coroutine;concurrency")
endforeach()

# Every concurrency fixture states one result for every schedule. A few rounds
# run each native program under random worker counts and scheduler seeds; the
# full gate runs the same script with --rounds 1000.
add_test(NAME test_scheduler_stress
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_scheduler_stress.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR} --compiler "${CMAKE_C_COMPILER}"
        --rounds 3 --output ${PROJECT_BINARY_DIR}/scheduler-stress)
set_tests_properties(test_scheduler_stress PROPERTIES TIMEOUT 600 COST 120
    LABELS "cli;lir;native;concurrency;stress")
if(WIN32 AND CMAKE_C_COMPILER_ID STREQUAL "Clang" AND ENABLE_ASAN AND ENABLE_UBSAN)
    # Start long protocol builds early and account for the four stress workers.
    set_tests_properties(test_lir_cli_log_protocol PROPERTIES COST 519)
    set_tests_properties(test_lir_cli_http_protocol PROPERTIES COST 469)
    set_tests_properties(test_lir_cli_cluster_protocol PROPERTIES COST 283)
    set_tests_properties(test_scheduler_stress PROPERTIES COST 357 PROCESSORS 4)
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
    set_tests_properties(test_native_task_frame_counts PROPERTIES TIMEOUT 30 LABELS "lir;native;coroutine;allocations"
        ENVIRONMENT "XRAY_WORKERS=1")

    xray_add_task_probe(test_native_task_frame_memory suspended_task_memory task_frame_memory_probe.c)
    target_include_directories(test_native_task_frame_memory PRIVATE "${PROJECT_SOURCE_DIR}/src")
    add_test(NAME test_native_task_frame_memory COMMAND test_native_task_frame_memory)
    # The bill read around the spawn must hold only the spawn's own record:
    # with more processors the spawn may also start a runner on that bill.
    set_tests_properties(test_native_task_frame_memory PROPERTIES TIMEOUT 30 LABELS "lir;native;coroutine;allocations"
        ENVIRONMENT "XRAY_WORKERS=1")

    xray_add_task_probe(test_native_map_value_growth map_value_growth map_value_growth_probe.c)
    target_include_directories(test_native_map_value_growth PRIVATE "${PROJECT_SOURCE_DIR}/src")
    add_test(NAME test_native_map_value_growth COMMAND test_native_map_value_growth)
    set_tests_properties(test_native_map_value_growth PROPERTIES TIMEOUT 30 LABELS "lir;native;ownership;allocations")

    xray_add_task_probe(test_native_channel_ready_frames channel_blocking/buffered_drain channel_frame_probe.c)
    xray_add_task_probe(test_native_channel_pending_frames channel_blocking/rendezvous channel_frame_probe.c)
    target_compile_definitions(test_native_channel_pending_frames PRIVATE XR_CHANNEL_EXPECT_PENDING=1)
    add_test(NAME test_native_channel_ready_frames COMMAND test_native_channel_ready_frames)
    add_test(NAME test_native_channel_pending_frames COMMAND test_native_channel_pending_frames)
    set_tests_properties(test_native_channel_ready_frames test_native_channel_pending_frames
        PROPERTIES TIMEOUT 30 LABELS "lir;native;coroutine;allocations")
    # Both sides must park: with more processors the producer may already
    # wait in its send when the root receives, and that receive spills nothing.
    set_tests_properties(test_native_channel_pending_frames PROPERTIES ENVIRONMENT "XRAY_WORKERS=1")

    xray_add_task_probe(test_native_checked_channel_rollback channel_select/guarded_channel_fault channel_checked_fault_probe.c)
    target_include_directories(test_native_checked_channel_rollback PRIVATE "${PROJECT_SOURCE_DIR}/src")
    # The bill and the armed failure belong to the whole execution: with more
    # processors the root may allocate beside the refused constructor.
    foreach(fault IN ITEMS frame allocation projection)
        add_test(NAME test_native_checked_channel_${fault} COMMAND test_native_checked_channel_rollback ${fault})
        set_tests_properties(test_native_checked_channel_${fault} PROPERTIES TIMEOUT 30 LABELS "lir;native;channel;ownership"
            ENVIRONMENT "XRAY_WORKERS=1"
            PASS_REGULAR_EXPRESSION "failure observed[^~]*XR_RUN_" FAIL_REGULAR_EXPRESSION "^[0-9]+: |\n[0-9]+: ")
    endforeach()

    xray_add_task_probe(test_native_sleep_capture_rollback task_await/guarded_sleep_captures task_sleep_capture_probe.c)
    target_include_directories(test_native_sleep_capture_rollback PRIVATE "${PROJECT_SOURCE_DIR}/src")
    add_test(NAME test_native_sleep_capture_rollback COMMAND test_native_sleep_capture_rollback)
    set_tests_properties(test_native_sleep_capture_rollback PROPERTIES TIMEOUT 30 LABELS "lir;native;coroutine;ownership"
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
    set_tests_properties(test_native_task_string_ownership PROPERTIES TIMEOUT 30 LABELS "lir;native;coroutine;ownership"
        ENVIRONMENT "XRAY_WORKERS=1")
endif()
