add_executable(json_dependency_driver "${CMAKE_CURRENT_LIST_DIR}/json_dependencies/driver.c")
target_link_libraries(json_dependency_driver PRIVATE xray_lir_c xray_lir_lower xray_lir_bytecode xray_native_runtime)
if(MSVC)
    set(json_dependency_compiler_kind msvc)
else()
    set(json_dependency_compiler_kind gnu)
endif()
add_test(NAME test_json_stdlib_dependencies
    COMMAND ${XRAY_PYTHON} -B -X utf8 "${CMAKE_CURRENT_LIST_DIR}/json_dependencies/verify.py"
        --driver $<TARGET_FILE:json_dependency_driver> --cli $<TARGET_FILE:xray>
        --compiler "${CMAKE_C_COMPILER}" --kind "${json_dependency_compiler_kind}"
        --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
        --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
        --source-root "${PROJECT_SOURCE_DIR}" ${XRAY_NATIVE_TEST_SANITIZERS})
set_tests_properties(test_json_stdlib_dependencies PROPERTIES LABELS "unit;module;stdlib;json" TIMEOUT 180)
