add_executable(test_xir_typed_numeric_literal test_literal.c)
target_link_libraries(test_xir_typed_numeric_literal PRIVATE xray_xir_source)
set_target_properties(test_xir_typed_numeric_literal PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
if(MSVC)
    target_compile_options(test_xir_typed_numeric_literal PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_xir_typed_numeric_literal PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME xir_typed_numeric_literal COMMAND test_xir_typed_numeric_literal)
set_tests_properties(xir_typed_numeric_literal PROPERTIES TIMEOUT 60 LABELS "unit;xir;literals;ownership")
add_test(NAME xir_typed_numeric_literal_cli COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/test_literal_cli.py"
    --binary $<TARGET_FILE:xray>)
set_tests_properties(xir_typed_numeric_literal_cli PROPERTIES TIMEOUT 180
    LABELS "unit;xir;literals;cli;native")
