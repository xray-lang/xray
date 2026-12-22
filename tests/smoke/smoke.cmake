add_test(NAME smoke
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/smoke/run_smoke.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --suite-vm $<TARGET_FILE:lir_test_suite_vm> ${XRAY_LIR_TEST_SUITE_ARGS}
        --overflow-checks --output ${CMAKE_BINARY_DIR}/smoke)
set_tests_properties(smoke PROPERTIES
    TIMEOUT 600 PROCESSORS 1 LABELS "cli;usability;L1")

add_test(NAME smoke_runner
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/smoke/test_runner.py)
set_tests_properties(smoke_runner PROPERTIES
    TIMEOUT 30 PROCESSORS 1 LABELS ";fast;cli;usability")

add_test(NAME usability_progress_runner
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/tools/test_xray_progress.py)
set_tests_properties(usability_progress_runner PROPERTIES
    TIMEOUT 30 PROCESSORS 1 LABELS ";fast;tooling;usability")

add_test(NAME stdlib_text_contract
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/stdlib/run_text_contract.py
        $<TARGET_FILE:xray>)
set_tests_properties(stdlib_text_contract PROPERTIES
    TIMEOUT 240 PROCESSORS 1 LABELS "stdlib;contract;L1")
