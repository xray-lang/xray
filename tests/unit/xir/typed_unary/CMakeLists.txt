add_executable(test_xir_typed_unary test_unary.c)
target_link_libraries(test_xir_typed_unary PRIVATE xray_xir_source)




foreach(target test_xir_typed_unary )
    set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -pedantic)
    endif()
endforeach()
add_test(NAME xir_typed_unary COMMAND test_xir_typed_unary)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/empty-stdlib")

set_tests_properties(xir_typed_unary  PROPERTIES TIMEOUT 60 LABELS "unit;xir;types;ownership;sdk")
add_test(NAME xir_typed_unary_cli COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/test_unary_cli.py"
    --binary $<TARGET_FILE:xray>)
set_tests_properties(xir_typed_unary_cli PROPERTIES TIMEOUT 120
    LABELS "unit;xir;types;cli;native")
