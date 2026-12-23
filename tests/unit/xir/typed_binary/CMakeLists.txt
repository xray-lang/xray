add_executable(test_xir_typed_binary test_binary.c)
target_link_libraries(test_xir_typed_binary PRIVATE xray_xir_source)
set_target_properties(test_xir_typed_binary PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
if(MSVC)
    target_compile_options(test_xir_typed_binary PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_xir_typed_binary PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME xir_typed_binary COMMAND test_xir_typed_binary)
set_tests_properties(xir_typed_binary PROPERTIES TIMEOUT 60 LABELS "unit;xir;types;ownership")

add_test(NAME xir_typed_binary_cli COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/test_binary_cli.py"
    --binary $<TARGET_FILE:xray>)
set_tests_properties(xir_typed_binary_cli PROPERTIES TIMEOUT 240
    LABELS "unit;xir;types;cli;native")
