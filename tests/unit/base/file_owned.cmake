add_executable(test_os_file_owned "${CMAKE_CURRENT_LIST_DIR}/test_file_owned.c"
    "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c")
target_include_directories(test_os_file_owned PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_os_file_owned PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
if(MSVC)
    target_compile_options(test_os_file_owned PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_os_file_owned PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME os_file_owned COMMAND test_os_file_owned)
set_tests_properties(os_file_owned PROPERTIES RUN_SERIAL TRUE TIMEOUT 30 LABELS "unit;ownership;os;filesystem")
add_test(NAME os_file_standard COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_LIST_DIR}/test_file_standard.py"
    $<TARGET_FILE:test_os_file_owned>)
set_tests_properties(os_file_standard PROPERTIES TIMEOUT 30 LABELS "unit;ownership;os;filesystem")
