add_executable(test_xir_typed_nullable test_nullable.c)
target_link_libraries(test_xir_typed_nullable PRIVATE xray_xir_source)




foreach(target test_xir_typed_nullable )
    set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -pedantic)
    endif()
endforeach()
add_test(NAME xir_typed_nullable COMMAND test_xir_typed_nullable)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/empty-stdlib")

set_tests_properties(xir_typed_nullable  PROPERTIES TIMEOUT 60 LABELS "unit;xir;types;ownership;sdk")
add_test(NAME xir_typed_nullable_cli COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/test_nullable_cli.py"
    --binary $<TARGET_FILE:xray>)
set_tests_properties(xir_typed_nullable_cli PROPERTIES TIMEOUT 120
    LABELS "unit;xir;types;cli;native")
