if(NOT TARGET Python3::Interpreter)
endif()
set(generated "${CMAKE_CURRENT_BINARY_DIR}/generated/stdlib_embedded_sources.inc")
add_custom_command(OUTPUT "${generated}"
    COMMAND ${XRAY_PYTHON} -X utf8 "${PROJECT_SOURCE_DIR}/scripts/generate_stdlib_embedded.py"
        --root "${PROJECT_SOURCE_DIR}" --source-output "${generated}"
        --submodule-source "${PROJECT_SOURCE_DIR}/stdlib/path/_lexical.xr"
        "${PROJECT_SOURCE_DIR}/stdlib/io/io.xr" "${PROJECT_SOURCE_DIR}/stdlib/path/path.xr"
    DEPENDS "${PROJECT_SOURCE_DIR}/scripts/generate_stdlib_embedded.py" "${PROJECT_SOURCE_DIR}/stdlib/path/_lexical.xr"
        "${PROJECT_SOURCE_DIR}/stdlib/io/io.xr" "${PROJECT_SOURCE_DIR}/stdlib/path/path.xr"
    VERBATIM)
add_executable(test_stdlib_source_owner ../test_stdlib_source_owner.c
    "${PROJECT_SOURCE_DIR}/src/module/xmodule_fingerprint.c"
    "${PROJECT_SOURCE_DIR}/src/module/stdlib_embedded.c" "${PROJECT_SOURCE_DIR}/src/base/xsha256.c" "${generated}")
target_include_directories(test_stdlib_source_owner PRIVATE "${PROJECT_SOURCE_DIR}/src" "${CMAKE_CURRENT_BINARY_DIR}/generated")
if(MSVC)
    target_compile_options(test_stdlib_source_owner PRIVATE /W4 /WX /utf-8)
else()
    # Complete embedded modules exceed the ISO minimum string-literal length.
    target_compile_options(test_stdlib_source_owner PRIVATE -Wall -Wextra -Werror -pedantic -Wno-overlength-strings)
endif()
add_test(NAME test_stdlib_source_owner COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_LIST_DIR}/../test_stdlib_source_owner.py" $<TARGET_FILE:test_stdlib_source_owner> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_stdlib_source_owner PROPERTIES LABELS "stdlib" TIMEOUT 120)
