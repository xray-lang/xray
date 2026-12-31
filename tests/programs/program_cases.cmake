# The image tool drives the compiler and the linker exactly as `xray build` does,
# so it sits beside xray and shares its native inputs.
add_executable(program_image "${CMAKE_CURRENT_LIST_DIR}/program_image.c")
target_link_libraries(program_image PRIVATE xray_cli_lir)
target_include_directories(program_image PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(program_image PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:xray>")
add_dependencies(program_image xray)
xray_strict_warnings(program_image)

# Every program that states its own result, on both backends. A new folder needs no
# line here. The shards share the folders evenly. A race can show only in the programs
# whose tasks run at once, so a thread sanitizer runs those, under more schedules.
if(ENABLE_TSAN)
    add_test(NAME programs_concurrency
        COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_LIST_DIR}/run_programs.py"
            --binary $<TARGET_FILE:xray> --root "${PROJECT_SOURCE_DIR}" --output "${PROJECT_BINARY_DIR}/programs"
            --compiler "${CMAKE_C_COMPILER}" --concurrency)
    set_tests_properties(programs_concurrency PROPERTIES TIMEOUT 1800 RUN_SERIAL TRUE
        LABELS "lir;vm;native;concurrency")
    set(program_shards 0)
else()
    set(program_shards 4)
endif()
foreach(shard RANGE ${program_shards})
    if(NOT shard)
        continue()
    endif()
    add_test(NAME programs_${shard}
        COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_LIST_DIR}/run_programs.py"
            --binary $<TARGET_FILE:xray> --root "${PROJECT_SOURCE_DIR}" --output "${PROJECT_BINARY_DIR}/programs"
            --compiler "${CMAKE_C_COMPILER}" --shard ${shard}/${program_shards} --jobs 3)
    set_tests_properties(programs_${shard} PROPERTIES TIMEOUT 900 COST 500 PROCESSORS 3
        LABELS "lir;vm;native")
endforeach()

add_test(NAME test_run_programs
    COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_LIST_DIR}/test_run_programs.py" --binary $<TARGET_FILE:xray>)
set_tests_properties(test_run_programs PROPERTIES TIMEOUT 120 LABELS "tooling")

add_test(NAME test_generated_c_shapes
    COMMAND ${XRAY_PYTHON} -X utf8 "${PROJECT_SOURCE_DIR}/tests/lir/test_generated_c_shapes.py"
        --binary $<TARGET_FILE:xray> --root "${PROJECT_SOURCE_DIR}" --output "${PROJECT_BINARY_DIR}/c-shapes")
set_tests_properties(test_generated_c_shapes PROPERTIES TIMEOUT 120 LABELS "lir;native")
