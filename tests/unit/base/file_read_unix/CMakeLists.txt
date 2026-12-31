add_compile_definitions(_POSIX_C_SOURCE=200809L)
if(NOT TARGET xray_compile_resources)
    add_subdirectory("${PROJECT_SOURCE_DIR}/src/base" compiler-resources EXCLUDE_FROM_ALL)
endif()
add_executable(test_file_read_unix ../test_file_read_unix.c
    "${PROJECT_SOURCE_DIR}/src/base/xio_policy.c" "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c" "${PROJECT_SOURCE_DIR}/src/os/unix/file_read_unix.c")
target_link_libraries(test_file_read_unix PRIVATE xray_compile_resources)
target_include_directories(test_file_read_unix PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_compile_features(test_file_read_unix PRIVATE c_std_11)
set_target_properties(test_file_read_unix PROPERTIES C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_compile_options(test_file_read_unix PRIVATE -Wall -Wextra -Werror -pedantic)
add_test(NAME test_file_read_unix COMMAND ${XRAY_PYTHON}
    "${PROJECT_SOURCE_DIR}/tests/unit/base/test_file_read_unix.py" $<TARGET_FILE:test_file_read_unix>)
set_tests_properties(test_file_read_unix PROPERTIES LABELS "metadata" TIMEOUT 120)
