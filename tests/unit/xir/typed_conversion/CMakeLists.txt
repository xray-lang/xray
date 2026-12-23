add_executable(test_xir_typed_contextual_conversion test_conversion.c)
target_link_libraries(test_xir_typed_contextual_conversion PRIVATE xray_xir_source)
set_target_properties(test_xir_typed_contextual_conversion PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
if(MSVC)
    target_compile_options(test_xir_typed_contextual_conversion PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_xir_typed_contextual_conversion PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME xir_typed_contextual_conversion COMMAND test_xir_typed_contextual_conversion)
set_tests_properties(xir_typed_contextual_conversion PROPERTIES TIMEOUT 60 LABELS "unit;xir;types;ownership")

add_test(NAME xir_typed_contextual_conversion_cli COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/test_conversion_cli.py"
    --binary $<TARGET_FILE:xray>)
set_tests_properties(xir_typed_contextual_conversion_cli PROPERTIES TIMEOUT 180
    LABELS "unit;xir;types;cli;native")
